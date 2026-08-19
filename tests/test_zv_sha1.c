#include "zv_sha1.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

static void check_digest(const char *input, const char *expected) {
  uint32_t context[24];
  unsigned char digest[20];
  size_t length = strlen(input);

  assert(zv_sha1_init(context) == 1);
  assert(zv_sha1_update(context, input, length / 2) == 1);
  assert(zv_sha1_update(context, input + length / 2,
                       length - length / 2) == 1);
  assert(zv_sha1_final(digest, context) == 1);
  assert(memcmp(digest, expected, sizeof(digest)) == 0);
}

int main(void) {
  static const unsigned char abc_digest[] = {
      0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e,
      0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d};
  static const unsigned char quick_digest[] = {
      0x2f, 0xd4, 0xe1, 0xc6, 0x7a, 0x2d, 0x28, 0xfc, 0xed, 0x84,
      0x9e, 0xe1, 0xbb, 0x76, 0xe7, 0x39, 0x1b, 0x93, 0xeb, 0x12};

  check_digest("abc", (const char *)abc_digest);
  check_digest("The quick brown fox jumps over the lazy dog",
               (const char *)quick_digest);
  return 0;
}
