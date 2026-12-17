#ifndef __FEMU_FTL_H
#define __FEMU_FTL_H

#ifdef FEMU_FTL_USERSPACE
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <glib.h>
#include "qemu/queue.h"
#include "../inc/pqueue.h"
typedef struct BbCtrlParams {
    int secsz;
    int secs_per_pg;
    int pgs_per_blk;
    int blks_per_pl;
    int pls_per_lun;
    int luns_per_ch;
    int nchs;

    int pg_rd_lat;
    int pg_wr_lat;
    int blk_er_lat;
    int ch_xfer_lat;

} BbCtrlParams;

#include "../inc/placement_config.h"

typedef struct FemuCtrl {
    uint32_t memsz;
    BbCtrlParams bb_params;
    SentientSSDCtrlParams sentient_params;
    struct ssd *ssd;
    char devname[64];
    bool dataplane_started;
    bool print_log;
    uint8_t headless_mode;
} FemuCtrl;

#define femu_err(fmt, ...) \
    do { fprintf(stderr, "[FEMU] Err: " fmt, ## __VA_ARGS__); } while (0)

#define femu_log(fmt, ...) \
    do { printf("[FEMU] Log: " fmt, ## __VA_ARGS__); } while (0)

#define femu_debug(fmt, ...) \
    do { } while (0)
#else
#include "../nvme.h"
#endif

#include "../tracker/tracker.h"
#include "../classifier/classifer.h"

#define INVALID_PPA     (~(0ULL))
#define INVALID_LPN     (~(0ULL))
#define UNMAPPED_PPA    (~(0ULL))

enum {
    NAND_READ =  0,
    NAND_WRITE = 1,
    NAND_ERASE = 2,
};

enum {
    USER_IO = 0,
    GC_IO = 1,
};

enum {
    SEC_FREE = 0,
    SEC_INVALID = 1,
    SEC_VALID = 2,

    PG_FREE = 0,
    PG_INVALID = 1,
    PG_VALID = 2
};

enum {
    FEMU_ENABLE_GC_DELAY = 1,
    FEMU_DISABLE_GC_DELAY = 2,

    FEMU_ENABLE_DELAY_EMU = 3,
    FEMU_DISABLE_DELAY_EMU = 4,

    FEMU_RESET_ACCT = 5,
    FEMU_ENABLE_LOG = 6,
    FEMU_DISABLE_LOG = 7,
    FEMU_RESET_SSD_STATE = 8,
    FEMU_REPORT_SSD_STATE = 9,
    FEMU_RESET_ACCUMULATED_SSD_STATE = 10,
    FEMU_SSD_RESET = 11,
    FEMU_PREFILL_END = 12,
};

enum {
    USER_WRITE_SBLK_G1 = 0,
    USER_WRITE_SBLK_G2 = 1,
    GC_WRITE_SBLK_G3 = 2,
    GC_WRITE_SBLK_G4 = 3,
    GC_WRITE_SBLK_G5 = 4,
    GC_WRITE_SBLK_G6 = 5,
};

#define BLK_BITS    (16)
#define PG_BITS     (16)
#define SEC_BITS    (8)
#define PL_BITS     (8)
#define LUN_BITS    (8)
#define CH_BITS     (7)

/* describe a physical page addr */
struct ppa {
    union {
        struct {
            uint64_t blk : BLK_BITS;
            uint64_t pg  : PG_BITS;
            uint64_t sec : SEC_BITS;
            uint64_t pl  : PL_BITS;
            uint64_t lun : LUN_BITS;
            uint64_t ch  : CH_BITS;
            uint64_t rsv : 1;
        } g;

        uint64_t ppa;
    };
};

typedef int nand_sec_status_t;

struct nand_page {
#ifndef FEMU_FTL_USERSPACE
    nand_sec_status_t *sec;
#endif
    int nsecs;
    int status;
};

struct nand_block {
    struct nand_page *pg;
    int npgs;
    int ipc; /* invalid page count */
    int vpc; /* valid page count */
    int erase_cnt;
    int wp; /* current write pointer */
};

struct nand_plane {
    struct nand_block *blk;
    int nblks;
};

struct nand_lun {
    struct nand_plane *pl;
    int npls;
    uint64_t next_lun_avail_time;
    bool busy;
    uint64_t gc_endtime;
};

struct ssd_channel {
    struct nand_lun *lun;
    int nluns;
    uint64_t next_ch_avail_time;
    bool busy;
    uint64_t gc_endtime;
};

struct ssdparams {
    int logical_space_size;
    int secsz;        /* sector size in bytes */
    int secs_per_pg;  /* # of sectors per page */
    int pgs_per_blk;  /* # of NAND pages per block */
    int blks_per_pl;  /* # of blocks per plane */
    int pls_per_lun;  /* # of planes per LUN (Die) */
    int luns_per_ch;  /* # of LUNs per channel */
    int nchs;         /* # of channels in the SSD */

    int pg_rd_lat;    /* NAND page read latency in nanoseconds */
    int pg_wr_lat;    /* NAND page program latency in nanoseconds */
    int blk_er_lat;   /* NAND block erase latency in nanoseconds */
    int ch_xfer_lat;  /* channel transfer latency for one page in nanoseconds
                       * this defines the channel bandwith
                       */

    int gc_thres_lines_high;
    bool enable_gc_delay;

    /* below are all calculated values */
    int secs_per_blk; /* # of sectors per block */
    int secs_per_pl;  /* # of sectors per plane */
    int secs_per_lun; /* # of sectors per LUN */
    int secs_per_ch;  /* # of sectors per channel */
    int64_t tt_secs;      /* # of sectors in the SSD */

    int pgs_per_pl;   /* # of pages per plane */
    int pgs_per_lun;  /* # of pages per LUN (Die) */
    int pgs_per_ch;   /* # of pages per channel */
    int tt_pgs;       /* total # of pages in the SSD */

    int blks_per_lun; /* # of blocks per LUN */
    int blks_per_ch;  /* # of blocks per channel */
    int tt_blks;      /* total # of blocks in the SSD */

    int secs_per_line;
    int pgs_per_line;
    int blks_per_line;
    int tt_lines;

    int pls_per_ch;   /* # of planes per channel */
    int tt_pls;       /* total # of planes in the SSD */

    int tt_luns;      /* total # of LUNs in the SSD */
    int pages_per_sub_sblk;
    int sub_sblk_num_per_line;
};

enum {
    SUB_SBLK_REGION_INVALID = 0,
    SUB_SBLK_REGION_USER_LTA = 1,
    SUB_SBLK_REGION_GC_LINEAR = 2,
    SUB_SBLK_REGION_GC_SECOND = 3,
    SUB_SBLK_REGION_GC_THIRD = 4,
    SUB_SBLK_REGION_HOLE = 5,
};

typedef struct sub_sblk_t {
    uint64_t open_ts;
    uint64_t close_ts;
    uint64_t next_open_ts;
    uint8_t slope_q;
    int sub_sblk_size;
    int region_type;
    uint32_t end_offset;
} sub_sblk_t;

static inline int extent_gc_depth(int type)
{
    return type >= SUB_SBLK_REGION_USER_LTA && type <= SUB_SBLK_REGION_GC_THIRD ? type - 1 : -1;
}

typedef struct line {
    int id;  /* line id, the same as corresponding block id */
    int ipc; /* invalid page count in this line */
    int vpc; /* valid page count in this line */
    int type;
    uint64_t open_ts;
    uint64_t sealed_ts;
    uint64_t version;
    int prev_line_id;
    uint64_t prev_line_version;
    QTAILQ_ENTRY(line) entry; /* in either {free,victim,full} list */
    sub_sblk_t *sub_sblk_info;
    int max_sblk_num;
    int sub_sblk_num;
} line;

/* wp: record next write addr */
struct write_pointer {
    struct line *curline;
    int ch;
    int lun;
    int pg;
    int blk;
    int pl;
};

struct line_mgmt {
    struct line *lines;
    /* free line list, we only need to maintain a list of blk numbers */
    QTAILQ_HEAD(free_line_list, line) free_line_list;
    QTAILQ_HEAD(full_line_list, line) full_line_list;
    int tt_lines;
    int free_line_cnt;
    int victim_line_cnt;
    int full_line_cnt;
};

struct nand_cmd {
    int type;
    int cmd;
    int64_t stime; /* Coperd: request arrival time */
};

struct ssd_state {
    int valid_page_count;
    int invalid_page_count;
    int free_page_count;
    uint64_t total_write_count;
    uint64_t total_read_count;
    uint64_t total_erase_count;
    uint64_t gc_trigger_count;
    uint64_t user_write_count;
    uint64_t user_read_count;
    uint64_t gc_read_count;
    uint64_t gc_write_count;
    uint64_t _accumulated_write_count;
    uint64_t _accumulated_read_count;
    uint64_t _accumulated_erase_count;
    uint64_t _accumulated_gc_trigger_count;
    uint64_t _accumulated_user_write_count;
    uint64_t _accumulated_user_read_count;
    uint64_t _accumulated_gc_read_count;
    uint64_t _accumulated_gc_write_count;

    uint64_t live[6], peak[6];
    uint64_t peak_bytes;
    uint64_t writes[OPEN_SBLK_NUM];
    uint64_t cutoff_pages, saturations;
    uint64_t skipped_extents, skipped_pages, fallback_samples, recovered_samples;
};

struct ssd {
    char *ssdname;
    struct ssdparams sp;
    struct ssd_channel *ch;
    struct ppa *maptbl; /* page level mapping table */
    uint64_t *rmap;     /* reverse mapptbl, assume it's stored in OOB */
    struct write_pointer *wp;
    struct line_mgmt lm;
    struct ssd_state state;
    Tracker *tracker;
    Classifier *classifer;
    SentientSSDCtrlParams cfg;
    /* lockless ring for communication with NVMe IO thread */
#ifndef FEMU_FTL_USERSPACE
    struct rte_ring **to_ftl;
    struct rte_ring **to_poller;
    bool *dataplane_started_ptr;
    QemuThread ftl_thread;
    bool ftl_thread_running, stop_ftl;
#endif
};

uint64_t live_tracking_bytes(const struct ssd *ssd);
void sample_metadata(struct ssd *ssd);

void ssd_destroy(struct ssd *s);
bool ssd_valid_config(const FemuCtrl *n);
bool ssd_prepare_config(FemuCtrl *n);
bool ssd_init(FemuCtrl *n);
void ssd_core_disable_delay(struct ssd *ssd);
void ssd_core_reset_state(struct ssd *ssd);
void ssd_core_reset_accumulated_state(struct ssd *ssd);
uint64_t ssd_read(struct ssd *ssd, uint64_t lba, uint32_t nsecs, int64_t stime);
uint64_t ssd_write(struct ssd *ssd, uint64_t lba, uint32_t nsecs, int64_t stime);
void ssd_core_report_state(FemuCtrl *n);
#ifdef FEMU_DEBUG_FTL
#define ftl_debug(fmt, ...) \
    do { printf("[FEMU] FTL-Dbg: " fmt, ## __VA_ARGS__); } while (0)
#else
#define ftl_debug(fmt, ...) \
    do { } while (0)
#endif

#define ftl_err(fmt, ...) \
    do { fprintf(stderr, "[FEMU] FTL-Err: " fmt, ## __VA_ARGS__); } while (0)

#define ftl_log(fmt, ...) \
    do { printf("[FEMU] FTL-Log: " fmt, ## __VA_ARGS__); } while (0)

/* FEMU assert() */
#ifdef FEMU_DEBUG_FTL
#define ftl_assert(expression) assert(expression)
#else
#define ftl_assert(expression)
#endif

#endif
