#include "ftl.h"
#include "hw/femu/inc/lift_time.h"
#include "hw/femu/cdf/cdf.h"
#include "hw/femu/classifier/classifer.h"
#include "hw/femu/tracker/tracker.h"
#include <glib.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#ifndef FEMU_FTL_USERSPACE
static void *ftl_thread(void *arg);
#endif

static inline bool should_gc_high(struct ssd *ssd)
{
    return (ssd->lm.free_line_cnt <= ssd->sp.gc_thres_lines_high);
}

static inline struct ppa get_maptbl_ent(struct ssd *ssd, uint64_t lpn)
{
    return ssd->maptbl[lpn];
}

static inline void set_maptbl_ent(struct ssd *ssd, uint64_t lpn, struct ppa *ppa)
{
    ftl_assert(lpn < (uint64_t)ssd->sp.tt_pgs);
    ssd->maptbl[lpn] = *ppa;
}

static uint64_t ppa2pgidx(struct ssd *ssd, struct ppa *ppa)
{
    struct ssdparams *spp = &ssd->sp;
    uint64_t pgidx;

    pgidx = ppa->g.ch  * spp->pgs_per_ch  + \
            ppa->g.lun * spp->pgs_per_lun + \
            ppa->g.pl  * spp->pgs_per_pl  + \
            ppa->g.blk * spp->pgs_per_blk + \
            ppa->g.pg;

    ftl_assert(pgidx < (uint64_t)spp->tt_pgs);

    return pgidx;
}

static inline uint64_t get_rmap_ent(struct ssd *ssd, struct ppa *ppa)
{
    uint64_t pgidx = ppa2pgidx(ssd, ppa);

    return ssd->rmap[pgidx];
}

static inline void set_rmap_ent(struct ssd *ssd, uint64_t lpn, struct ppa *ppa)
{
    uint64_t pgidx = ppa2pgidx(ssd, ppa);

    ssd->rmap[pgidx] = lpn;
}

static bool match_peak(const SentientSSDCtrlParams *cfg, uint64_t pages, uint64_t *peak)
{
    g_autofree char *text = NULL;
    if (!g_file_get_contents(cfg->match_file, &text, NULL, NULL)) return false;
    char *line = strstr(text, "FTL layout: ");
    if (!line || strstr(line + 1, "FTL layout: ")) return false;
    char *stop = strstr(line, "FTL writes: ");
    if (!stop) return false;
    *stop = 0;
    if (!strstr(line, "policy=LiFT ")) return false;
    g_auto(GStrv) fields = g_strsplit_set(line, " \r\n", -1);
    struct { const char *key; uint64_t expected; } checks[] = {
        {"logical_pages", pages},
        {"segment_pages", cfg->segment_mib * 256ULL}, {"subsegments", cfg->sub_sblk_num},
        {"op_percent", cfg->op_percent}, {"gc_policy", cfg->gc_policy},
        {"timestamp_bytes", TIMESTAMP_BYTES}, {"watermark_pct", LIFT_GC_WATERMARK_PERCENT}
    };
    unsigned matched = 0;
    for (char **p = fields; *p; ++p) {
        char *eq = strchr(*p, '=');
        if (!eq) continue;
        *eq++ = 0;
        char *end;
        uint64_t v = g_ascii_strtoull(eq, &end, 10);
        if (!g_ascii_isdigit(*eq) || *end) continue;
        if (!strcmp(*p, "peak_bytes")) *peak = v;
        for (unsigned i = 0; i < G_N_ELEMENTS(checks); i++) {
            if (!strcmp(*p, checks[i].key)) {
                if (v != checks[i].expected) return false;
                matched |= 1u << i;
            }
        }
    }
    return matched == (1u << G_N_ELEMENTS(checks)) - 1 && *peak && *peak <= pages * TIMESTAMP_BYTES;
}

static bool placement_geometry(FemuCtrl *n)
{
    SentientSSDCtrlParams *c = &n->sentient_params;
    BbCtrlParams *p = &n->bb_params;
    if (!c->segment_mib || !c->subsegment_mib || c->segment_mib % c->subsegment_mib ||
        !n->memsz || n->memsz > INT_MAX / 256 || p->nchs < 1 || p->nchs > 128 ||
        p->luns_per_ch < 1 || p->luns_per_ch > 256 || c->gc_policy > GC_GREEDY)
        return false;
    uint64_t luns = (uint64_t)p->nchs * p->luns_per_ch;
    uint64_t pages = (uint64_t)c->segment_mib * 256;
    uint64_t physical = (uint64_t)n->memsz * (100ULL + c->op_percent) / 100;
    uint64_t lines = (physical + c->segment_mib - 1) / c->segment_mib;
    if (pages % luns || pages / luns > 65536 || lines > 65536 ||
        pages > INT_MAX / 8 || pages * lines > INT_MAX ||
        pages * lines / p->nchs > INT_MAX / 8)
        return false;
    if ((p->pgs_per_blk && (uint64_t)p->pgs_per_blk != pages / luns) ||
        (p->blks_per_pl && (uint64_t)p->blks_per_pl != lines))
        return false;
    p->pgs_per_blk = pages / luns;
    p->blks_per_pl = lines;
    c->sub_sblk_num = c->segment_mib / c->subsegment_mib;
    return true;
}

bool ssd_prepare_config(FemuCtrl *n)
{
    SentientSSDCtrlParams *c = &n->sentient_params;
    int cl = c->classifier_strategy, tr = c->tracker_strategy;
    uint64_t pages = (uint64_t)n->memsz * 256;
    if (!placement_geometry(n)) return false;
    c->memory_scaling_factor = 1;
    c->timestamp_bytes = TIMESTAMP_BYTES;
    c->index_bytes = INDEX_BYTES;
    c->generation_bits = GENERATION_BITS;
    c->counter_bytes = COUNTER_BYTES;
    c->budget_bytes = 0;
    if (c->match_file) {
        uint64_t peak = 0;
        if (c->tier || !match_peak(c, pages, &peak)) return false;
        if (cl != KMEANS || (tr != CHUNK && tr != LRU)) return false;
        c->budget_bytes = peak;
    } else if (cl == KMEANS && (tr == CHUNK || tr == LRU)) {
        if (c->tier != 16 && c->tier != 64) return false;
        c->budget_bytes = pages * c->tier / 256;
    } else if (c->tier) return false;
    return ssd_valid_config(n);
}

bool ssd_valid_config(const FemuCtrl *n)
{
    const SentientSSDCtrlParams *c = &n->sentient_params;
    const BbCtrlParams *p = &n->bb_params;
    uint64_t logical = (uint64_t)n->memsz * 256;
    if (p->secsz != 512 || p->secs_per_pg != 8 || p->pls_per_lun != 1 ||
        p->nchs < 1 || p->nchs > 128 || p->luns_per_ch < 1 || p->luns_per_ch > 256 ||
        p->pgs_per_blk < 1 || p->pgs_per_blk > 65536 ||
        p->blks_per_pl <= OPEN_SBLK_NUM + 1 || p->blks_per_pl > 65536)
        return false;
    uint64_t line = (uint64_t)p->pgs_per_blk * p->nchs * p->luns_per_ch;
    if (!logical || line > INT_MAX / 8 || line * p->blks_per_pl > INT_MAX ||
        logical + (OPEN_SBLK_NUM + 1) * line > line * p->blks_per_pl ||
        c->sub_sblk_num <= 0 || line % c->sub_sblk_num ||
        c->memory_scaling_factor < 1 || c->timestamp_bytes != TIMESTAMP_BYTES ||
        c->generation_bits < 2 || c->generation_bits > 8 ||
        !c->index_bytes || c->index_bytes > 8 || !c->counter_bytes || c->counter_bytes > 8)
        return false;
    int cl = c->classifier_strategy, tr = c->tracker_strategy;
    if ((cl != KMEANS && !(cl == NO_SEPARATION && tr == ACCURATE)) ||
        tr < ACCURATE || tr > LIFT) return false;
    if (c->tracker_strategy == ACCURATE || c->tracker_strategy == LIFT)
        return !c->budget_bytes && c->memory_scaling_factor == 1;
    if (c->budget_bytes && c->memory_scaling_factor != 1) return false;
    if (c->tracker_strategy == CHUNK)
        return !c->budget_bytes || c->budget_bytes >= c->timestamp_bytes;
    uint64_t budget = c->budget_bytes ? c->budget_bytes :
                      logical * c->timestamp_bytes / c->memory_scaling_factor;
    return budget >= LRU_NODE_BYTES;
}

