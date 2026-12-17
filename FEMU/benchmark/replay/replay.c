#include "hw/femu/bbssd/ftl.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>

static uint64_t number(const char *value, uint64_t limit)
{
    char *end = NULL;
    errno = 0;
    unsigned long long n = strtoull(value, &end, 10);
    if (errno || !g_ascii_isdigit(*value) || *end || n > limit)
        g_error("Invalid unsigned integer: %s", value);
    return n;
}

static void window(FILE *input, struct ssd *ssd, bool ali, uint64_t count, bool measured)
{
    char *line = NULL;
    size_t capacity = 0;
    uint64_t reads = 0, writes = 0, skipped = 0, clipped = 0, pages = 0;
    uint64_t size = (uint64_t)ssd->sp.logical_space_size * 4096;
    for (uint64_t i = 0; i < count; i++) {
        if (getline(&line, &capacity, input) < 0)
            g_error("Incomplete %s window at row %"PRIu64, measured ? "measurement" : "warm", i);
        char *cursor = line;
        char *op = strsep(&cursor, ",");
        char *address = strsep(&cursor, ",");
        char *length = strsep(&cursor, ",\r\n");
        if (!address || !length || strlen(op) != 1 || !strchr(ali ? "RW" : "01", *op))
            g_error("Invalid request at row %"PRIu64, i);
        bool write = *op == (ali ? 'W' : '1');
        uint64_t unit = ali ? 1 : 512;
        uint64_t pos = number(address, UINT64_MAX / unit) * unit;
        uint64_t len = number(length, UINT32_MAX / unit) * unit;
        if (!len || pos % 512 || len % 512) g_error("Invalid sector range");
        pos -= pos % 4096;
        if (pos >= size) {
            skipped++;
            continue;
        }
        if (len > size - pos) {
            clipped++;
            len = size - pos;
        }
        if (write) {
            ssd_write(ssd, pos / 512, len / 512, 0);
            pages += (len + 4095) / 4096;
            writes++;
        } else {
            ssd_read(ssd, pos / 512, len / 512, 0);
            reads++;
        }
    }
    free(line);
    if (measured && (!pages || pages != ssd->state.user_write_count))
        g_error("Replay and FTL write totals disagree");
    printf("WINDOW phase=%s reads=%"PRIu64" writes=%"PRIu64" skipped=%"PRIu64
           " clipped=%"PRIu64" pages=%"PRIu64"\n",
           measured ? "measure" : "warm", reads, writes, skipped, clipped, pages);
}

int main(int argc, char **argv)
{
    struct ssd device = {.ssdname = "userspace"};
    FemuCtrl n = {.ssd = &device};
    int size = 0;
    uint64_t skip = 0, limit = 0;
    const char *path = NULL, *format = "alibaba";
    SentientSSDCtrlParams *c = &n.sentient_params;
    *c = (SentientSSDCtrlParams){
        .tracker_strategy = LIFT, .classifier_strategy = KMEANS,
        .segment_mib = PLACEMENT_SEGMENT_MIB, .subsegment_mib = PLACEMENT_SUBSEGMENT_MIB,
        .op_percent = PLACEMENT_OP_PERCENT, .gc_policy = GC_COST_BENEFIT
    };
    for (int i = 1; i < argc; i++) {
        char *key = argv[i], *v = strchr(key, '=');
        if (!v || !v[1]) g_error("Expected key=value: %s", key);
        *v++ = 0;
        if (!strcmp(key, "trace")) path = v;
        else if (!strcmp(key, "format")) format = v;
        else if (!strcmp(key, "size")) size = number(v, 8191);
        else if (!strcmp(key, "warm")) skip = number(v, UINT64_MAX);
        else if (!strcmp(key, "measure")) limit = number(v, UINT64_MAX);
        else if (!strcmp(key, "tracker")) c->tracker_strategy = number(v, 3);
        else if (!strcmp(key, "classifier")) c->classifier_strategy = number(v, 1);
        else if (!strcmp(key, "segment_mib")) c->segment_mib = number(v, UINT32_MAX);
        else if (!strcmp(key, "subsegment_mib")) c->subsegment_mib = number(v, UINT32_MAX);
        else if (!strcmp(key, "op_percent")) c->op_percent = number(v, UINT32_MAX);
        else if (!strcmp(key, "gc_policy")) {
            if (!strcmp(v, "cost-benefit")) c->gc_policy = GC_COST_BENEFIT;
            else if (!strcmp(v, "greedy")) c->gc_policy = GC_GREEDY;
            else g_error("Unknown GC policy: %s", v);
        }
        else if (!strcmp(key, "tier")) c->tier = number(v, 64);
        else if (!strcmp(key, "matchfile")) c->match_file = v;
        else g_error("Unknown option %s", key);
    }
    struct stat st;
    if (!size || !limit || !path ||
        (strcmp(format, "alibaba") && strcmp(format, "tencent")) ||
        stat(path, &st) || !S_ISREG(st.st_mode))
        g_error("Use a regular trace file, explicit capacity and nonempty measurement window");
    FILE *input = fopen(path, "r");
    if (!input) g_error("Could not open trace: %s", g_strerror(errno));
    n.memsz = size * 1024;
    n.bb_params = (BbCtrlParams){
        .secsz = 512, .secs_per_pg = 8,
        .nchs = PLACEMENT_CHANNELS, .luns_per_ch = PLACEMENT_LUNS,
        .pls_per_lun = 1
    };
    if (!ssd_prepare_config(&n) || !ssd_init(&n)) {
        fprintf(stderr, "Invalid configuration or LiFT report\n");
        fclose(input);
        ssd_destroy(&device);
        return 2;
    }
    ssd_core_disable_delay(&device);
    for (uint64_t sec = 0; sec < (uint64_t)n.memsz * 2048; sec += 512)
        ssd_write(&device, sec, 512, 0);
    window(input, &device, !strcmp(format, "alibaba"), skip, false);
    ssd_core_reset_state(&device);
    ssd_core_reset_accumulated_state(&device);
    window(input, &device, !strcmp(format, "alibaba"), limit, true);
    fclose(input);
    ssd_core_report_state(&n);
    ssd_destroy(&device);
    return 0;
}
