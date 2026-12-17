#include "lift_time.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace std;

#define TIMESTAMP_BYTES 6
#define INDEX_BYTES 2
#define GENERATION_BITS 2
#define COUNTER_BYTES 4
#define LRU_NODE_BYTES 21U

constexpr uint64_t INVALID_TS = UINT64_MAX;
constexpr uint64_t INVALID_LPN = UINT64_MAX;
constexpr uint64_t NO_SEGMENT = UINT64_MAX;
constexpr uint32_t NO_NODE = UINT32_MAX;
constexpr uint64_t PAGES_PER_MIB = 256;
constexpr uint64_t GC_SEED = 430010;
constexpr uint64_t GC_WATERMARK_PERCENT = 95;
constexpr uint8_t DEFAULT_GC_DEPTH = 3;
constexpr uint8_t MAX_GC_DEPTH = 5;
constexpr uint8_t GC_HOLE = UINT8_MAX;

[[noreturn]] static void fail(const string &message, uint64_t row = 0)
{
    cerr << "lfs_simulator: ";
    if (row)
        cerr << "Trace line " << row << ": ";
    cerr << message << '\n';
    exit(EXIT_FAILURE);
}

static uint64_t ceil_div(uint64_t n, uint64_t d)
{
    return n / d + (n % d != 0);
}

static uint64_t fixed_budget(uint64_t logical_pages, uint64_t mib_per_tib)
{
    return logical_pages * mib_per_tib / PAGES_PER_MIB;
}

enum ui_mode { UI_SLTA, UI_OFFSET, UI_SUBSEGMENT };
enum ui_filter { UI_ALL, UI_USER, UI_NONRESET };

struct storage_config {
    filesystem::path trace, output;
    string format;
    string tracker = "all";
    bool cdf = false;
    bool export_uid = true;
    string gc_policy = "cost-benefit";
    ui_mode mode = UI_SUBSEGMENT;
    uint64_t gc_depth = DEFAULT_GC_DEPTH;
    ui_filter filter = UI_ALL;
    uint64_t logical_pages = 0;
    uint64_t segment_mib = 128;
    uint64_t subsegment_mib = 32;
    uint64_t user_streams = 2;
    vector<uint64_t> budgets_mib_per_tib;
    uint64_t aligned_bytes = 0;
};

static bool uses_budget_tiers(const storage_config &cfg)
{
    return !cfg.cdf && (cfg.tracker == "chunk" || cfg.tracker == "lru" ||
                       (cfg.tracker == "all" && cfg.user_streams == 2));
}

static void validate_config(const storage_config &cfg)
{
    if (cfg.trace.empty())
        fail("--trace is required");
    if (cfg.output.empty())
        fail("--output is required");
    if (cfg.format != "alibaba" && cfg.format != "tencent")
        fail("--format must be alibaba or tencent");
    if (!cfg.logical_pages || cfg.logical_pages > UINT32_MAX)
        fail("--pages must be between 1 and 4294967295");
    if (!cfg.segment_mib || cfg.segment_mib > UINT32_MAX / PAGES_PER_MIB)
        fail("--segment-mib must fit a positive 32-bit page count");
    if (!cfg.subsegment_mib || (cfg.mode == UI_SUBSEGMENT && cfg.segment_mib % cfg.subsegment_mib))
        fail("--subsegment-mib must be a positive divisor of --segment-mib");
    if (!cfg.user_streams || cfg.user_streams > cfg.logical_pages)
        fail("--streams must be between 1 and --pages");

    if (cfg.tracker != "all" && cfg.tracker != "accurate" && cfg.tracker != "lift" &&
        cfg.tracker != "chunk" && cfg.tracker != "lru")
        fail("Unknown tracker: " + cfg.tracker);
    if (cfg.gc_policy != "cost-benefit" && cfg.gc_policy != "greedy" &&
        cfg.gc_policy != "fifo" && cfg.gc_policy != "random")
        fail("Unknown GC policy: " + cfg.gc_policy);

    if (cfg.cdf && cfg.user_streams != 2)
        fail("The CDF profile requires exactly two user streams");
    if (!cfg.budgets_mib_per_tib.empty() && !uses_budget_tiers(cfg))
        fail("--budget-mib-per-tib requires an accuracy run with Chunk or LRU");
    if (cfg.cdf && (cfg.tracker != "all" || cfg.aligned_bytes))
        fail("The CDF profile fixes all six configurations");
}

struct uid_hist {
    uint64_t limit = 0;
    uint64_t samples = 0;
    uint64_t fallback = 0;
    uint64_t capped = 0;
    vector<uint64_t> bins;
};

static void init_uid(uid_hist *hist, uint64_t pages)
{
    hist->limit = pages;
    hist->bins.resize(ceil_div(pages, PAGES_PER_MIB) + 1);
}

static void add_ui(uid_hist *hist, uint64_t ui)
{
    if (ui == INVALID_TS) {
        ++hist->fallback;
        ui = hist->limit;
    } else if (ui > hist->limit) {
        ++hist->capped;
    }

    uint64_t bin = ui >= hist->limit ? hist->bins.size() - 1 : ui / PAGES_PER_MIB;
    ++hist->bins[bin];
    ++hist->samples;
}

static void get_percentiles(const uid_hist *hist, uint64_t *q)
{
    if (!hist->samples)
        fail("No repeated writes in this trace");

    uint64_t total = 0;
    int p = 0;
    for (size_t i = 0; i < hist->bins.size(); ++i) {
        total += hist->bins[i];
        while (p < 100 && (__uint128_t)total * 100 >= (__uint128_t)(p + 1) * hist->samples) {
            q[p++] = min(hist->limit, i * PAGES_PER_MIB);
        }
    }
}

static double compute_w1(const uint64_t *estimate, const uint64_t *accurate)
{
    double distance = 0;
    for (int i = 0; i < 100; ++i)
        distance += abs(double(estimate[i]) - double(accurate[i]));
    return distance / 100;
}

