/* Zombieville USA controller bridge. */
#ifndef ZV_INPUT_H
#define ZV_INPUT_H

#include <stdint.h>

typedef uint8_t (*zv_input_inject_fn)(void *env, void *player, void *event)
    __attribute__((pcs("aapcs")));

void zv_input_set_display_size(int width, int height);
void zv_input_set_touch_rotation(int rotation);
void zv_input_init(void);
int zv_input_pump(void *env, void *player, zv_input_inject_fn inject);
void zv_input_pointer_position(float *x, float *y, int *visible, int *width,
                              int *height);
void zv_input_shutdown(void);

#endif
