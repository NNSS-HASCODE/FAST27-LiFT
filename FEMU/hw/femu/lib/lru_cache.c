#include "../inc/lru_cache.h"

void lru_init(LruCache *c, uint32_t pages, uint32_t capacity)
{
    g_assert(capacity && capacity <= pages);
    c->index = g_new0(uint32_t, pages);
    c->capacity = capacity;
    c->nodes = g_new(LruNode, capacity);
}

uint64_t lru_touch(LruCache *c, uint32_t lpn, uint64_t now)
{
    uint32_t slot = c->index[lpn];
    LruNode *n = slot ? &c->nodes[slot - 1] : NULL;
    uint64_t previous = UINT64_MAX;
    if (n) {
        previous = n->timestamp;
    } else {
        if (c->size == c->capacity) {
            n = c->tail;
            c->index[n->lpn] = 0;
        } else {
            n = &c->nodes[c->size++];
            *n = (LruNode){0};
        }
        n->lpn = lpn;
        c->index[lpn] = (uint32_t)(n - c->nodes) + 1;
    }
    if (n != c->head) {
        if (n->prev) n->prev->next = n->next;
        if (n->next) n->next->prev = n->prev;
        if (n == c->tail) c->tail = n->prev;
        n->prev = NULL;
        n->next = c->head;
        if (c->head) c->head->prev = n;
        c->head = n;
        if (!c->tail) c->tail = n;
    }
    n->timestamp = now;
    return previous;
}

void lru_destroy(LruCache *c)
{
    g_free(c->index);
    g_free(c->nodes);
    *c = (LruCache){0};
}
