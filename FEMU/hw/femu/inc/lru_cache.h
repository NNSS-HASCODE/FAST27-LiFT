#ifndef FEMU_LRU_CACHE_H
#define FEMU_LRU_CACHE_H
#include <glib.h>
#include <stdint.h>

typedef struct LruNode {
    uint32_t lpn;
    uint64_t timestamp;
    struct LruNode *prev, *next;
} LruNode;

typedef struct {
    uint32_t *index;
    LruNode *head, *tail, *nodes;
    uint32_t size, capacity;
} LruCache;

void lru_init(LruCache *cache, uint32_t pages, uint32_t capacity);
uint64_t lru_touch(LruCache *cache, uint32_t lpn, uint64_t now);
void lru_destroy(LruCache *cache);
#endif
