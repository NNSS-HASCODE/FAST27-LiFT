#ifndef FEMU_TRACKER_H
#define FEMU_TRACKER_H
#include "../inc/lru_cache.h"
#include "../cdf/cdf.h"
#include <stdbool.h>

enum { ACCURATE = 0, CHUNK = 1, LRU = 2, LIFT = 3 };
struct line;
struct ppa;
struct ssd;
struct ssdparams;

typedef struct {
    int strategy;
    uint64_t current_time_ts, *timestamps;
    uint32_t chunk_size;
    LruCache lru;
    UID uid;
    uint64_t available, unavailable, baseline_bytes;
    uint64_t entries;
} Tracker;

void tracker_clear(Tracker *t);
void tracker_init(struct ssd *ssd, const SentientSSDCtrlParams *cfg);
uint64_t track_write(struct ssd *ssd, uint64_t lpn, uint64_t end,
                     struct line *line, struct ppa *old);
int get_global_ppa_offset(struct ssdparams *spp, struct ppa *ppa);
void global_ppa_offset_to_ppa(struct ssdparams *spp, int offset, struct ppa *ppa);
bool recover_timestamp(struct ssdparams *spp, struct line *line, struct ppa *ppa,
                       uint64_t *previous);
#endif
