#ifndef FEMU_PLACEMENT_CONFIG_H
#define FEMU_PLACEMENT_CONFIG_H

#include <stdint.h>

#define PLACEMENT_PAGE_BYTES 4096
#define PLACEMENT_SEGMENT_MIB 1024
#define PLACEMENT_SUBSEGMENT_MIB 32
#define PLACEMENT_OP_PERCENT 15
#define PLACEMENT_CHANNELS 16
#define PLACEMENT_LUNS 8
#define OPEN_SBLK_NUM 6
#define GC_RESERVE_LINES 1
#define LIFT_GC_GENERATIONS 3
#define LIFT_GC_WATERMARK_PERCENT 95U
#define TIMESTAMP_BYTES 6
#define INDEX_BYTES 2
#define GENERATION_BITS 2
#define COUNTER_BYTES 4
#define LRU_NODE_BYTES 21U

#define UID_WINDOWS_PER_SPACE 20
_Static_assert(LIFT_GC_GENERATIONS == 3 && GENERATION_BITS == 2, "GC encoding");

enum { GC_COST_BENEFIT = 0, GC_GREEDY = 1 };

typedef struct SentientSSDCtrlParams {
    int tracker_strategy, classifier_strategy;
    char *match_file;
    uint32_t tier;
    uint32_t segment_mib, subsegment_mib, op_percent, gc_policy;

    uint32_t timestamp_bytes;
    uint32_t index_bytes, generation_bits, counter_bytes;
    int memory_scaling_factor, sub_sblk_num;
    uint64_t budget_bytes;
} SentientSSDCtrlParams;
#endif
