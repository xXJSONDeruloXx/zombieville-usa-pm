#ifndef ZV_TIME_H
#define ZV_TIME_H

#include <time.h>
#include <unistd.h>

int zv_nanosleep(const struct timespec *request, struct timespec *remaining);
int zv_usleep(useconds_t microseconds);

#endif