uint64_t live_tracking_bytes(const struct ssd *ssd)
{
    const struct ssd_state *st = &ssd->state;
    const SentientSSDCtrlParams *c = &ssd->cfg;
    uint64_t gc = st->live[2] + st->live[3] + st->live[4];
    return st->live[1] * c->timestamp_bytes +
        gc * (c->timestamp_bytes + 1 + c->index_bytes) +
        (gc * c->generation_bits + 7) / 8 + st->live[5] * c->index_bytes;
}

void sample_metadata(struct ssd *ssd)
{
    struct ssd_state *st = &ssd->state;
    uint64_t bytes = live_tracking_bytes(ssd);
    if (bytes > st->peak_bytes) {
        st->peak_bytes = bytes;
        memcpy(st->peak, st->live, sizeof(st->peak));
    }
}

static void reset_sub_sblk_entry(sub_sblk_t *entry)
{
    *entry = (sub_sblk_t){0};
}

static void expand_sub_sblk_capacity(struct line *line)
{
    if (line->sub_sblk_num >= line->max_sblk_num) {
        line->max_sblk_num *= 2;
        line->sub_sblk_info = g_realloc(line->sub_sblk_info,
                sizeof(sub_sblk_t) * line->max_sblk_num);
    }
}

static sub_sblk_t *append_lift_extent(struct ssd *ssd, struct line *line,
                                      int region_type, int sub_sblk_size,
                                      int end_offset, uint64_t open_ts)
{
    ftl_assert(line && line->sub_sblk_info);
    ftl_assert(sub_sblk_size > 0);
    ftl_assert(end_offset > 0 && end_offset <= ssd->sp.pgs_per_line);
    int expected_start = line->sub_sblk_num == 0 ? 0 :
                         line->sub_sblk_info[line->sub_sblk_num - 1].end_offset;
    if (expected_start + sub_sblk_size != end_offset) {
        femu_err("Extent gap in line %d: start=%d size=%d end=%d\n",
                 line->id, expected_start, sub_sblk_size, end_offset);
        abort();
    }

    expand_sub_sblk_capacity(line);
    sub_sblk_t *region = &line->sub_sblk_info[line->sub_sblk_num++];
    reset_sub_sblk_entry(region);
    region->region_type = region_type;
    region->sub_sblk_size = sub_sblk_size;
    region->end_offset = end_offset;
    region->open_ts = open_ts;
    ssd->state.live[region_type]++;
    sample_metadata(ssd);
    return region;
}

static void append_gc_fragment(struct ssd *ssd, struct line *line,
                              int type, int start, int size,
                              uint64_t anchor, uint8_t slope)
{
    if (type == SUB_SBLK_REGION_HOLE && line->sub_sblk_num == 0) return;
    int end = line->sub_sblk_num ? line->sub_sblk_info[line->sub_sblk_num - 1].end_offset : 0;
    if (end < start) {
        append_lift_extent(ssd, line, SUB_SBLK_REGION_HOLE, start - end, start, 0);
    }
    sub_sblk_t *last = line->sub_sblk_num ? &line->sub_sblk_info[line->sub_sblk_num - 1] : NULL;
    if (type == SUB_SBLK_REGION_HOLE && last && last->region_type == type &&
        last->end_offset == (uint32_t)start) {
        last->end_offset += size;
        last->sub_sblk_size += size;
        return;
    }
    sub_sblk_t *r = append_lift_extent(ssd, line, type, size, start + size, anchor);
    r->slope_q = slope;
}

static void ssd_init_lines(struct ssd *ssd)
{
    struct line_mgmt *lm = &ssd->lm;
    lm->tt_lines = ssd->sp.tt_lines;
    if (!lm->lines) lm->lines = g_new0(struct line, lm->tt_lines);
    QTAILQ_INIT(&lm->free_line_list);
    QTAILQ_INIT(&lm->full_line_list);
    lm->free_line_cnt = lm->tt_lines;
    lm->victim_line_cnt = lm->full_line_cnt = 0;
    for (int i = 0; i < lm->tt_lines; i++) {
        struct line *line = &lm->lines[i];
        g_free(line->sub_sblk_info);
        *line = (struct line){ .id = i, .prev_line_id = -1 };
        QTAILQ_INSERT_TAIL(&lm->free_line_list, line, entry);
        if (ssd->tracker->strategy == LIFT) {
            line->max_sblk_num = ssd->sp.sub_sblk_num_per_line;
            line->sub_sblk_info = g_new0(sub_sblk_t, line->max_sblk_num);
        }
    }
}

static void ssd_init_write_pointer(struct ssd *ssd)
{
    struct write_pointer *wpp;
    struct line_mgmt *lm = &ssd->lm;
    struct line *curline = NULL;
    if (!ssd->wp) ssd->wp = g_malloc0(sizeof(struct write_pointer) * OPEN_SBLK_NUM);

    for (int i = 0; i < OPEN_SBLK_NUM; i++) {
        wpp = &ssd->wp[i];
        wpp->curline = NULL;
        curline = QTAILQ_FIRST(&lm->free_line_list);
        QTAILQ_REMOVE(&lm->free_line_list, curline, entry);
        lm->free_line_cnt--;
        curline->type = i;
        curline->open_ts = ssd->tracker->current_time_ts;

        wpp->curline = curline;
        wpp->ch = 0;
        wpp->lun = 0;
        wpp->pg = 0;
        wpp->blk = curline->id;
        wpp->pl = 0;
    }
}

static inline void check_addr(int a, int max)
{
    (void)a; (void)max;
    ftl_assert(a >= 0 && a < max);
}

static struct line *get_next_free_line(struct ssd *ssd)
{
    struct line_mgmt *lm = &ssd->lm;
    struct line *curline = NULL;

    curline = QTAILQ_FIRST(&lm->free_line_list);
    if (!curline) {
        ftl_err("No free lines left in [%s] !!!!\n", ssd->ssdname);
        return NULL;
    }

    QTAILQ_REMOVE(&lm->free_line_list, curline, entry);
    lm->free_line_cnt--;
    return curline;
}

