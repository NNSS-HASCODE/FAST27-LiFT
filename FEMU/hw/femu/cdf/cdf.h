#ifndef FEMU_CDF_H
#define FEMU_CDF_H
#include <stdint.h>

#define BUCKET_WIDTH 2560ULL
typedef struct {
    uint64_t *counts;
    uint64_t samples, window;
    uint32_t bins;
} UID;

void uid_init(UID *uid, uint64_t pages);
void uid_add(UID *uid, uint64_t interval);
void uid_reset(UID *uid);
#endif