static double histogram_w1(const uid_hist &estimate, const uid_hist &truth)
{
    uint64_t left = 0, right = 0;
    long double distance = 0;
    for (size_t i = 0; i + 1 < truth.bins.size(); ++i) {
        left += estimate.bins[i];
        right += truth.bins[i];
        uint64_t width = min(PAGES_PER_MIB, truth.limit - i * PAGES_PER_MIB);
        distance += static_cast<long double>(max(left, right) - min(left, right)) * width;
    }
    return distance / truth.samples;
}

struct chunk_tracker {
    uint64_t chunk_pages = 0;
    vector<uint64_t> timestamps;
    uid_hist uid;
};

static uint64_t chunk_size(uint64_t pages, uint64_t budget, uint64_t rate)
{
    if (rate)
        return ceil_div(PAGES_PER_MIB * TIMESTAMP_BYTES, rate);

    uint64_t slots = budget / TIMESTAMP_BYTES;
    if (!slots)
        fail("Chunk budget too small");
    return ceil_div(pages, slots);
}

static void init_chunk(chunk_tracker *chunk, uint64_t pages, uint64_t chunk_pages)
{
    chunk->chunk_pages = chunk_pages;
    chunk->timestamps.assign(ceil_div(pages, chunk_pages), INVALID_TS);
    init_uid(&chunk->uid, pages);
}

static uint64_t update_chunk(chunk_tracker *chunk, uint64_t lpn, uint64_t last_lpn,
                             uint64_t now)
{
    uint64_t id = lpn / chunk->chunk_pages;
    uint64_t prev = chunk->timestamps[id];

    if (lpn == last_lpn || (lpn + 1) / chunk->chunk_pages != id)
        chunk->timestamps[id] = now;

    return prev == INVALID_TS ? INVALID_TS : now - prev;
}

struct lru_node {
    uint64_t timestamp;
    uint32_t lpn, prev, next, chain;
};

struct lru_cache {
    vector<lru_node> nodes;
    vector<uint32_t> buckets;
    uint32_t head = NO_NODE;
    uint32_t tail = NO_NODE;
    uint32_t used = 0;
    uid_hist uid;
};

static void init_lru(lru_cache *lru, uint64_t slots)
{
    if (!slots || slots > UINT32_MAX)
        fail("Invalid LRU capacity");

    size_t n = 1;
    while (n < slots)
        n *= 2;
    lru->buckets.assign(n, NO_NODE);
    lru->nodes.resize(slots);
}

static void evict_lru_tail(lru_cache *lru)
{
    uint32_t id = lru->tail;
    const lru_node *victim = &lru->nodes[id];
    size_t bucket = victim->lpn & (lru->buckets.size() - 1);
    uint32_t *link = &lru->buckets[bucket];

    while (*link != id)
        link = &lru->nodes[*link].chain;
    *link = victim->chain;

    lru->tail = victim->prev;
    if (lru->tail == NO_NODE)
        lru->head = NO_NODE;
    else
        lru->nodes[lru->tail].next = NO_NODE;
}

static uint64_t update_lru(lru_cache *lru, uint32_t lpn, uint64_t now)
{
    lru_node *nodes = lru->nodes.data();
    size_t bucket = lpn & (lru->buckets.size() - 1);
    uint32_t id = lru->buckets[bucket];
    uint64_t ui = INVALID_TS;

    while (id != NO_NODE && nodes[id].lpn != lpn)
        id = nodes[id].chain;

    if (id != NO_NODE) {
        ui = now - nodes[id].timestamp;
        nodes[id].timestamp = now;
        if (id == lru->head)
            return ui;

        uint32_t prev = nodes[id].prev;
        uint32_t next = nodes[id].next;
        nodes[prev].next = next;
        if (id == lru->tail)
            lru->tail = prev;
        else
            nodes[next].prev = prev;
    } else {
        if (lru->used < lru->nodes.size()) {
            id = lru->used++;
        } else {
            id = lru->tail;
            evict_lru_tail(lru);
        }
        nodes[id].timestamp = now;
        nodes[id].lpn = lpn;
        nodes[id].chain = lru->buckets[bucket];
        lru->buckets[bucket] = id;
    }

    nodes[id].prev = NO_NODE;
    nodes[id].next = lru->head;
    if (lru->head == NO_NODE)
        lru->tail = id;
    else
        nodes[lru->head].prev = id;
    lru->head = id;
    return ui;
}

struct baseline {
    string chunk_label, lru_label;
    uint64_t chunk_bytes = 0;
    uint64_t lru_bytes = 0;
    chunk_tracker chunk;
    lru_cache lru;
};

struct trackers {
    vector<uint64_t> last_write_ts;
    uid_hist accurate, lift;
    vector<baseline> tiers;
    uint64_t excluded_missing = 0, excluded_over_cap = 0;
};

static void init_cdf_tier(baseline *tier, const storage_config *cfg, uint64_t chunk_kib,
                          uint64_t divisor, const char *coverage)
{
    uint64_t pages = cfg->logical_pages;
    init_chunk(&tier->chunk, pages, chunk_kib / 4);
    init_lru(&tier->lru, pages / divisor);
    init_uid(&tier->lru.uid, pages);
    tier->chunk_label = to_string(chunk_kib) + "KiB";
    tier->lru_label = coverage;
    tier->chunk_bytes = tier->chunk.timestamps.size() * TIMESTAMP_BYTES;
    tier->lru_bytes = tier->lru.nodes.size() * LRU_NODE_BYTES;
}

static void init_budget_tier(baseline *tier, const storage_config *cfg,
                             uint64_t rate)
{
    uint64_t pages = cfg->logical_pages;
    uint64_t bytes = rate ? fixed_budget(pages, rate) : cfg->aligned_bytes;
    string label = rate ? to_string(rate) : "aligned";

    if (cfg->tracker != "lru") {
        uint64_t width = chunk_size(pages, bytes, rate);
        init_chunk(&tier->chunk, pages, width);
        tier->chunk_label = label;
        tier->chunk_bytes = bytes;
    }
    if (cfg->tracker != "chunk") {
        uint64_t slots = min(pages, bytes / LRU_NODE_BYTES);
        init_lru(&tier->lru, slots);
        init_uid(&tier->lru.uid, pages);
        tier->lru_label = label;
        tier->lru_bytes = bytes;
    }
}