static void ssd_advance_write_pointer(struct ssd *ssd, int sblk_type)
{
    struct ssdparams *spp = &ssd->sp;
    struct write_pointer *wpp = &ssd->wp[sblk_type];
    struct line_mgmt *lm = &ssd->lm;

    check_addr(wpp->ch, spp->nchs);
    wpp->ch++;
    if (wpp->ch == spp->nchs) {
        wpp->ch = 0;
        check_addr(wpp->lun, spp->luns_per_ch);
        wpp->lun++;

        if (wpp->lun == spp->luns_per_ch) {
            wpp->lun = 0;

            check_addr(wpp->pg, spp->pgs_per_blk);
            wpp->pg++;
            if (wpp->pg == spp->pgs_per_blk) {
                wpp->pg = 0;

                if (wpp->curline->vpc == spp->pgs_per_line) {
                    ftl_assert(wpp->curline->ipc == 0);
                    QTAILQ_INSERT_TAIL(&lm->full_line_list, wpp->curline, entry);
                    lm->full_line_cnt++;
                } else {
                    ftl_assert(wpp->curline->vpc >= 0 && wpp->curline->vpc < spp->pgs_per_line);

                    ftl_assert(wpp->curline->ipc > 0);
                    lm->victim_line_cnt++;
                }
                wpp->curline->sealed_ts = ssd->tracker->current_time_ts;

                check_addr(wpp->blk, spp->blks_per_pl);
                int prev_line_id = wpp->curline->id;
                uint64_t prev_line_version = wpp->curline->version;
                wpp->curline = NULL;
                wpp->curline = get_next_free_line(ssd);
                if (!wpp->curline) abort();
                wpp->curline->type = sblk_type;
                wpp->curline->prev_line_id = prev_line_id;
                wpp->curline->prev_line_version = prev_line_version;
                wpp->curline->open_ts = ssd->tracker->current_time_ts;
                wpp->blk = wpp->curline->id;
                check_addr(wpp->blk, spp->blks_per_pl);

                ftl_assert(wpp->pg == 0);
                ftl_assert(wpp->lun == 0);
                ftl_assert(wpp->ch == 0);

                ftl_assert(wpp->pl == 0);
            }
        }
    }
}

static void record_user_page(struct ssd *ssd, struct line *line,
                             struct ppa *ppa)
{
    uint64_t anchor_ts = ssd->tracker->current_time_ts;
    if (anchor_ts > 0) anchor_ts--;
    int current_offset = get_global_ppa_offset(&ssd->sp, ppa);
    sub_sblk_t *last_region = line->sub_sblk_num > 0 ?
        &line->sub_sblk_info[line->sub_sblk_num - 1] : NULL;

    if (last_region &&
        last_region->region_type == SUB_SBLK_REGION_USER_LTA &&
        last_region->sub_sblk_size < ssd->sp.pages_per_sub_sblk &&
        last_region->end_offset == (uint32_t)current_offset) {
        last_region->sub_sblk_size++;
        last_region->end_offset++;
        last_region->close_ts = anchor_ts + 1;
        return;
    }

    if (last_region) {
        last_region->next_open_ts = anchor_ts;
    } else if (line->prev_line_id >= 0) {
        struct line *previous = &ssd->lm.lines[line->prev_line_id];
        if (previous->version == line->prev_line_version &&
            previous->type <= USER_WRITE_SBLK_G2 &&
            previous->sub_sblk_num > 0) {
            previous->sub_sblk_info[previous->sub_sblk_num - 1].next_open_ts = anchor_ts;
        }
        line->prev_line_id = -1;
    }
    sub_sblk_t *region = append_lift_extent(ssd, line, SUB_SBLK_REGION_USER_LTA,
                                            1, current_offset + 1, anchor_ts);
    region->close_ts = anchor_ts + 1;
}

static struct ppa get_new_page(struct ssd *ssd, int sblk_type, int write_type)
{
    struct write_pointer *wpp = &ssd->wp[sblk_type];
    struct ppa ppa;
    ppa.ppa = 0;
    ppa.g.ch = wpp->ch;
    ppa.g.lun = wpp->lun;
    ppa.g.pg = wpp->pg;
    ppa.g.blk = wpp->blk;
    ppa.g.pl = wpp->pl;
    ftl_assert(ppa.g.pl == 0);
    if (ssd->tracker->strategy == LIFT && write_type == USER_IO)
        record_user_page(ssd, wpp->curline, &ppa);
    ssd->state.writes[sblk_type]++;
    return ppa;
}

static void ssd_init_params(struct ssdparams *spp, FemuCtrl *n)
{
    spp->logical_space_size = n->memsz * 256;
    spp->secsz = n->bb_params.secsz;
    spp->secs_per_pg = n->bb_params.secs_per_pg;
    spp->pgs_per_blk = n->bb_params.pgs_per_blk;
    spp->blks_per_pl = n->bb_params.blks_per_pl;
    spp->pls_per_lun = n->bb_params.pls_per_lun;
    spp->luns_per_ch = n->bb_params.luns_per_ch;
    spp->nchs = n->bb_params.nchs;

    spp->pg_rd_lat = n->bb_params.pg_rd_lat;
    spp->pg_wr_lat = n->bb_params.pg_wr_lat;
    spp->blk_er_lat = n->bb_params.blk_er_lat;
    spp->ch_xfer_lat = n->bb_params.ch_xfer_lat;

    spp->secs_per_blk = spp->secs_per_pg * spp->pgs_per_blk;
    spp->secs_per_pl = spp->secs_per_blk * spp->blks_per_pl;
    spp->secs_per_lun = spp->secs_per_pl * spp->pls_per_lun;
    spp->secs_per_ch = spp->secs_per_lun * spp->luns_per_ch;
    spp->tt_secs = (int64_t)spp->secs_per_ch * spp->nchs;

    spp->pgs_per_pl = spp->pgs_per_blk * spp->blks_per_pl;
    spp->pgs_per_lun = spp->pgs_per_pl * spp->pls_per_lun;
    spp->pgs_per_ch = spp->pgs_per_lun * spp->luns_per_ch;
    spp->tt_pgs = spp->pgs_per_ch * spp->nchs;

    spp->blks_per_lun = spp->blks_per_pl * spp->pls_per_lun;
    spp->blks_per_ch = spp->blks_per_lun * spp->luns_per_ch;
    spp->tt_blks = spp->blks_per_ch * spp->nchs;

    spp->pls_per_ch =  spp->pls_per_lun * spp->luns_per_ch;
    spp->tt_pls = spp->pls_per_ch * spp->nchs;

    spp->tt_luns = spp->luns_per_ch * spp->nchs;

    spp->blks_per_line = spp->tt_luns;
    spp->pgs_per_line = spp->blks_per_line * spp->pgs_per_blk;
    spp->secs_per_line = spp->pgs_per_line * spp->secs_per_pg;
    spp->tt_lines = spp->blks_per_lun;
    spp->sub_sblk_num_per_line = n->sentient_params.sub_sblk_num;
    spp->pages_per_sub_sblk = spp->pgs_per_line / spp->sub_sblk_num_per_line;
    spp->gc_thres_lines_high = GC_RESERVE_LINES;
    spp->enable_gc_delay = true;

}

static void ssd_init_nand_page(struct nand_page *pg, struct ssdparams *spp)
{
    pg->nsecs = spp->secs_per_pg;
#ifndef FEMU_FTL_USERSPACE
    if (!pg->sec) pg->sec = g_malloc0(sizeof(nand_sec_status_t) * pg->nsecs);
    for (int i = 0; i < pg->nsecs; i++) {
        pg->sec[i] = SEC_FREE;
    }
#endif
    pg->status = PG_FREE;
}

static void ssd_init_nand_blk(struct nand_block *blk, struct ssdparams *spp)
{
    blk->npgs = spp->pgs_per_blk;
    if (!blk->pg) blk->pg = g_malloc0(sizeof(struct nand_page) * blk->npgs);
    for (int i = 0; i < blk->npgs; i++) {
        ssd_init_nand_page(&blk->pg[i], spp);
    }
    blk->ipc = 0;
    blk->vpc = 0;
    blk->erase_cnt = 0;
    blk->wp = 0;
}

