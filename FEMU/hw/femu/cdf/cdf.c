#include "cdf.h"
#include <glib.h>

void uid_init(UID *uid, uint64_t pages)
{
    uid->window = MAX(1, pages / 20);
    uid->bins = MAX(1, 3 * pages / BUCKET_WIDTH);
    uid->counts = g_new0(uint64_t, uid->bins);
}

void uid_add(UID *uid, uint64_t interval)
{
    uint64_t bin = MIN(interval / BUCKET_WIDTH, uid->bins - 1);
    uid->counts[bin]++;
    uid->samples++;
}

void uid_reset(UID *uid)
{
    memset(uid->counts, 0, sizeof(*uid->counts) * uid->bins);
    uid->samples = 0;
}
