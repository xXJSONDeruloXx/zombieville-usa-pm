#ifndef ZV_SHA1_H
#define ZV_SHA1_H

#include <stddef.h>

int zv_sha1_init(void *context);
int zv_sha1_update(void *context, const void *data, size_t length);
int zv_sha1_final(unsigned char *digest, void *context);

#endif