static void init_trackers(trackers *t, const storage_config *cfg)
{
    init_uid(&t->accurate, cfg->logical_pages);
    init_uid(&t->lift, cfg->logical_pages);
    t->last_write_ts.assign(cfg->logical_pages, INVALID_TS);

    if (cfg->cdf) {
        t->tiers.resize(2);
        init_cdf_tier(&t->tiers[0], cfg, 64, 84, "1.19%");
        init_cdf_tier(&t->tiers[1], cfg, 256, 336, "0.3%");
        return;
    }
    if (uses_budget_tiers(*cfg)) {
        const vector<uint64_t> &rates = cfg->budgets_mib_per_tib;
        t->tiers.resize(rates.size() + (cfg->aligned_bytes ? 1 : 0));
        for (size_t i = 0; i < rates.size(); ++i)
            init_budget_tier(&t->tiers[i], cfg, rates[i]);
        if (cfg->aligned_bytes)
            init_budget_tier(&t->tiers.back(), cfg, 0);
    }
}

struct ui_estimate {
    uint64_t timestamp;
    bool from_user;
};

static void update_trackers(trackers *t, const storage_config *cfg, uint64_t lpn,
                            uint64_t last_lpn, uint64_t now, ui_estimate estimate)
{
    uint64_t prev = t->last_write_ts[lpn];
    bool sample = prev != INVALID_TS && (cfg->filter != UI_USER || estimate.from_user);
    if (sample) {
        uint64_t ui = estimate.timestamp == INVALID_TS ? INVALID_TS :
            now - min(now, estimate.timestamp);
        if (cfg->filter == UI_NONRESET && ui > cfg->logical_pages) {
            if (ui == INVALID_TS)
                ++t->excluded_missing;
            else
                ++t->excluded_over_cap;
            sample = false;
        } else {
            add_ui(&t->accurate, now - prev);
            add_ui(&t->lift, ui);
        }
    }
    t->last_write_ts[lpn] = now;

    for (size_t i = 0; i < t->tiers.size(); ++i) {
        baseline *tier = &t->tiers[i];
        if (tier->chunk.chunk_pages) {
            uint64_t ui = update_chunk(&tier->chunk, lpn, last_lpn, now);
            if (sample)
                add_ui(&tier->chunk.uid, ui);
        }
        if (!tier->lru.nodes.empty()) {
            uint64_t ui = update_lru(&tier->lru, lpn, now);
            if (sample)
                add_ui(&tier->lru.uid, ui);
        }
    }
}

enum segment_type { SEG_FREE, SEG_USER, SEG_FIRST_GC, SEG_MULTI_GC };

struct lift_extent {
    uint64_t start_offset = 0;
    uint64_t length = 0;
    uint64_t open_ts = 0;
    uint64_t close_ts = 0;
    uint64_t next_open_ts = 0;
    uint8_t gc_depth = 0;
    uint8_t slope_q = 0;
};

struct segment {
    segment_type type = SEG_FREE;
    uint64_t version = 0;
    uint64_t sealed_ts = 0;
    uint64_t latest_gc_ts = 0;
    uint32_t hole_count = 0;
    uint64_t valid_pages = 0;
    vector<uint64_t> lpns;
    vector<lift_extent> extents;
};

struct pending_boundary {
    uint64_t segment_id = NO_SEGMENT;
    uint64_t segment_version = 0;
};

struct lift_metadata {
    uint64_t gc_segments = 0;
    uint64_t user_anchors = 0;
    uint64_t gc_extents = 0;
    uint64_t holes = 0;
    uint8_t generation_bits = GENERATION_BITS;
};

struct storage_engine {
    storage_config cfg;
    uint64_t segment_pages, subsegment_pages;
    vector<segment> segments;
    vector<uint64_t> free_segments;
    vector<uint64_t> l2p;
    vector<uint64_t> user_heads;
    vector<pending_boundary> pending;
    uint64_t first_gc_head, multi_gc_head;
    mt19937_64 gc_rng;

    uint64_t trace_row = 0;
    uint64_t user_clock = 0;
    uint64_t gc_write_pages = 0;
    uint64_t gc_count = 0;
    vector<uint64_t> stream_writes;
    lift_metadata live, peak;
    uint64_t peak_bytes = 0;
    uint64_t extent_capacity = 0;
    uint64_t slope_saturations = 0;
};

static uint64_t lift_metadata_bytes(const lift_metadata *meta, uint64_t segment_pages)
{
    uint64_t count_bytes = segment_pages <= UINT16_MAX ? 2 : 4;
    return meta->gc_segments * (TIMESTAMP_BYTES + count_bytes)
         + meta->user_anchors * TIMESTAMP_BYTES
         + meta->gc_extents * (TIMESTAMP_BYTES + 1 + INDEX_BYTES)
         + ceil_div(meta->gc_extents * meta->generation_bits, 8)
         + meta->holes * INDEX_BYTES;
}

static uint64_t allocate_segment(storage_engine *engine, segment_type type)
{
    if (engine->free_segments.empty())
        fail("GC reserve exhausted", engine->trace_row);

    uint64_t id = engine->free_segments.back();
    engine->free_segments.pop_back();

    segment *seg = &engine->segments[id];
    seg->type = type;
    seg->valid_pages = 0;
    ++seg->version;
    seg->lpns.reserve(engine->segment_pages);
    return id;
}

static uint64_t latest_extent_time(const lift_extent &ext, uint64_t depth)
{
    long double span = (ext.length - 1) * lift_alpha_decode(ext.slope_q);
    for (unsigned g = ext.gc_depth; g < depth; ++g)
        span *= 17.0L / 16;
    uint64_t width = uint64_t(ceill(span));
    if (width >= UINT64_MAX - ext.open_ts)
        return UINT64_MAX;
    return ext.open_ts + width + 1;
}

