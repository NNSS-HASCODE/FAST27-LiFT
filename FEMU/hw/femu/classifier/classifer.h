#ifndef FEMU_CLASSIFER_H
#define FEMU_CLASSIFER_H
#include "../cdf/cdf.h"

enum { NO_SEPARATION = 0, KMEANS = 1 };

typedef struct {
    int strategy;
    uint64_t threshold;
    uint64_t updates;
} Classifier;

int classify_user(const Classifier *c, uint64_t ui);
int classify_gc(const Classifier *c, int source);
void update_threshold(Classifier *c, const UID *uid);
#endif
