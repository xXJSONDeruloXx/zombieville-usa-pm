#include "zv_sha1.h"

#include <stdint.h>
#include <string.h>

typedef struct {
  uint32_t h[5];
  uint32_t nl;
  uint32_t nh;
  uint32_t data[16];
  uint32_t num;
} ZvSha1Context;

_Static_assert(sizeof(ZvSha1Context) == 96,
               "SHA_CTX layout must match the Android ARM32 ABI");

static uint32_t zv_sha1_rotate(uint32_t value, unsigned int count) {
  return (value << count) | (value >> (32 - count));
}

static uint32_t zv_sha1_load(const unsigned char *data) {
  return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
         ((uint32_t)data[2] << 8) | data[3];
}

static void zv_sha1_store(unsigned char *data, uint32_t value) {
  data[0] = (unsigned char)(value >> 24);
  data[1] = (unsigned char)(value >> 16);
  data[2] = (unsigned char)(value >> 8);
  data[3] = (unsigned char)value;
}

static void zv_sha1_transform(ZvSha1Context *context,
                              const unsigned char *data) {
  uint32_t words[80];
  uint32_t a = context->h[0];
  uint32_t b = context->h[1];
  uint32_t c = context->h[2];
  uint32_t d = context->h[3];
  uint32_t e = context->h[4];

  for (unsigned int i = 0; i < 16; i++)
    words[i] = zv_sha1_load(data + i * 4);
  for (unsigned int i = 16; i < 80; i++)
    words[i] = zv_sha1_rotate(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^
                                  words[i - 16],
                              1);

  for (unsigned int i = 0; i < 80; i++) {
    uint32_t function;
    uint32_t constant;
    uint32_t next;

    if (i < 20) {
      function = (b & c) | ((~b) & d);
      constant = UINT32_C(0x5a827999);
    } else if (i < 40) {
      function = b ^ c ^ d;
      constant = UINT32_C(0x6ed9eba1);
    } else if (i < 60) {
      function = (b & c) | (b & d) | (c & d);
      constant = UINT32_C(0x8f1bbcdc);
    } else {
      function = b ^ c ^ d;
      constant = UINT32_C(0xca62c1d6);
    }

    next = zv_sha1_rotate(a, 5) + function + e + constant + words[i];
    e = d;
    d = c;
    c = zv_sha1_rotate(b, 30);
    b = a;
    a = next;
  }

  context->h[0] += a;
  context->h[1] += b;
  context->h[2] += c;
  context->h[3] += d;
  context->h[4] += e;
}

int zv_sha1_init(void *opaque_context) {
  ZvSha1Context *context = opaque_context;

  if (!context)
    return 0;
  context->h[0] = UINT32_C(0x67452301);
  context->h[1] = UINT32_C(0xefcdab89);
  context->h[2] = UINT32_C(0x98badcfe);
  context->h[3] = UINT32_C(0x10325476);
  context->h[4] = UINT32_C(0xc3d2e1f0);
  context->nl = 0;
  context->nh = 0;
  context->num = 0;
  memset(context->data, 0, sizeof(context->data));
  return 1;
}

int zv_sha1_update(void *opaque_context, const void *data, size_t length) {
  ZvSha1Context *context = opaque_context;
  const unsigned char *input = data;
  unsigned char *buffer;
  size_t used;

  if (!context || (!data && length))
    return 0;

  {
    uint32_t old_nl = context->nl;
    context->nl += (uint32_t)(length << 3);
    if (context->nl < old_nl)
      context->nh++;
    context->nh += (uint32_t)(length >> 29);
  }

  buffer = (unsigned char *)context->data;
  used = context->num;
  if (used) {
    size_t fill = 64 - used;
    if (length < fill) {
      memcpy(buffer + used, input, length);
      context->num = (uint32_t)(used + length);
      return 1;
    }
    memcpy(buffer + used, input, fill);
    zv_sha1_transform(context, buffer);
    input += fill;
    length -= fill;
    used = 0;
  }

  while (length >= 64) {
    zv_sha1_transform(context, input);
    input += 64;
    length -= 64;
  }
  if (length)
    memcpy(buffer, input, length);
  context->num = (uint32_t)length;
  return 1;
}

int zv_sha1_final(unsigned char *digest, void *opaque_context) {
  ZvSha1Context *context = opaque_context;
  unsigned char *buffer;
  size_t used;

  if (!digest || !context)
    return 0;

  buffer = (unsigned char *)context->data;
  used = context->num;
  buffer[used++] = 0x80;
  if (used > 56) {
    memset(buffer + used, 0, 64 - used);
    zv_sha1_transform(context, buffer);
    used = 0;
  }
  memset(buffer + used, 0, 56 - used);
  zv_sha1_store(buffer + 56, context->nh);
  zv_sha1_store(buffer + 60, context->nl);
  zv_sha1_transform(context, buffer);

  for (unsigned int i = 0; i < 5; i++)
    zv_sha1_store(digest + i * 4, context->h[i]);
  memset(context, 0, sizeof(*context));
  return 1;
}
