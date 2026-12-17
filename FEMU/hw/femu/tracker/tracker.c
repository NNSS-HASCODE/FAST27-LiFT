#include "../bbssd/ftl.h"
#include "../inc/lift_time.h"

void tracker_clear(Tracker *t)
{
    if (!t) return;
    g_free(t->timestamps);
    g_free(t->uid.counts);
    lru_destroy(&t->lru);
    *t = (Tracker){0};
}

void tracker_init(struct ssd *ssd, const SentientSSDCtrlParams *cfg)
{
    Tracker *t = ssd->tracker;
    if (t) tracker_clear(t);
    else ssd->tracker = t = g_new0(Tracker, 1);
    t->strategy = cfg->tracker_strategy;
    if (cfg->classifier_strategy == NO_SEPARATION) return;
    uint64_t pages = ssd->sp.logical_space_size;
    uint64_t bytes = cfg->timestamp_bytes;
    uid_init(&t->uid, pages);
    if (t->strategy == LIFT) return;
    if (t->strategy == LRU) {
        const uint64_t entry = LRU_NODE_BYTES;
        uint64_t budget = cfg->budget_bytes ? cfg->budget_bytes :
                          pages * bytes / cfg->memory_scaling_factor;
        t->entries = MIN(pages, budget / entry);
        lru_init(&t->lru, pages, t->entries);
        t->baseline_bytes = t->entries * entry;
        return;
    }
    uint64_t factor = 1;
    if (t->strategy == CHUNK) {
        factor = cfg->memory_scaling_factor;
        if (cfg->tier) {
            factor = (256 * bytes + cfg->tier - 1) / cfg->tier;
        } else if (cfg->budget_bytes) {
            uint64_t slots = cfg->budget_bytes / bytes;
            factor = (pages + slots - 1) / slots;
        }
    }
    t->chunk_size = factor;
    t->entries = (pages + factor - 1) / factor;
    t->timestamps = g_new(uint64_t, t->entries);
    memset(t->timestamps, 0xff, t->entries * sizeof(uint64_t));
    t->baseline_bytes = t->entries * bytes;
}

uint64_t track_write(struct ssd *ssd, uint64_t lpn, uint64_t end,
                     struct line *line, struct ppa *old)
{
    Tracker *t = ssd->tracker;
    uint64_t now = t->current_time_ts++;
    if (ssd->classifer->strategy == NO_SEPARATION) return UINT64_MAX;
    uint64_t previous = UINT64_MAX;
    switch (t->strategy) {
    case ACCURATE:
        previous = t->timestamps[lpn];
        t->timestamps[lpn] = now;
        break;
    case CHUNK: {
        uint64_t chunk = lpn / t->chunk_size;
        previous = t->timestamps[chunk];
        if (lpn == end || (lpn + 1) / t->chunk_size != chunk)
            t->timestamps[chunk] = now;
        break;
    }
    case LRU:
        previous = lru_touch(&t->lru, lpn, now);
        break;
    case LIFT:
        if (line) recover_timestamp(&ssd->sp, line, old, &previous);
        break;
    }
    uint64_t ui = UINT64_MAX;
    if (previous != UINT64_MAX) {
        t->available++;
        ui = now - MIN(now, previous);
    } else {
        t->unavailable++;
        if (t->strategy == CHUNK || t->strategy == LRU)
            ui = ssd->sp.logical_space_size;
    }
    if (ui != UINT64_MAX) {
        uid_add(&t->uid, ui);
        if (t->strategy == LIFT) ssd->state.recovered_samples++;
    } else if (line && t->strategy == LIFT) {
        uid_add(&t->uid, ssd->sp.logical_space_size);
        ssd->state.fallback_samples++;
    }
    if (t->current_time_ts % t->uid.window == 0) {
        update_threshold(ssd->classifer, &t->uid);
        uid_reset(&t->uid);
    }
    return ui;
}

int get_global_ppa_offset(struct ssdparams *spp, struct ppa *ppa)
{
    return (ppa->g.pg * spp->tt_luns + ppa->g.lun * spp->nchs + ppa->g.ch);
}

void global_ppa_offset_to_ppa(struct ssdparams *spp, int global_ppa_offset, struct ppa *ppa)
{
    ppa->g.ch = global_ppa_offset % spp->nchs;
    global_ppa_offset /= spp->nchs;
    ppa->g.lun = global_ppa_offset % spp->luns_per_ch;
    global_ppa_offset /= spp->luns_per_ch;
    ppa->g.pg = global_ppa_offset % spp->pgs_per_blk;
    ppa->g.pl = 0;
}

bool recover_timestamp(struct ssdparams *spp,
                       struct line *line,
                       struct ppa *ppa,
                       uint64_t *last_access_time)
{
    if (!spp || !line || !ppa || !last_access_time ||
        !line->sub_sblk_info || line->sub_sblk_num <= 0) {
        return false;
    }

    int ppa_offset = get_global_ppa_offset(spp, ppa);
    int lo = 0;
    int hi = line->sub_sblk_num;
    if (line->sub_sblk_info[0].region_type == SUB_SBLK_REGION_USER_LTA) {
        if (spp->pages_per_sub_sblk <= 0 || ppa_offset < 0) return false;
        lo = ppa_offset / spp->pages_per_sub_sblk;
        hi = lo;
    }
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if ((uint32_t)ppa_offset < line->sub_sblk_info[mid].end_offset) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    if (lo >= line->sub_sblk_num) {
        return false;
    }

    sub_sblk_t *region = &line->sub_sblk_info[lo];
    int start_offset = lo == 0 ? 0 :
                       line->sub_sblk_info[lo - 1].end_offset;
    if (ppa_offset < start_offset || (uint32_t)ppa_offset >= region->end_offset ||
        (uint32_t)region->sub_sblk_size != region->end_offset - start_offset) {
        return false;
    }

    uint64_t recovered_ts = region->open_ts;
    int local_offset = ppa_offset - start_offset;
    if (region->region_type == SUB_SBLK_REGION_USER_LTA) {
        uint64_t end = region->next_open_ts ? region->next_open_ts : region->close_ts;
        if (end <= region->open_ts) return false;
        recovered_ts = lift_user_time(region->open_ts, end,
                                      region->sub_sblk_size, local_offset);
    } else if (region->region_type == SUB_SBLK_REGION_GC_LINEAR ||
               region->region_type == SUB_SBLK_REGION_GC_SECOND ||
               region->region_type == SUB_SBLK_REGION_GC_THIRD) {
        recovered_ts = lift_affine_time(region->open_ts, local_offset,
                                       lift_alpha_decode(region->slope_q), UINT64_MAX);
    } else {
        return false;
    }

    *last_access_time = recovered_ts;
    return true;
}