static void release_gc_history(storage_engine *engine, segment *seg)
{
    if (seg->extents.empty())
        return;

    engine->live.gc_extents -= seg->extents.size() - seg->hole_count;
    engine->live.holes -= seg->hole_count;
    --engine->live.gc_segments;
    seg->hole_count = 0;
    seg->latest_gc_ts = 0;
    engine->extent_capacity -= seg->extents.capacity();
    vector<lift_extent>().swap(seg->extents);
}

static void append_lift_extent(storage_engine *engine, segment *seg, lift_extent extent)
{
    if (seg->type == SEG_USER) {
        ++engine->live.user_anchors;
    } else {
        if (seg->extents.empty())
            ++engine->live.gc_segments;
        if (extent.gc_depth == GC_HOLE) {
            ++engine->live.holes;
            ++seg->hole_count;
        } else {
            ++engine->live.gc_extents;
            uint64_t latest = latest_extent_time(extent, engine->cfg.gc_depth);
            seg->latest_gc_ts = max(seg->latest_gc_ts, latest);
        }
    }
    extent.start_offset = seg->lpns.size();
    engine->extent_capacity -= seg->extents.capacity();
    seg->extents.push_back(extent);
    engine->extent_capacity += seg->extents.capacity();

    uint64_t bytes = lift_metadata_bytes(&engine->live, engine->segment_pages);
    if (bytes > engine->peak_bytes) {
        engine->peak = engine->live;
        engine->peak_bytes = bytes;
    }
}

static void append_page(storage_engine *engine, uint64_t id, uint64_t lpn)
{
    segment *seg = &engine->segments[id];
    engine->l2p[lpn] = id * engine->segment_pages + seg->lpns.size();
    seg->lpns.push_back(lpn);
    ++seg->valid_pages;
    if (seg->lpns.size() == engine->segment_pages) {
        seg->sealed_ts = engine->user_clock;
        if (seg->type != SEG_USER && !seg->latest_gc_ts)
            release_gc_history(engine, seg);
    }
}

static uint64_t get_gc_segment(storage_engine *engine, segment_type type)
{
    uint64_t *head = type == SEG_FIRST_GC ? &engine->first_gc_head : &engine->multi_gc_head;
    if (*head == NO_SEGMENT || engine->segments[*head].lpns.size() == engine->segment_pages)
        *head = allocate_segment(engine, type);
    return *head;
}

static uint64_t allocate_user_segment(storage_engine *engine)
{
    uint64_t id = allocate_segment(engine, SEG_USER);
    if (engine->cfg.mode != UI_SUBSEGMENT) {
        lift_extent ext;
        ext.open_ts = engine->user_clock;
        append_lift_extent(engine, &engine->segments[id], ext);
    }
    return id;
}

static void init_storage_engine(storage_engine *engine, const storage_config *cfg)
{
    engine->cfg = *cfg;
    if (cfg->gc_depth >= (1U << GENERATION_BITS))
        ++engine->live.generation_bits;
    engine->segment_pages = cfg->segment_mib * PAGES_PER_MIB;
    engine->subsegment_pages = cfg->mode == UI_SUBSEGMENT ?
        cfg->subsegment_mib * PAGES_PER_MIB : engine->segment_pages;
    engine->gc_rng.seed(GC_SEED);

    uint64_t pages = ceil_div(cfg->logical_pages * 115, 100);
    uint64_t nr_segments = ceil_div(pages, engine->segment_pages);
    uint64_t prefill = ceil_div(cfg->logical_pages, engine->segment_pages);
    if (nr_segments < prefill + cfg->user_streams + 3)
        fail("Insufficient capacity for user streams and GC reserve");

    engine->segments.resize(nr_segments);
    engine->l2p.resize(cfg->logical_pages);
    if (cfg->mode == UI_SUBSEGMENT)
        engine->pending.resize(cfg->user_streams);
    engine->stream_writes.resize(cfg->user_streams);
    for (uint64_t i = nr_segments; i; --i)
        engine->free_segments.push_back(i - 1);
    for (uint64_t i = 0; i < cfg->user_streams; ++i)
        engine->user_heads.push_back(allocate_user_segment(engine));
    engine->first_gc_head = allocate_segment(engine, SEG_FIRST_GC);
    engine->multi_gc_head = allocate_segment(engine, SEG_MULTI_GC);

    for (uint64_t lpn = 0; lpn < cfg->logical_pages; ++lpn)
        append_page(engine, get_gc_segment(engine, SEG_MULTI_GC), lpn);
}

static uint64_t extent_timestamp(const storage_engine *engine, const lift_extent *ext, uint64_t offset)
{
    if (ext->gc_depth == GC_HOLE)
        return INVALID_TS;
    if (ext->gc_depth == 0) {
        if (engine->cfg.mode == UI_SLTA)
            return ext->open_ts;
        if (engine->cfg.mode == UI_OFFSET)
            return ext->open_ts + offset;
        uint64_t end = ext->next_open_ts ? ext->next_open_ts : ext->close_ts;
        return lift_user_time(ext->open_ts, end, ext->length, offset);
    }
    return lift_affine_time(ext->open_ts, offset, lift_alpha_decode(ext->slope_q), engine->user_clock);
}

static uint64_t recover_timestamp(const storage_engine *engine, const segment *seg, uint64_t offset)
{
    if (seg->type == SEG_USER) {
        uint64_t index = offset / engine->subsegment_pages;
        if (index >= seg->extents.size())
            fail("Missing user subsegment", engine->trace_row);
        const lift_extent *sub = &seg->extents[index];
        return extent_timestamp(engine, sub, offset % engine->subsegment_pages);
    }

    size_t lo = 0, hi = seg->extents.size();
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const lift_extent *ext = &seg->extents[mid];
        if (offset < ext->start_offset)
            hi = mid;
        else if (offset >= ext->start_offset + ext->length)
            lo = mid + 1;
        else
            return extent_timestamp(engine, ext, offset - ext->start_offset);
    }
    return INVALID_TS;
}

static void append_gc_hole(storage_engine *engine, segment *seg, uint64_t length)
{
    if (seg->extents.empty() || seg->extents.back().gc_depth != GC_HOLE) {
        lift_extent hole;
        hole.gc_depth = GC_HOLE;
        append_lift_extent(engine, seg, hole);
    }
    seg->extents.back().length += length;
}

