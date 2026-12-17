#include "../bbssd/ftl.h"
#include <math.h>

int classify_user(const Classifier *c, uint64_t ui)
{
    if (c->strategy == NO_SEPARATION) return USER_WRITE_SBLK_G1;
    return ui != UINT64_MAX && ui <= c->threshold ?
           USER_WRITE_SBLK_G1 : USER_WRITE_SBLK_G2;
}

int classify_gc(const Classifier *c, int source)
{
    switch (source) {
    case USER_WRITE_SBLK_G1: return GC_WRITE_SBLK_G3;
    case USER_WRITE_SBLK_G2: return GC_WRITE_SBLK_G4;
    case GC_WRITE_SBLK_G3:
        return c->strategy == NO_SEPARATION ? GC_WRITE_SBLK_G4 : GC_WRITE_SBLK_G5;
    case GC_WRITE_SBLK_G4: return GC_WRITE_SBLK_G5;
    case GC_WRITE_SBLK_G5:
    case GC_WRITE_SBLK_G6: return GC_WRITE_SBLK_G6;
    default: abort();
    }
}

static uint64_t center(uint32_t bin)
{
    return bin * BUCKET_WIDTH + BUCKET_WIDTH / 2;
}

void update_threshold(Classifier *c, const UID *uid)
{
    if (!uid->samples) return;
    c->updates++;
    uint64_t sum = 0, first = 0, last = 0, median = 0;
    double hot = 0, cold = 0;
    for (uint32_t i = 0; i < uid->bins; i++) {
        if (!uid->counts[i]) continue;
        sum += uid->counts[i];
        last = center(i);
        if (!first) first = last;
        if (!median && sum >= uid->samples / 2) median = last;
        double q = (double)sum / uid->samples;
        if (!hot && q >= 0.35) hot = last;
        if (!cold && q >= 0.85) cold = last;
    }
    if (hot == cold) {
        hot = first;
        cold = last;
    }
    for (int iter = 0; iter < 100; iter++) {
        double hsum = 0, csum = 0;
        uint64_t hcount = 0, ccount = 0, max_hot = 0;
        for (uint32_t i = 0; i < uid->bins; i++) {
            uint64_t n = uid->counts[i];
            if (!n) continue;
            double x = center(i), dh = x - hot, dc = x - cold;
            if (dh * dh < dc * dc) {
                hsum += x * n;
                hcount += n;
                max_hot = center(i);
            } else {
                csum += x * n;
                ccount += n;
            }
        }
        if (!hcount || !ccount) {
            c->threshold = median;
            return;
        }
        c->threshold = max_hot;
        double h = hsum / hcount, l = csum / ccount;
        if (fabs(h - hot) / (fabs(hot) + 1e-9) < 0.001 &&
            fabs(l - cold) / (fabs(cold) + 1e-9) < 0.001) break;
        hot = h;
        cold = l;
    }
}