static void ssd_init_nand_plane(struct nand_plane *pl, struct ssdparams *spp)
{
    pl->nblks = spp->blks_per_pl;
    if (!pl->blk) pl->blk = g_malloc0(sizeof(struct nand_block) * pl->nblks);
    for (int i = 0; i < pl->nblks; i++) {
        ssd_init_nand_blk(&pl->blk[i], spp);
    }
}

static void ssd_init_nand_lun(struct nand_lun *lun, struct ssdparams *spp)
{
    lun->npls = spp->pls_per_lun;
    if (!lun->pl) {
        lun->pl = g_malloc0(sizeof(struct nand_plane) * lun->npls);
    }
    for (int i = 0; i < lun->npls; i++) {
        ssd_init_nand_plane(&lun->pl[i], spp);
    }
    lun->next_lun_avail_time = lun->gc_endtime = 0;
    lun->busy = false;
}

static void ssd_init_ch(struct ssd_channel *ch, struct ssdparams *spp)
{
    ch->nluns = spp->luns_per_ch;
    if (!ch->lun) ch->lun = g_malloc0(sizeof(struct nand_lun) * ch->nluns);
    for (int i = 0; i < ch->nluns; i++) {
        ssd_init_nand_lun(&ch->lun[i], spp);
    }
    ch->next_ch_avail_time = 0;
    ch->busy = 0;
}

static void ssd_init_maptbl(struct ssd *ssd)
{
    struct ssdparams *spp = &ssd->sp;

    if (!ssd->maptbl) ssd->maptbl = g_malloc0(sizeof(struct ppa) * spp->tt_pgs);
    for (int i = 0; i < spp->tt_pgs; i++) {
        ssd->maptbl[i].ppa = UNMAPPED_PPA;
    }
}

static void ssd_init_rmap(struct ssd *ssd)
{
    struct ssdparams *spp = &ssd->sp;

    if (!ssd->rmap) ssd->rmap = g_malloc0(sizeof(uint64_t) * spp->tt_pgs);
    for (int i = 0; i < spp->tt_pgs; i++) {
        ssd->rmap[i] = INVALID_LPN;
    }
}

void ssd_destroy(struct ssd *ssd)
{
    if (!ssd) return;
#ifndef FEMU_FTL_USERSPACE
    if (ssd->ftl_thread_running) {
        qatomic_set(&ssd->stop_ftl, true);
        qemu_thread_join(&ssd->ftl_thread);
    }
#endif
    tracker_clear(ssd->tracker);
    g_free(ssd->tracker);
    g_free(ssd->classifer);
    for (int i = 0; i < ssd->lm.tt_lines; ++i)
        g_free(ssd->lm.lines[i].sub_sblk_info);
    g_free(ssd->lm.lines);
    g_free(ssd->wp);
    g_free(ssd->maptbl);
    g_free(ssd->rmap);
    for (int i = 0; i < ssd->sp.nchs; i++) {
        struct ssd_channel *ch = &ssd->ch[i];
        for (int j = 0; j < ch->nluns; j++) {
            struct nand_lun *lun = &ch->lun[j];
            for (int k = 0; k < lun->npls; k++) {
                struct nand_plane *pl = &lun->pl[k];
                for (int b = 0; b < pl->nblks; b++) {
                    struct nand_block *blk = &pl->blk[b];
#ifndef FEMU_FTL_USERSPACE
                    for (int p = 0; p < blk->npgs; ++p) g_free(blk->pg[p].sec);
#endif
                    g_free(blk->pg);
                }
                g_free(pl->blk);
            }
            g_free(lun->pl);
        }
        g_free(ch->lun);
    }
    g_free(ssd->ch);
    *ssd = (struct ssd){0};
}

bool ssd_init(FemuCtrl *n)
{
    struct ssd *ssd = n->ssd;
    struct ssdparams *spp = &ssd->sp;
    if (!ssd_valid_config(n)) return false;
    ssd_init_params(spp, n);
    ssd->cfg = n->sentient_params;
    ssd->state = (struct ssd_state){ .free_page_count = spp->tt_pgs };
    tracker_init(ssd, &ssd->cfg);
    if (!ssd->classifer) ssd->classifer = g_new0(Classifier, 1);
    *ssd->classifer = (Classifier){ .strategy = ssd->cfg.classifier_strategy,
                                  .threshold = UINT64_MAX };
    if (!ssd->ch) ssd->ch = g_new0(struct ssd_channel, spp->nchs);
    for (int i = 0; i < spp->nchs; i++) ssd_init_ch(&ssd->ch[i], spp);
    ssd_init_maptbl(ssd);
    ssd_init_rmap(ssd);
    ssd_init_lines(ssd);
    ssd_init_write_pointer(ssd);
    ssd_core_reset_state(ssd);
#ifndef FEMU_FTL_USERSPACE
    if (!ssd->ftl_thread_running) {
        qemu_thread_create(&ssd->ftl_thread, "FEMU-FTL-Thread", ftl_thread, n, QEMU_THREAD_JOINABLE);
        ssd->ftl_thread_running = true;
    }
#endif
    return true;
}

void ssd_core_disable_delay(struct ssd *ssd)
{
    if (!ssd) {
        return;
    }
    ssd->sp.pg_rd_lat = 0;
    ssd->sp.pg_wr_lat = 0;
    ssd->sp.blk_er_lat = 0;
    ssd->sp.ch_xfer_lat = 0;
}

void ssd_core_reset_state(struct ssd *ssd)
{
    struct ssd_state *st = &ssd->state;
    st->total_write_count = st->total_read_count = st->total_erase_count = 0;
    st->gc_trigger_count = st->gc_write_count = st->gc_read_count = 0;
    st->user_write_count = st->user_read_count = 0;
    st->cutoff_pages = st->saturations = 0;
    st->skipped_extents = st->skipped_pages = 0;
    st->fallback_samples = st->recovered_samples = 0;
    memset(st->writes, 0, sizeof(st->writes));
    ssd->tracker->available = ssd->tracker->unavailable = 0;
    ssd->classifer->updates = 0;
    st->peak_bytes = 0;
    memset(st->peak, 0, sizeof(st->peak));
    sample_metadata(ssd);
}

void ssd_core_reset_accumulated_state(struct ssd *ssd)
{
    struct ssd_state *st = &ssd->state;
    st->_accumulated_write_count = st->_accumulated_read_count = 0;
    st->_accumulated_erase_count = st->_accumulated_gc_trigger_count = 0;
    st->_accumulated_user_write_count = st->_accumulated_user_read_count = 0;
    st->_accumulated_gc_write_count = st->_accumulated_gc_read_count = 0;
}