static void copy_untracked_page(storage_engine *engine, uint64_t lpn, segment_type type = SEG_MULTI_GC)
{
    uint64_t id = get_gc_segment(engine, type);
    if (engine->cfg.gc_depth)
        append_gc_hole(engine, &engine->segments[id], 1);
    append_page(engine, id, lpn);
    ++engine->gc_write_pages;
}

static void clean_lift_extent(storage_engine *engine, const segment *victim, const lift_extent *src)
{
    segment_type type = src->gc_depth == 0 ? SEG_FIRST_GC : SEG_MULTI_GC;
    vector<uint64_t> offsets;
    for (uint64_t pos = 0; pos < src->length; ++pos) {
        uint64_t lpn = victim->lpns[src->start_offset + pos];
        if (lpn == INVALID_LPN)
            continue;
        if (src->gc_depth >= engine->cfg.gc_depth)
            copy_untracked_page(engine, lpn, type);
        else
            offsets.push_back(pos);
    }

    uint64_t i = 0;
    while (i < offsets.size()) {
        uint64_t id = get_gc_segment(engine, type);
        segment *dst = &engine->segments[id];
        uint64_t room = engine->segment_pages - dst->lpns.size();
        uint64_t n = min<uint64_t>(offsets.size() - i, room);
        uint64_t first = offsets[i], last = offsets[i + n - 1];

        lift_extent ext;
        ext.open_ts = extent_timestamp(engine, src, first);
        ext.length = n;
        ext.gc_depth = src->gc_depth + 1;
        long double slope;
        if (src->gc_depth == 0) {
            uint64_t newest = extent_timestamp(engine, src, last);
            slope = lift_first_gc_slope(ext.open_ts, newest, n);
        } else {
            slope = lift_reinherit_slope(lift_alpha_decode(src->slope_q), first, last, n);
        }
        int saturated;
        ext.slope_q = lift_alpha_encode(slope, &saturated);
        engine->slope_saturations += saturated;
        append_lift_extent(engine, dst, ext);

        for (uint64_t j = i; j < i + n; ++j)
            append_page(engine, id, victim->lpns[src->start_offset + offsets[j]]);
        engine->gc_write_pages += n;
        i += n;
    }
}

static uint64_t select_victim(storage_engine *engine)
{
    const string &policy = engine->cfg.gc_policy;
    vector<uint64_t> candidates;
    uint64_t victim = NO_SEGMENT;
    long double best_score = -1;

    uint64_t pages = engine->cfg.logical_pages;
    uint64_t watermark = ceil_div(pages * GC_WATERMARK_PERCENT, 100 * PAGES_PER_MIB);
    uint64_t cutoff = 0;
    if (engine->user_clock >= pages &&
        lift_metadata_bytes(&engine->live, engine->segment_pages) >= watermark)
        cutoff = engine->user_clock - pages;

    segment *expired = nullptr;
    size_t best_count = 0;
    for (uint64_t i = 0; i < engine->segments.size(); ++i) {
        segment *seg = &engine->segments[i];
        if (seg->lpns.size() != engine->segment_pages)
            continue;

        if (cutoff && seg->latest_gc_ts && seg->latest_gc_ts <= cutoff) {
            size_t count = seg->extents.size() - seg->hole_count;
            if (!expired || count > best_count ||
                (count == best_count && seg->latest_gc_ts < expired->latest_gc_ts)) {
                expired = seg;
                best_count = count;
            }
        }

        if (seg->valid_pages == engine->segment_pages)
            continue;
        if (policy == "random") {
            candidates.push_back(i);
            continue;
        }
        if (policy == "greedy" || policy == "fifo") {
            if (victim == NO_SEGMENT) {
                victim = i;
                continue;
            }
            const segment *best = &engine->segments[victim];
            if (policy == "greedy" && seg->valid_pages != best->valid_pages) {
                if (seg->valid_pages < best->valid_pages)
                    victim = i;
            } else if (seg->sealed_ts < best->sealed_ts) {
                victim = i;
            }
            continue;
        }

        if (victim != NO_SEGMENT && !engine->segments[victim].valid_pages)
            continue;
        if (!seg->valid_pages) {
            victim = i;
            continue;
        }
        long double util = (long double)seg->valid_pages / engine->segment_pages;
        long double score = (1.0L - util) * (engine->user_clock - seg->sealed_ts) / util;
        if (score > best_score) {
            best_score = score;
            victim = i;
        }
    }
    if (!candidates.empty()) {
        uniform_int_distribution<size_t> pick(0, candidates.size() - 1);
        victim = candidates[pick(engine->gc_rng)];
    }

    if (victim != NO_SEGMENT && expired)
        release_gc_history(engine, expired);
    return victim;
}

static bool do_gc(storage_engine *engine)
{
    uint64_t id = select_victim(engine);
    if (id == NO_SEGMENT)
        return false;

    segment *victim = &engine->segments[id];
    ++engine->gc_count;
    if (victim->valid_pages) {
        uint64_t pos = 0;
        for (const lift_extent &ext : victim->extents) {
            for (; pos < ext.start_offset; ++pos) {
                if (victim->lpns[pos] != INVALID_LPN)
                    copy_untracked_page(engine, victim->lpns[pos]);
            }
            clean_lift_extent(engine, victim, &ext);
            pos = ext.start_offset + ext.length;
        }
        for (; pos < engine->segment_pages; ++pos) {
            if (victim->lpns[pos] != INVALID_LPN)
                copy_untracked_page(engine, victim->lpns[pos]);
        }
    }

    if (victim->type == SEG_USER) {
        engine->live.user_anchors -= victim->extents.size();
        victim->extents.clear();
    } else {
        release_gc_history(engine, victim);
    }

    for (uint64_t &head : engine->user_heads) {
        if (head == id)
            head = NO_SEGMENT;
    }
    if (engine->first_gc_head == id)
        engine->first_gc_head = NO_SEGMENT;
    if (engine->multi_gc_head == id)
        engine->multi_gc_head = NO_SEGMENT;
    victim->lpns.clear();
    victim->type = SEG_FREE;
    engine->free_segments.push_back(id);
    return true;
}

