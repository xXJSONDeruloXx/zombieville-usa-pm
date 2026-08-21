/* Exercise the real ARM SDL-to-Android input bridge with SDL's virtual pad. */
#include "ab_port.h"
#include "zv_input.h"

#include <SDL.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

struct fake_event {
  int kind;
  int action;
  int keycode;
  float values[8];
};

static struct fake_event event;
static int pointer_moved;
static int saw_dpad_key;

void ab_log(const char *format, ...) {
  va_list args;
  va_start(args, format);
  vprintf(format, args);
  putchar('\n');
  va_end(args);
}

int ab_env_int(const char *name, int fallback) {
  const char *value = getenv(name);
  return value && *value ? (int)strtol(value, NULL, 0) : fallback;
}

void ab_jni_set_gamepad_available(int available) {
  printf("gamepad_available=%d\n", available);
}

void *ab_jni_key_event(int action, int keycode, int scancode) {
  (void)scancode;
  event.kind = 1;
  event.action = action;
  event.keycode = keycode;
  return &event;
}

void *ab_jni_touch_event(int action, float x, float y) {
  event.kind = 3;
  event.action = action;
  event.values[0] = x;
  event.values[1] = y;
  return &event;
}

void *ab_jni_motion_event(float lx, float ly, float rx, float ry, float lt,
                          float rt, float hat_x, float hat_y) {
  event.kind = 2;
  event.values[0] = lx;
  event.values[1] = ly;
  event.values[2] = rx;
  event.values[3] = ry;
  event.values[4] = lt;
  event.values[5] = rt;
  event.values[6] = hat_x;
  event.values[7] = hat_y;
  return &event;
}

uint8_t inject(void *env, void *player, void *value) {
  struct fake_event *input = value;
  (void)env;
  (void)player;
  if (input->kind == 1) {
    if (input->keycode >= 19 && input->keycode <= 22)
      saw_dpad_key = 1;
    printf("key action=%d keycode=%d\n", input->action, input->keycode);
  } else if (input->kind == 2) {
    printf("motion lx=%.2f ly=%.2f rx=%.2f ry=%.2f hatx=%.2f haty=%.2f\n",
           input->values[0], input->values[1], input->values[2],
           input->values[3], input->values[6], input->values[7]);
  } else {
    if (input->action == 0 && input->values[1] < 239.0f)
      pointer_moved = 1;
    printf("touch action=%d x=%.2f y=%.2f\n", input->action,
           input->values[0], input->values[1]);
  }
  fflush(stdout);
  return 1;
}

static void pump_once(void) {
  for (int i = 0; i < 4; ++i) {
    (void)zv_input_pump(NULL, NULL, inject);
    SDL_Delay(5);
  }
}

int main(void) {
  int index;
  SDL_JoystickID instance;
  SDL_Joystick *joystick;

  if (SDL_Init(SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER |
               SDL_INIT_JOYSTICK) != 0) {
    fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
    return 2;
  }
  index = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 15,
                                    1);
  if (index < 0) {
    fprintf(stderr, "virtual controller attach failed: %s\n", SDL_GetError());
    return 3;
  }
  instance = SDL_JoystickGetDeviceInstanceID(index);
  printf("virtual index=%d instance=%d is_controller=%d\n", index,
         (int)instance, SDL_IsGameController(index));
  zv_input_init();
  joystick = SDL_JoystickFromInstanceID(instance);
  if (!joystick) {
    fprintf(stderr, "virtual controller open failed: %s\n", SDL_GetError());
    return 4;
  }

  pump_once();
  SDL_JoystickSetVirtualAxis(joystick, 0, -32768);
  SDL_JoystickSetVirtualAxis(joystick, 1, 32767);
  pump_once();
  SDL_JoystickSetVirtualAxis(joystick, 0, 0);
  SDL_JoystickSetVirtualAxis(joystick, 1, 0);

  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_X, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_X, 0);
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_A, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_A, 0);
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_B, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_B, 0);
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_BACK, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_BACK, 0);
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_START, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_START, 0);

  /* Default mode is a touchscreen pointer centered on the display. */
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_A, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_A, 0);

  /* D-pad motion moves the pointer until Y switches to digital movement. */
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_DPAD_UP, 1);
  SDL_Delay(25);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_A, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_A, 0);
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_DPAD_UP, 0);

  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_Y, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_Y, 0);
  pump_once();
  SDL_JoystickSetVirtualAxis(joystick, 0, -32768);
  SDL_JoystickSetVirtualAxis(joystick, 1, 32767);
  pump_once();
  SDL_JoystickSetVirtualAxis(joystick, 0, 0);
  SDL_JoystickSetVirtualAxis(joystick, 1, 0);
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_DPAD_UP, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_DPAD_UP, 0);
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_A, 1);
  pump_once();
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_A, 0);
  SDL_JoystickSetVirtualAxis(joystick, 0, 0);
  SDL_JoystickSetVirtualAxis(joystick, 1, 0);
  pump_once();

  if (!pointer_moved || saw_dpad_key) {
    fprintf(stderr, "pointer test failed moved=%d dpad_keys=%d\n",
            pointer_moved, saw_dpad_key);
    return 5;
  }
  printf("pointer_moved=%d dpad_keys=%d\n", pointer_moved, saw_dpad_key);

  /* Start+Select is the PortMaster exit chord and must reach the native loop. */
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_BACK, 1);
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_START, 1);
  int exit_requested = 0;
  for (int i = 0; i < 70 && !exit_requested; ++i) {
    exit_requested = zv_input_pump(NULL, NULL, inject);
    SDL_Delay(5);
  }
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_START, 0);
  SDL_JoystickSetVirtualButton(joystick, SDL_CONTROLLER_BUTTON_BACK, 0);
  if (!exit_requested) {
    fprintf(stderr, "exit chord test failed\n");
    return 6;
  }
  printf("exit_chord=1\n");

  zv_input_shutdown();
  SDL_JoystickDetachVirtual(index);
  SDL_Quit();
  puts("ARM input bridge probe complete");
  return 0;
}