void ssd_core_report_state(FemuCtrl *n)
{
    struct ssd *ssd = n->ssd;
    struct ssd_state *st = &ssd->state;
    Tracker *t = ssd->tracker;
    uint64_t u = st->user_write_count, gc = st->gc_write_count;
    uint64_t peak = st->peak_bytes + t->baseline_bytes;
    double waf = u ? (double)st->total_write_count / u : 0;
    const char *names[] = {"Accurate", "Chunk", "LRU", "LiFT"};
    const char *policy = ssd->classifer->strategy == NO_SEPARATION ? "NoSep" : names[t->strategy];
    femu_log("FTL layout: policy=%s logical_pages=%d segment_pages=%d subsegments=%d "
             "op_percent=%u gc_policy=%u\n", policy, ssd->sp.logical_space_size,
             ssd->sp.pgs_per_line, ssd->sp.sub_sblk_num_per_line,
             ssd->cfg.op_percent, ssd->cfg.gc_policy);
    if (t->strategy == LIFT) {
        femu_log("LiFT memory: peak_bytes=%"PRIu64" timestamp_bytes=%u watermark_pct=%u\n",
                 peak, ssd->cfg.timestamp_bytes, LIFT_GC_WATERMARK_PERCENT);
        femu_log("LiFT peak records: user=%"PRIu64" gc1=%"PRIu64" gc2=%"PRIu64" gc3=%"PRIu64" holes=%"PRIu64"\n",
                 st->peak[1], st->peak[2], st->peak[3], st->peak[4], st->peak[5]);
        femu_log("GC history: skipped_extents=%"PRIu64" skipped_pages=%"PRIu64" cutoff_pages=%"PRIu64"\n",
                 st->skipped_extents, st->skipped_pages, st->cutoff_pages);
        femu_log("UI samples: recovered=%"PRIu64" fallback=%"PRIu64" saturations=%"PRIu64"\n",
                 st->recovered_samples, st->fallback_samples, st->saturations);
    } else if (t->strategy == CHUNK) {
        femu_log("Chunk memory: peak_bytes=%"PRIu64" budget_bytes=%"PRIu64" chunk_pages=%u entries=%"PRIu64" timestamp_bytes=%u\n",
                 peak, ssd->cfg.budget_bytes, t->chunk_size, t->entries, ssd->cfg.timestamp_bytes);
    } else if (t->strategy == LRU) {
        femu_log("LRU memory: peak_bytes=%"PRIu64" budget_bytes=%"PRIu64" entries=%"PRIu64" lru_node_bytes=%u\n",
                 peak, ssd->cfg.budget_bytes, t->entries, LRU_NODE_BYTES);
    } else if (ssd->classifer->strategy == KMEANS) {
        femu_log("Accurate memory: peak_bytes=%"PRIu64" timestamp_bytes=%u\n",
                 peak, ssd->cfg.timestamp_bytes);
    }
    if (ssd->classifer->strategy == KMEANS) {
        femu_log("UI tracking: available=%"PRIu64" unavailable=%"PRIu64" histogram_bytes=%"PRIu64"\n",
                 t->available, t->unavailable, (uint64_t)t->uid.bins * ssd->cfg.counter_bytes);
        if (ssd->classifer->threshold != UINT64_MAX)
            femu_log("K-Means: threshold_pages=%"PRIu64" updates=%"PRIu64"\n",
                     ssd->classifer->threshold, ssd->classifer->updates);
    }
    femu_log("Group writes: g1=%"PRIu64" g2=%"PRIu64" g3=%"PRIu64" g4=%"PRIu64" g5=%"PRIu64" g6=%"PRIu64"\n",
             st->writes[0], st->writes[1], st->writes[2], st->writes[3], st->writes[4], st->writes[5]);
    femu_log("FTL writes: user=%"PRIu64" gc=%"PRIu64" total=%"PRIu64" gc_count=%"PRIu64" waf=%.12f\n",
             u, gc, st->total_write_count, st->gc_trigger_count, waf);
    fflush(stdout);
}

static inline bool valid_ppa(struct ssd *ssd, struct ppa *ppa)
{
    struct ssdparams *spp = &ssd->sp;
    int ch = ppa->g.ch;
    int lun = ppa->g.lun;
    int pl = ppa->g.pl;
    int blk = ppa->g.blk;
    int pg = ppa->g.pg;
    int sec = ppa->g.sec;

    if (ch >= 0 && ch < spp->nchs && lun >= 0 && lun < spp->luns_per_ch && pl >=
        0 && pl < spp->pls_per_lun && blk >= 0 && blk < spp->blks_per_pl && pg
        >= 0 && pg < spp->pgs_per_blk && sec >= 0 && sec < spp->secs_per_pg)
        return true;

    return false;
}

static inline bool valid_lpn(struct ssd *ssd, uint64_t lpn)
{
    return lpn < (uint64_t)ssd->sp.logical_space_size;
}

static inline bool mapped_ppa(struct ppa *ppa)
{
    return !(ppa->ppa == UNMAPPED_PPA);
}

static inline struct ssd_channel *get_ch(struct ssd *ssd, struct ppa *ppa)
{
    return &(ssd->ch[ppa->g.ch]);
}

static inline struct nand_lun *get_lun(struct ssd *ssd, struct ppa *ppa)
{
    struct ssd_channel *ch = get_ch(ssd, ppa);
    return &(ch->lun[ppa->g.lun]);
}

static inline struct nand_plane *get_pl(struct ssd *ssd, struct ppa *ppa)
{
    struct nand_lun *lun = get_lun(ssd, ppa);
    return &(lun->pl[ppa->g.pl]);
}

static inline struct nand_block *get_blk(struct ssd *ssd, struct ppa *ppa)
{
    struct nand_plane *pl = get_pl(ssd, ppa);
    return &(pl->blk[ppa->g.blk]);
}

static inline struct line *get_line(struct ssd *ssd, struct ppa *ppa)
{
    return &(ssd->lm.lines[ppa->g.blk]);
}

static inline struct nand_page *get_pg(struct ssd *ssd, struct ppa *ppa)
{
    struct nand_block *blk = get_blk(ssd, ppa);
    return &(blk->pg[ppa->g.pg]);
}

static void update_ssd_state(struct ssd *ssd, struct ppa *ppa, struct nand_cmd *ncmd) {
    if (!ssd || !ppa || !ncmd) {
        femu_err("Invalid arguments to update_ssd_state\n");
        return;
    }
    bool is_gc_cmd = (ncmd->type == GC_IO);
    switch (ncmd->cmd) {
        case NAND_READ:
            ssd->state._accumulated_read_count++;
            ssd->state.total_read_count++;
            if (is_gc_cmd) {
                ssd->state.gc_read_count++;
                ssd->state._accumulated_gc_read_count++;
            } else {
                ssd->state.user_read_count++;
                ssd->state._accumulated_user_read_count++;
            }
            break;
        case NAND_WRITE:
            ssd->state._accumulated_write_count++;
            ssd->state.total_write_count++;
            if (is_gc_cmd) {
                ssd->state.gc_write_count++;
                ssd->state._accumulated_gc_write_count++;
            } else {
                ssd->state.user_write_count++;
                ssd->state._accumulated_user_write_count++;
            }
            break;
        case NAND_ERASE:
            ssd->state._accumulated_erase_count++;
            ssd->state.total_erase_count++;
            break;
        default:
            break;
    }
}

static uint64_t ssd_advance_status(struct ssd *ssd, struct ppa *ppa, struct
        nand_cmd *ncmd)
{
    int c = ncmd->cmd;
#ifdef FEMU_FTL_USERSPACE
    uint64_t cmd_stime = ncmd->stime;
#else
    uint64_t cmd_stime = (ncmd->stime == 0) ? \
        qemu_clock_get_ns(QEMU_CLOCK_REALTIME) : ncmd->stime;
#endif
    uint64_t nand_stime;
    struct ssdparams *spp = &ssd->sp;
    struct nand_lun *lun = get_lun(ssd, ppa);
    uint64_t lat = 0;

    update_ssd_state(ssd, ppa, ncmd);

    switch (c) {
    case NAND_READ:

        nand_stime = (lun->next_lun_avail_time < cmd_stime) ? cmd_stime : \
                     lun->next_lun_avail_time;
        lun->next_lun_avail_time = nand_stime + spp->pg_rd_lat;
        lat = lun->next_lun_avail_time - cmd_stime;

        break;

    case NAND_WRITE:

        nand_stime = (lun->next_lun_avail_time < cmd_stime) ? cmd_stime : \
                     lun->next_lun_avail_time;
        lun->next_lun_avail_time = nand_stime + spp->pg_wr_lat;
        lat = lun->next_lun_avail_time - cmd_stime;

        break;

    case NAND_ERASE:

        nand_stime = (lun->next_lun_avail_time < cmd_stime) ? cmd_stime : \
                     lun->next_lun_avail_time;
        lun->next_lun_avail_time = nand_stime + spp->blk_er_lat;

        lat = lun->next_lun_avail_time - cmd_stime;
        break;

    default:
        ftl_err("Unsupported NAND command: 0x%x\n", c);
    }

    return lat;
}