static void open_subsegment(storage_engine *engine, uint64_t stream, uint64_t id)
{
    pending_boundary *prev = &engine->pending[stream];
    if (prev->segment_id != NO_SEGMENT) {
        segment *seg = &engine->segments[prev->segment_id];
        if (seg->type == SEG_USER && seg->version == prev->segment_version)
            seg->extents.back().next_open_ts = engine->user_clock;
    }

    segment *seg = &engine->segments[id];
    lift_extent ext;
    ext.open_ts = engine->user_clock;
    append_lift_extent(engine, seg, ext);
    prev->segment_id = id;
    prev->segment_version = seg->version;
}

static ui_estimate write_user_page(storage_engine *engine, uint64_t lpn)
{
    while (engine->free_segments.size() <= 1) {
        if (!do_gc(engine))
            break;
    }

    uint64_t ppa = engine->l2p[lpn];
    uint64_t offset = ppa % engine->segment_pages;
    segment *old = &engine->segments[ppa / engine->segment_pages];
    ui_estimate estimate = {recover_timestamp(engine, old, offset), old->type == SEG_USER};

    if (old->lpns[offset] != lpn || !old->valid_pages)
        fail("Inconsistent L2P", engine->trace_row);
    --old->valid_pages;
    old->lpns[offset] = INVALID_LPN;

    uint64_t stream = engine->user_clock % engine->cfg.user_streams;
    uint64_t id = engine->user_heads[stream];
    if (id == NO_SEGMENT || engine->segments[id].lpns.size() == engine->segment_pages) {
        if (engine->free_segments.size() <= 2 && !do_gc(engine))
            fail("No GC victim", engine->trace_row);
        if (engine->free_segments.size() <= 1)
            fail("GC reserve exhausted", engine->trace_row);
        id = allocate_user_segment(engine);
        engine->user_heads[stream] = id;
    }

    segment *seg = &engine->segments[id];
    if (engine->cfg.mode == UI_SUBSEGMENT && seg->lpns.size() % engine->subsegment_pages == 0)
        open_subsegment(engine, stream, id);
    lift_extent *sub = &seg->extents.back();
    ++sub->length;
    sub->close_ts = engine->user_clock + 1;
    append_page(engine, id, lpn);
    ++engine->stream_writes[stream];
    ++engine->user_clock;
    return estimate;
}

static uint64_t parse_number(string_view value, string_view field, uint64_t row = 0)
{
    uint64_t n;
    const char *end = value.data() + value.size();
    from_chars_result result = from_chars(value.data(), end, n);
    if (result.ec != errc{} || result.ptr != end)
        fail("Expected a nonnegative integer for " + string(field) +
             ", got '" + string(value) + "'", row);
    return n;
}

static storage_config parse_arguments(int argc, char **argv)
{
    storage_config cfg;
    for (int i = 1; i < argc; i += 2) {
        string key = argv[i];
        if (key == "--help") {
            cout << "lfs_simulator --trace FILE --format alibaba|tencent --pages N "
                         "--output DIR [--output-mode full|summary --profile accuracy|cdf "
                         "--tracker all|accurate|lift|chunk|lru "
                         "--ui-mode slta|offset|subsegment --gc-depth 0..5 "
                         "--ui-filter all|user|nonreset "
                         "--gc-policy cost-benefit|greedy|fifo|random "
                         "--streams N --segment-mib N --subsegment-mib N "
                         "--budget-mib-per-tib N (repeatable) --aligned-bytes N]\n"
                         "slta and offset use one anchor per segment. subsegment uses --subsegment-mib.\n"
                         "--gc-depth 0 disables timestamp inheritance. The default is 3.\n"
                         "--ui-filter user selects overwrites of pages in user segments.\n"
                         "--ui-filter nonreset excludes missing LiFT estimates and estimates above one capacity.\n";
            exit(0);
        }
        if (i + 1 == argc)
            fail("Missing value for " + key);
        string value = argv[i + 1];
        if (key == "--trace") cfg.trace = value;
        else if (key == "--format") cfg.format = value;
        else if (key == "--output") cfg.output = value;
        else if (key == "--tracker") cfg.tracker = value;
        else if (key == "--output-mode") {
            if (value != "full" && value != "summary")
                fail("Unknown output mode: " + value);
            cfg.export_uid = value == "full";
        } else if (key == "--profile") {
            if (value != "accuracy" && value != "cdf")
                fail("Unknown profile: " + value);
            cfg.cdf = value == "cdf";
        } else if (key == "--ui-mode") {
            if (value == "slta") cfg.mode = UI_SLTA;
            else if (value == "offset") cfg.mode = UI_OFFSET;
            else if (value == "subsegment") cfg.mode = UI_SUBSEGMENT;
            else fail("Unknown UI mode: " + value);
        } else if (key == "--gc-depth") {
            cfg.gc_depth = parse_number(value, key);
            if (cfg.gc_depth > MAX_GC_DEPTH)
                fail("GC depth must be between 0 and 5");
        } else if (key == "--ui-filter") {
            if (value == "all") cfg.filter = UI_ALL;
            else if (value == "user") cfg.filter = UI_USER;
            else if (value == "nonreset") cfg.filter = UI_NONRESET;
            else fail("Unknown UI filter: " + value);
        } else if (key == "--gc-policy") cfg.gc_policy = value;
        else if (key == "--pages") cfg.logical_pages = parse_number(value, key);
        else if (key == "--streams") cfg.user_streams = parse_number(value, key);
        else if (key == "--segment-mib") cfg.segment_mib = parse_number(value, key);
        else if (key == "--subsegment-mib") cfg.subsegment_mib = parse_number(value, key);
        else if (key == "--aligned-bytes") cfg.aligned_bytes = parse_number(value, key);
        else if (key == "--budget-mib-per-tib") {
            uint64_t rate = parse_number(value, key);
            if (!rate || rate > UINT32_MAX)
                fail("Invalid budget in MiB/TiB: " + value);
            for (uint64_t previous : cfg.budgets_mib_per_tib) {
                if (previous == rate)
                    fail("Duplicate budget in MiB/TiB: " + value);
            }
            cfg.budgets_mib_per_tib.push_back(rate);
        } else {
            fail("Unknown option: " + key);
        }
    }
    validate_config(cfg);
    if (uses_budget_tiers(cfg) && cfg.budgets_mib_per_tib.empty())
        cfg.budgets_mib_per_tib = {64, 16, 4};
    return cfg;
}

