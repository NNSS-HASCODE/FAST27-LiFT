#ifndef FEMU_LIFT_TIME_H
#define FEMU_LIFT_TIME_H
#include <stdint.h>
#include <math.h>

static inline long double lift_alpha_decode(uint8_t q)
{
    static const long double m[8] = {
        1.0L, 1.0905077326652576592L, 1.1892071150027210667L,
        1.2968395546510096660L, 1.4142135623730950488L,
        1.5422108254079408236L, 1.6817928305074290861L,
        1.8340080864093424635L
    };
    return q ? ldexpl(m[(q - 1) % 8], (q - 1) / 8) : 0.0L;
}

static inline uint8_t lift_alpha_encode(long double r, int *saturated)
{
    *saturated = 0;
    if (r == 0) return 0;
    if (!(r >= 1)) { *saturated = 1; return 1; }
    if (r > lift_alpha_decode(255)) { *saturated = 1; return 255; }
    int i = (int)ceill(8.0L * log2l(r) - 0.5L);
    return (uint8_t)(1 + (i < 0 ? 0 : i > 254 ? 254 : i));
}

static inline uint64_t lift_user_time(uint64_t l, uint64_t end,
                                      uint64_t count, uint64_t offset)
{
    if (!count || end <= l) return l;
    return l + (uint64_t)(((__uint128_t)(end - l) * offset) / count);
}

static inline uint64_t lift_affine_time(uint64_t l, uint64_t offset,
                                        long double r, uint64_t now)
{
    if (l >= now) return now;
    long double delta = floorl((long double)offset * r);
    if (delta >= (long double)(now - l)) return now;
    return l + (uint64_t)delta;
}

static inline long double lift_first_gc_slope(uint64_t first, uint64_t last,
                                              uint64_t n)
{
    return n <= 1 || last <= first ? 0 :
        (long double)(last - first) / (n - 1);
}

static inline long double lift_reinherit_slope(long double old,
    uint64_t first, uint64_t last, uint64_t n)
{
    return n <= 1 || last < first ? 0 :
        old * ((long double)(last - first) / (n - 1));
}
#endif