static void mark_page_invalid(struct ssd *ssd, struct ppa *ppa)
{
    struct line_mgmt *lm = &ssd->lm;
    struct ssdparams *spp = &ssd->sp;
    struct nand_block *blk = NULL;
    struct nand_page *pg = NULL;
    bool was_full_line = false;
    struct line *line;

    pg = get_pg(ssd, ppa);
    ftl_assert(pg->status == PG_VALID);
    pg->status = PG_INVALID;

    blk = get_blk(ssd, ppa);
    ftl_assert(blk->ipc >= 0 && blk->ipc < spp->pgs_per_blk);
    blk->ipc++;
    ftl_assert(blk->vpc > 0 && blk->vpc <= spp->pgs_per_blk);
    blk->vpc--;

    line = get_line(ssd, ppa);
    ftl_assert(line->ipc >= 0 && line->ipc < spp->pgs_per_line);
    if (line->vpc == spp->pgs_per_line) {
        ftl_assert(line->ipc == 0);
        was_full_line = true;
    }
    line->ipc++;

    ftl_assert(line->vpc > 0 && line->vpc <= spp->pgs_per_line);
    line->vpc--;
    if (was_full_line) {
        QTAILQ_REMOVE(&lm->full_line_list, line, entry);
        lm->full_line_cnt--;
        lm->victim_line_cnt++;
    }
}

static void mark_page_valid(struct ssd *ssd, struct ppa *ppa)
{
    struct nand_block *blk = NULL;
    struct nand_page *pg = NULL;
    struct line *line;

    pg = get_pg(ssd, ppa);
    ftl_assert(pg->status == PG_FREE);
    pg->status = PG_VALID;

    blk = get_blk(ssd, ppa);
    ftl_assert(blk->vpc >= 0 && blk->vpc < ssd->sp.pgs_per_blk);
    blk->vpc++;

    line = get_line(ssd, ppa);
    ftl_assert(line->vpc >= 0 && line->vpc < ssd->sp.pgs_per_line);
    line->vpc++;

}

static void mark_block_free(struct ssd *ssd, struct ppa *ppa)
{
    struct ssdparams *spp = &ssd->sp;
    struct nand_block *blk = get_blk(ssd, ppa);
    struct nand_page *pg = NULL;

    for (int i = 0; i < spp->pgs_per_blk; i++) {
        pg = &blk->pg[i];
        ftl_assert(pg->nsecs == spp->secs_per_pg);
        pg->status = PG_FREE;
    }

    ftl_assert(blk->npgs == spp->pgs_per_blk);
    blk->ipc = 0;
    blk->vpc = 0;
    blk->erase_cnt++;
}

static void gc_read_page(struct ssd *ssd, struct ppa *ppa)
{
    if (ssd->sp.enable_gc_delay) {
        struct nand_cmd gcr;
        gcr.type = GC_IO;
        gcr.cmd = NAND_READ;
        gcr.stime = 0;
        ssd_advance_status(ssd, ppa, &gcr);
    }
}

static int get_sblk_type_by_ppa(struct ssd *ssd, struct ppa *ppa)
{
    return ssd->lm.lines[ppa->g.blk].type;
}

static void gc_write_page(struct ssd *ssd, struct ppa *old_ppa)
{
    struct ppa new_ppa;
    struct nand_lun *new_lun;
    uint64_t lpn = get_rmap_ent(ssd, old_ppa);
    int type = get_sblk_type_by_ppa(ssd, old_ppa);
    int target_sblk_type = classify_gc(ssd->classifer, type);
    ftl_assert(valid_lpn(ssd, lpn));
    new_ppa = get_new_page(ssd, target_sblk_type, GC_IO);
    set_maptbl_ent(ssd, lpn, &new_ppa);
    set_rmap_ent(ssd, lpn, &new_ppa);

    mark_page_valid(ssd, &new_ppa);

    ssd_advance_write_pointer(ssd, target_sblk_type);

    if (ssd->sp.enable_gc_delay) {
        struct nand_cmd gcw;
        gcw.type = GC_IO;
        gcw.cmd = NAND_WRITE;
        gcw.stime = 0;
        ssd_advance_status(ssd, &new_ppa, &gcw);
    } else {
        struct nand_cmd copy = { .type = GC_IO, .cmd = NAND_WRITE };
        update_ssd_state(ssd, &new_ppa, &copy);
    }
    new_lun = get_lun(ssd, &new_ppa);
    new_lun->gc_endtime = new_lun->next_lun_avail_time;
}

static struct line *peek_victim_line(struct ssd *ssd)
{
    struct line_mgmt *lm = &ssd->lm;
    struct line *victim_line = NULL;
    double max_cb_value = -1.0;
    for (int i = 0; i < ssd->sp.tt_lines; i++) {
        struct line *line = &lm->lines[i];
        if (line->vpc == ssd->sp.pgs_per_line || line->vpc + line->ipc != ssd->sp.pgs_per_line) {
            continue;
        }
        if (ssd->cfg.gc_policy == GC_GREEDY) {
            if (!victim_line || line->vpc < victim_line->vpc ||
                (line->vpc == victim_line->vpc && line->sealed_ts < victim_line->sealed_ts))
                victim_line = line;
            continue;
        }
        double util = (double)(line->vpc) / (double)(ssd->sp.pgs_per_line);
        if (util > 1.1) {
            femu_err("Line %d has invalid utilization: %lf\n", line->id, util);
            abort();
        }
        double line_age = ssd->tracker->current_time_ts - line->sealed_ts;
        double cb_value = util == 0 ? INFINITY : (1 - util) * line_age / util;
        if (cb_value > max_cb_value) {
            max_cb_value = cb_value;
            victim_line = line;
        }
    }
    if (!victim_line) {
        return NULL;
    }
    return victim_line;
}

static void clean_one_block(struct ssd *ssd, struct ppa *ppa)
{
    struct ssdparams *spp = &ssd->sp;
    struct nand_page *pg_iter = NULL;
    int cnt = 0;

    for (int pg = 0; pg < spp->pgs_per_blk; pg++) {
        ppa->g.pg = pg;
        pg_iter = get_pg(ssd, ppa);

        ftl_assert(pg_iter->status != PG_FREE);
        if (pg_iter->status == PG_VALID) {
            gc_read_page(ssd, ppa);

            gc_write_page(ssd, ppa);
            cnt++;
        }
    }
    int released_pages = spp->pgs_per_blk - cnt;
    ssd->state.free_page_count += released_pages;
    ssd->state.invalid_page_count -= released_pages;

    ftl_assert(get_blk(ssd, ppa)->vpc == cnt);
}