struct request {
    bool write;
    uint64_t first_lpn, last_lpn;
};

static string_view next_field(string_view *line)
{
    size_t end = line->find(',');
    string_view field = line->substr(0, end);
    line->remove_prefix(end == line->npos ? line->size() : end + 1);
    return field;
}

static request parse_request(string_view line, const string &format, uint64_t row)
{
    bool sectors = format == "tencent";
    string_view op = next_field(&line);
    if (op != (sectors ? "0" : "R") && op != (sectors ? "1" : "W"))
        fail("Invalid operation", row);

    uint64_t start = parse_number(next_field(&line), "offset", row);
    uint64_t len = parse_number(next_field(&line), "length", row);
    uint64_t scale = sectors ? 512 : 1;
    if (!len || start > UINT64_MAX / scale || len > UINT64_MAX / scale - start)
        fail("Invalid request range", row);

    request io;
    io.write = op == "1" || op == "W";
    io.first_lpn = start * scale / 4096;
    io.last_lpn = ((start + len) * scale - 1) / 4096;
    return io;
}

static uint64_t host_record_bytes(const storage_engine *engine)
{
    return engine->segments.size() * (sizeof(uint64_t) + sizeof(uint32_t))
         + engine->extent_capacity * sizeof(lift_extent)
         + engine->pending.capacity() * sizeof(pending_boundary);
}

static void print_system_stats(const storage_engine *engine, double waf)
{
    cout << setprecision(12)
              << "User Write Pages: " << engine->user_clock
              << "\nGC Write Pages: " << engine->gc_write_pages
              << "\nTotal Write Pages: " << engine->user_clock + engine->gc_write_pages
              << "\nWrite Amplification: " << waf
              << "\nGC Trigger Times: " << engine->gc_count
              << "\nUser stream writes:";
    for (uint64_t count : engine->stream_writes)
        cout << ' ' << count;

    cout << "\nLiFT peak records: user=" << engine->peak.user_anchors
              << " gc=" << engine->peak.gc_extents << " holes=" << engine->peak.holes
              << " gc_segments=" << engine->peak.gc_segments
              << "\nLiFT host record capacity (B): " << host_record_bytes(engine)
              << "\nSlope saturations: " << engine->slope_saturations << '\n';
}

struct tracker_memory {
    uint64_t peak_bytes;
    uint64_t host_bytes;
    uint64_t budget_bytes = 0;
    uint64_t chunk_pages = 0;
    uint64_t lru_entries = 0;
};

struct results {
    ofstream uid, quantiles, metrics;
    uint64_t accurate[100];
    const trackers *tracking;
    double waf;
};

static void write_tracker(results *out, const storage_engine *engine, const char *name,
                          const string &tier, const uid_hist *hist,
                          tracker_memory memory)
{
    const trackers *t = out->tracking;
    if (hist->samples != t->accurate.samples)
        fail("Unpaired UI populations");

    const storage_config &cfg = engine->cfg;
    double mib_per_tib = memory.peak_bytes * 256.0 / cfg.logical_pages;
    ostringstream cost;
    cost << setprecision(16) << mib_per_tib;
    string budget = tier.empty() ? cost.str() : tier;

    if (cfg.export_uid) {
        uint64_t cumulative = 0;
        for (size_t i = 0; i < hist->bins.size(); ++i) {
            if (!hist->bins[i])
                continue;
            cumulative += hist->bins[i];
            uint64_t ui = min(hist->limit, i * PAGES_PER_MIB);
            out->uid << name << ',' << budget << ',' << ui << ',' << hist->bins[i] << ','
                     << cumulative << ',' << double(cumulative) / hist->samples << '\n';
        }
    }

    uint64_t q[100];
    get_percentiles(hist, q);
    for (int i = 0; i < 100; ++i)
        out->quantiles << name << ',' << budget << ',' << i + 1 << ',' << q[i] << '\n';

    double w1_pages = compute_w1(q, out->accurate);
    double mib = w1_pages / PAGES_PER_MIB;
    double normalized = w1_pages / cfg.logical_pages;

    out->metrics << name << ',' << budget << ',' << cfg.user_streams
                 << ',' << cfg.logical_pages << ',' << hist->samples << ',' << hist->fallback
                 << ',' << hist->capped << ',' << mib << ',' << normalized << ',' << memory.peak_bytes
                 << ',' << mib_per_tib << ',' << memory.budget_bytes << ',' << memory.chunk_pages
                 << ',' << memory.lru_entries << ',' << hist->bins.size() * COUNTER_BYTES
                 << ',' << engine->user_clock << ',' << engine->gc_write_pages << ',' << engine->gc_count
                 << ',' << out->waf << ',' << memory.peak_bytes / 1024.0 << ',' << memory.peak_bytes / 1048576.0
                 << ',' << memory.host_bytes << ',' << cfg.gc_policy << ',' << GC_SEED
                 << ',' << TIMESTAMP_BYTES << ',' << LRU_NODE_BYTES;
    if (cfg.filter == UI_NONRESET)
        out->metrics << ',' << t->excluded_missing << ',' << t->excluded_over_cap
                     << ',' << histogram_w1(*hist, t->accurate) / PAGES_PER_MIB;
    out->metrics << '\n';
    cout << name << (tier == "aligned" ? "-Aligned" : "")
         << "  Memory: " << memory.peak_bytes << " B (" << mib_per_tib
         << " MiB/TiB)  W1: " << mib << " MiB\n";
}

static void open_csv(ofstream &file, const filesystem::path &path)
{
    file.open(path);
    if (!file)
        fail("Cannot open " + path.string());
}