static bool pause_gc_history(struct ssd *ssd, uint32_t pages)
{
    uint64_t capacity = ssd->sp.logical_space_size;
    if (!pages || live_tracking_bytes(ssd) * 256ULL * 100 < capacity * LIFT_GC_WATERMARK_PERCENT)
        return false;
    ssd->state.skipped_extents++;
    ssd->state.skipped_pages += pages;
    return true;
}

static void clean_lift_extent(struct ssd *ssd, struct line *victim_line,
                              const sub_sblk_t *src_region, int region_start_offset,
                              int dst_sblk_type)
{
    struct ssdparams *spp = &ssd->sp;
    int region_end_offset = src_region->end_offset;
    int region_size = src_region->sub_sblk_size;
    int dst_region_type;
    int valid_pages = 0;
    int released_pages;
    struct ppa ppa = { .ppa = 0 };

    ftl_assert(region_end_offset - region_start_offset == region_size);
    int gc_depth = extent_gc_depth(src_region->region_type);
    dst_region_type = gc_depth >= 0 && gc_depth < LIFT_GC_GENERATIONS ?
        src_region->region_type + 1 : SUB_SBLK_REGION_HOLE;

    ppa.g.blk = victim_line->id;
    ppa.g.pl = 0;
    for (int offset = region_start_offset; offset < region_end_offset; offset++) {
        global_ppa_offset_to_ppa(spp, offset, &ppa);
        if (get_pg(ssd, &ppa)->status == PG_VALID) {
            valid_pages++;
        }
    }
    if (valid_pages == 0) {
        released_pages = region_size;
        ssd->state.free_page_count += released_pages;
        ssd->state.invalid_page_count -= released_pages;
        return;
    }

    struct write_pointer *dst_wp = &ssd->wp[dst_sblk_type];
    struct line *first_dst_line = dst_wp->curline;
    struct ppa dst_ppa = { .ppa = 0 };
    dst_ppa.g.blk = dst_wp->curline->id;
    dst_ppa.g.pg = dst_wp->pg;
    dst_ppa.g.pl = dst_wp->pl;
    dst_ppa.g.lun = dst_wp->lun;
    dst_ppa.g.ch = dst_wp->ch;
    int dst_start_offset = get_global_ppa_offset(spp, &dst_ppa);
    int first_fragment_pages = MIN(valid_pages,
                                   spp->pgs_per_line - dst_start_offset);
    int overflow_pages = valid_pages - first_fragment_pages;
    int origin_first[2] = {-1, -1};
    int origin_last[2] = {-1, -1};
    int seen_valid_pages = 0;

    for (int offset = region_start_offset; offset < region_end_offset; offset++) {
        global_ppa_offset_to_ppa(spp, offset, &ppa);
        if (get_pg(ssd, &ppa)->status != PG_VALID) {
            continue;
        }
        int fragment = seen_valid_pages < first_fragment_pages ? 0 : 1;
        int source_local_offset = offset - region_start_offset;
        if (origin_first[fragment] < 0) {
            origin_first[fragment] = source_local_offset;
        }
        origin_last[fragment] = source_local_offset;
        seen_valid_pages++;
    }
    ftl_assert(seen_valid_pages == valid_pages);

    int types[2] = {dst_region_type, dst_region_type};
    uint64_t anchors[2] = {0, 0};
    uint8_t slopes[2] = {0, 0};
    int counts[2] = {first_fragment_pages, overflow_pages};
    if (gc_depth >= 0 && dst_region_type == SUB_SBLK_REGION_HOLE)
        ssd->state.cutoff_pages += valid_pages;
    for (int f = 0; dst_region_type != SUB_SBLK_REGION_HOLE && f < 2 && counts[f] > 0; f++) {
        long double slope;
        if (src_region->region_type == SUB_SBLK_REGION_USER_LTA) {
            uint64_t end = src_region->next_open_ts ?
                src_region->next_open_ts : src_region->close_ts;
            anchors[f] = lift_user_time(src_region->open_ts, end,
                                       region_size, origin_first[f]);
            uint64_t last = lift_user_time(src_region->open_ts, end,
                                          region_size, origin_last[f]);
            slope = lift_first_gc_slope(anchors[f], last, counts[f]);
        } else {
            long double old = lift_alpha_decode(src_region->slope_q);
            anchors[f] = lift_affine_time(src_region->open_ts,
                origin_first[f], old, ssd->tracker->current_time_ts);
            slope = lift_reinherit_slope(old, origin_first[f],
                                         origin_last[f], counts[f]);
        }
        if (pause_gc_history(ssd, counts[f])) {
            types[f] = SUB_SBLK_REGION_HOLE;
            anchors[f] = 0;
            continue;
        }
        int saturated;
        slopes[f] = lift_alpha_encode(slope, &saturated);
        ssd->state.saturations += saturated;
    }

    append_gc_fragment(ssd, first_dst_line, types[0], dst_start_offset,
                       first_fragment_pages, anchors[0], slopes[0]);

    for (int offset = region_start_offset; offset < region_end_offset; offset++) {
        global_ppa_offset_to_ppa(spp, offset, &ppa);
        if (get_pg(ssd, &ppa)->status == PG_VALID) {
            gc_read_page(ssd, &ppa);
            gc_write_page(ssd, &ppa);
        }
    }

    if (overflow_pages > 0) {
        struct line *second_dst_line = ssd->wp[dst_sblk_type].curline;
        ftl_assert(second_dst_line != first_dst_line);
        append_gc_fragment(ssd, second_dst_line, types[1], 0,
                           overflow_pages, anchors[1], slopes[1]);
    }

    released_pages = region_size - valid_pages;
    ssd->state.free_page_count += released_pages;
    ssd->state.invalid_page_count -= released_pages;
}

static void mark_line_free(struct ssd *ssd, struct ppa *ppa)
{
    struct line_mgmt *lm = &ssd->lm;
    struct line *line = get_line(ssd, ppa);
    line->ipc = 0;
    line->vpc = 0;
    line->version++;
    line->prev_line_id = -1;

    for (int i = 0; i < line->sub_sblk_num; i++) {
        int type = line->sub_sblk_info[i].region_type;
        ftl_assert(ssd->state.live[type]);
        ssd->state.live[type]--;
    }
    line->sub_sblk_num = 0;

    QTAILQ_INSERT_TAIL(&lm->free_line_list, line, entry);
    lm->free_line_cnt++;
}

static int do_gc(struct ssd *ssd)
{
    struct line *victim_line = NULL;
    struct ssdparams *spp = &ssd->sp;
    struct nand_lun *lunp;
    struct ppa ppa = { .ppa = 0 };
    int ch, lun;

    victim_line = peek_victim_line(ssd);
    if (!victim_line) {
        return -1;
    }

    ssd->lm.victim_line_cnt--;
    ssd->state.gc_trigger_count++;
    ssd->state._accumulated_gc_trigger_count++;
    ppa.g.blk = victim_line->id;
    bool lift = ssd->tracker->strategy == LIFT;
    if (lift) {
        const sub_sblk_t hole = {
            .region_type = SUB_SBLK_REGION_HOLE,
            .sub_sblk_size = spp->pgs_per_line,
            .end_offset = spp->pgs_per_line,
        };
        int count = victim_line->sub_sblk_num;
        const sub_sblk_t *regions = count ? victim_line->sub_sblk_info : &hole;
        int destination = classify_gc(ssd->classifer, victim_line->type);
        int start = 0;
        for (int i = 0; i < (count ? count : 1); i++) {
            clean_lift_extent(ssd, victim_line, &regions[i], start, destination);
            start = regions[i].end_offset;
        }
        ftl_assert(start == spp->pgs_per_line);
    }

    for (ch = 0; ch < spp->nchs; ch++) {
        for (lun = 0; lun < spp->luns_per_ch; lun++) {
            ppa.g.ch = ch;
            ppa.g.lun = lun;
            ppa.g.pl = 0;
            lunp = get_lun(ssd, &ppa);
            if (!lift) clean_one_block(ssd, &ppa);
            mark_block_free(ssd, &ppa);
            if (spp->enable_gc_delay) {
                struct nand_cmd gce = { .type = GC_IO, .cmd = NAND_ERASE };
                ssd_advance_status(ssd, &ppa, &gce);
            }
            lunp->gc_endtime = lunp->next_lun_avail_time;
        }
    }
    mark_line_free(ssd, &ppa);
    return 0;
}