static void close_csv(ofstream &file, const filesystem::path &path)
{
    file.close();
    if (!file)
        fail("Cannot write " + path.string());
}

static void write_results(const storage_engine *engine, const trackers *t)
{
    const storage_config &cfg = engine->cfg;
    results out;
    get_percentiles(&t->accurate, out.accurate);
    out.tracking = t;
    out.waf = 1 + double(engine->gc_write_pages) / engine->user_clock;
    print_system_stats(engine, out.waf);

    error_code ec;
    filesystem::create_directories(cfg.output, ec);
    if (ec)
        fail("Cannot create " + cfg.output.string() + ": " + ec.message());

    if (cfg.export_uid) {
        open_csv(out.uid, cfg.output / "uid.csv");
        out.uid << setprecision(16) << "tracker,budget,ui_pages,count,cumulative_count,cdf\n";
    }
    open_csv(out.quantiles, cfg.output / "quantiles.csv");
    open_csv(out.metrics, cfg.output / "metrics.csv");
    out.quantiles << "tracker,budget,percentile,ui_pages\n";
    out.metrics << setprecision(16)
                << "tracker,budget,streams,pages,samples,fallback,capped,w1_mib,normalized_w1,"
                   "peak_bytes,mib_per_tib,budget_bytes,chunk_pages,lru_entries,histogram_bytes,"
                   "user_pages,gc_pages,gc_count,waf,peak_kib,peak_mib,host_records_bytes,"
                   "gc_policy,gc_seed,timestamp_bytes,lru_node_bytes";
    if (cfg.filter == UI_NONRESET)
        out.metrics << ",excluded_missing,excluded_over_cap,histogram_w1_mib";
    out.metrics << '\n';

    tracker_memory accurate;
    accurate.peak_bytes = cfg.logical_pages * TIMESTAMP_BYTES;
    accurate.host_bytes = t->last_write_ts.capacity() * sizeof(uint64_t);
    write_tracker(&out, engine, "Accurate", "", &t->accurate, accurate);

    if (cfg.tracker == "all" || cfg.tracker == "lift") {
        tracker_memory lift;
        lift.peak_bytes = engine->peak_bytes;
        lift.host_bytes = host_record_bytes(engine);
        write_tracker(&out, engine, "LiFT", "", &t->lift, lift);
    }

    for (size_t i = 0; i < t->tiers.size(); ++i) {
        const baseline *tier = &t->tiers[i];
        const chunk_tracker *chunk = &tier->chunk;
        const lru_cache *lru = &tier->lru;
        if (chunk->chunk_pages) {
            tracker_memory mem;
            mem.peak_bytes = chunk->timestamps.size() * TIMESTAMP_BYTES;
            mem.host_bytes = chunk->timestamps.capacity() * sizeof(uint64_t);
            mem.budget_bytes = tier->chunk_bytes;
            mem.chunk_pages = chunk->chunk_pages;
            write_tracker(&out, engine, "Chunk", tier->chunk_label, &chunk->uid, mem);
        }
        if (!lru->nodes.empty()) {
            tracker_memory mem;
            mem.peak_bytes = lru->nodes.size() * LRU_NODE_BYTES;
            mem.host_bytes = lru->nodes.capacity() * sizeof(lru_node)
                           + lru->buckets.capacity() * sizeof(uint32_t);
            mem.budget_bytes = tier->lru_bytes;
            mem.lru_entries = lru->nodes.size();
            write_tracker(&out, engine, "LRU", tier->lru_label, &lru->uid, mem);
        }
    }
    if (cfg.export_uid)
        close_csv(out.uid, cfg.output / "uid.csv");
    close_csv(out.quantiles, cfg.output / "quantiles.csv");
    close_csv(out.metrics, cfg.output / "metrics.csv");
}

static void replay_write(storage_engine *engine, trackers *t, const request *io, uint64_t base_lpn)
{
    if (io->first_lpn < base_lpn || io->last_lpn - base_lpn >= engine->cfg.logical_pages)
        fail("Trace changed during replay", engine->trace_row);

    uint64_t last_lpn = io->last_lpn - base_lpn;
    for (uint64_t lpn = io->first_lpn - base_lpn; lpn <= last_lpn; ++lpn) {
        uint64_t now = engine->user_clock;
        ui_estimate estimate = write_user_page(engine, lpn);
        update_trackers(t, &engine->cfg, lpn, last_lpn, now, estimate);
    }
}

struct trace_file {
    ifstream in;
    string line;
    uint64_t row = 0;
};

static void open_trace(trace_file *trace, const storage_config &cfg)
{
    trace->row = 0;
    trace->in.open(cfg.trace);
    if (!trace->in)
        fail("Cannot read " + cfg.trace.string());
}

static bool read_request(trace_file *trace, const storage_config &cfg, request *io)
{
    if (!getline(trace->in, trace->line)) {
        if (trace->in.bad() || !trace->row)
            fail("Empty or unreadable trace");
        return false;
    }
    ++trace->row;
    if (!trace->line.empty() && trace->line.back() == '\r')
        trace->line.pop_back();
    *io = parse_request(trace->line, cfg.format, trace->row);
    return true;
}

static void run(const storage_config &cfg)
{
    trace_file trace;
    request io;
    uint64_t base_lpn = INVALID_LPN, max_lpn = 0;

    open_trace(&trace, cfg);
    while (read_request(&trace, cfg, &io)) {
        base_lpn = min(base_lpn, io.first_lpn);
        max_lpn = max(max_lpn, io.last_lpn);
    }
    trace.in.close();
    if (max_lpn - base_lpn >= cfg.logical_pages)
        fail("Trace span exceeds logical capacity");

    storage_engine engine;
    trackers t;
    init_storage_engine(&engine, &cfg);
    init_trackers(&t, &cfg);

    open_trace(&trace, cfg);
    while (read_request(&trace, cfg, &io)) {
        if (!io.write)
            continue;
        engine.trace_row = trace.row;
        replay_write(&engine, &t, &io, base_lpn);
    }
    trace.in.close();
    write_results(&engine, &t);
}

int main(int argc, char **argv)
{
    run(parse_arguments(argc, argv));
    return 0;
}