uint64_t ssd_read(struct ssd *ssd, uint64_t lba, uint32_t nsecs, int64_t stime)
{
    struct ssdparams *spp = &ssd->sp;
    struct ppa ppa;
    uint64_t start_lpn = lba / spp->secs_per_pg;
    uint64_t end_lpn = (lba + nsecs - 1) / spp->secs_per_pg;
    uint64_t lpn;
    uint64_t sublat, maxlat = 0;

    if (!nsecs || end_lpn < start_lpn || end_lpn >= (uint64_t)spp->logical_space_size) {
        ftl_err("start_lpn=%"PRIu64",tt_pgs=%d\n", start_lpn, ssd->sp.tt_pgs);
    }

    for (lpn = start_lpn; lpn <= end_lpn; lpn++) {
        ppa = get_maptbl_ent(ssd, lpn);
        if (!mapped_ppa(&ppa) || !valid_ppa(ssd, &ppa)) {
            continue;
        }

        struct nand_cmd srd;
        srd.type = USER_IO;
        srd.cmd = NAND_READ;
        srd.stime = stime;
        sublat = ssd_advance_status(ssd, &ppa, &srd);
        maxlat = (sublat > maxlat) ? sublat : maxlat;
    }

    return maxlat;
}

uint64_t ssd_write(struct ssd *ssd, uint64_t lba, uint32_t nsecs, int64_t stime)
{
    struct ssdparams *spp = &ssd->sp;
    uint64_t start_lpn = lba / spp->secs_per_pg;
    uint64_t end_lpn = (lba + nsecs - 1) / spp->secs_per_pg;
    struct ppa ppa;
    uint64_t maxlat = 0;

    if (!nsecs || end_lpn < start_lpn || end_lpn >= (uint64_t)spp->logical_space_size) {
        ftl_err("Write beyond logical capacity\n");
        return 0;
    }
    while (should_gc_high(ssd)) {
        if (do_gc(ssd) < 0) break;
    }
    for (uint64_t lpn = start_lpn; lpn <= end_lpn; lpn++) {
        struct line *line = NULL;
        ppa = get_maptbl_ent(ssd, lpn);
        if (mapped_ppa(&ppa)) {
            line = get_line(ssd, &ppa);
            mark_page_invalid(ssd, &ppa);
            set_rmap_ent(ssd, INVALID_LPN, &ppa);
            ssd->state.invalid_page_count++;
        } else {
            ssd->state.valid_page_count++;
        }
        ssd->state.free_page_count--;
        uint64_t ui = track_write(ssd, lpn, end_lpn, line, &ppa);
        int target_sblk_type = classify_user(ssd->classifer, ui);
        struct line *head = ssd->wp[target_sblk_type].curline;
        if (head->vpc + head->ipc == spp->pgs_per_line - 1) {
            while (should_gc_high(ssd)) {
                if (do_gc(ssd) < 0) break;
            }
        }
        ppa = get_new_page(ssd, target_sblk_type, USER_IO);
        set_maptbl_ent(ssd, lpn, &ppa);
        set_rmap_ent(ssd, lpn, &ppa);

        mark_page_valid(ssd, &ppa);

        ssd_advance_write_pointer(ssd, target_sblk_type);

        struct nand_cmd swr;
        swr.type = USER_IO;
        swr.cmd = NAND_WRITE;
        swr.stime = stime;

        uint64_t curlat = ssd_advance_status(ssd, &ppa, &swr);
        maxlat = (curlat > maxlat) ? curlat : maxlat;
    }

    return maxlat;
}

#ifndef FEMU_FTL_USERSPACE
static uint64_t ssd_dsm(FemuCtrl *n, struct ssd *ssd, NvmeRequest *req)
{
    struct NvmeCmd *cmd = &req->cmd;
    struct ssdparams *sp = &ssd->sp;
    struct ppa ppa;
    uint32_t dw10 = le32_to_cpu(cmd->cdw10);
    uint32_t dw11 = le32_to_cpu(cmd->cdw11);
    uint64_t prp1 = le64_to_cpu(cmd->dptr.prp1);
    uint64_t prp2 = le64_to_cpu(cmd->dptr.prp2);
    uint64_t start_lpn, end_lpn, lpn;

    if (dw11 & NVME_DSMGMT_AD) {
        uint16_t nr = (dw10 & 0xff) + 1;

        uint64_t slba;
        uint32_t nlb;

        NvmeDsmRange range[nr];

        dma_write_prp(n, (uint8_t *)range, sizeof(range), prp1, prp2);

        req->status = NVME_SUCCESS;
        for (int i = 0; i < nr; i++) {
            slba = le64_to_cpu(range[i].slba);
            nlb = le32_to_cpu(range[i].nlb);

            start_lpn = slba / sp->secs_per_pg;
            end_lpn = (slba + nlb - 1) / sp->secs_per_pg;

            for (lpn = start_lpn; lpn <= end_lpn; lpn++) {
                ppa = get_maptbl_ent(ssd, lpn);
                if (mapped_ppa(&ppa)) {
                    ssd->maptbl[lpn].ppa = UNMAPPED_PPA;
                    mark_page_invalid(ssd, &ppa);
                    set_rmap_ent(ssd, INVALID_LPN, &ppa);
                }
            }
        }
    }

    return 0;
}

static void *ftl_thread(void *arg)
{
    FemuCtrl *n = (FemuCtrl *)arg;
    struct ssd *ssd = n->ssd;
    NvmeRequest *req = NULL;
    uint64_t lat = 0;
    int rc;
    int i;

    while (!qatomic_read(ssd->dataplane_started_ptr)) {
        if (qatomic_read(&ssd->stop_ftl)) return NULL;
        usleep(100000);
    }

    ssd->to_ftl = n->to_ftl;
    ssd->to_poller = n->to_poller;

    while (!qatomic_read(&ssd->stop_ftl)) {
        for (i = 1; i <= n->nr_pollers; i++) {
            if (!ssd->to_ftl[i] || !femu_ring_count(ssd->to_ftl[i]))
                continue;

            rc = femu_ring_dequeue(ssd->to_ftl[i], (void *)&req, 1);
            if (rc != 1) continue;

            ftl_assert(req);
            switch (req->cmd.opcode) {
            case NVME_CMD_WRITE:
                lat = ssd_write(ssd, req->slba, req->nlb, req->stime);
                break;
            case NVME_CMD_READ:
                lat = ssd_read(ssd, req->slba, req->nlb, req->stime);
                break;
            case NVME_CMD_DSM:
                lat = ssd_dsm(n, ssd, req);
                break;
            default:
                lat = 0;
                break;
            }

            req->reqlat = lat;
            req->expire_time += lat;

            rc = femu_ring_enqueue(ssd->to_poller[i], (void *)&req, 1);
            if (rc != 1) {
                ftl_err("FTL to_poller enqueue failed\n");
            }
        }
    }

    return NULL;
}
#endif
