/* Zombieville 2 SDL-to-Android input bridge. */
#define _GNU_SOURCE

#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ab_port.h"
#include "zv_input.h"

enum {
  KEY_ACTION_DOWN = 0,
  KEY_ACTION_UP = 1,
  KEYCODE_BUTTON_A = 96,
  KEYCODE_BUTTON_B = 97,
  KEYCODE_BUTTON_13 = 200,
  KEYCODE_BUTTON_14 = 201,
  KEYCODE_BUTTON_15 = 202,
  TOUCH_ACTION_DOWN = 0,
  TOUCH_ACTION_UP = 1,
};

#define POINTER_SPEED_PIXELS_PER_SECOND 360.0f

static SDL_GameController *g_controller;
static uint8_t g_buttons[SDL_CONTROLLER_BUTTON_MAX];
static uint8_t g_previous_buttons[SDL_CONTROLLER_BUTTON_MAX];
static int g_quit_requested;
static int g_pointer_mode;
static int g_display_width = 640;
static int g_display_height = 480;
static float g_pointer_x = 320.0f;
static float g_pointer_y = 240.0f;
static uint32_t g_pointer_last_ticks;
static int g_pointer_tap_release_pending;
static float g_pointer_tap_x;
static float g_pointer_tap_y;

static const int g_button_keycode[SDL_CONTROLLER_BUTTON_MAX] = {
    [SDL_CONTROLLER_BUTTON_A] = KEYCODE_BUTTON_14,
    [SDL_CONTROLLER_BUTTON_B] = KEYCODE_BUTTON_13,
    [SDL_CONTROLLER_BUTTON_X] = KEYCODE_BUTTON_15,
    /* Unity's Cancel axis uses joystick button 1. */
    [SDL_CONTROLLER_BUTTON_BACK] = KEYCODE_BUTTON_B,
    /* The APK's InputManager binds Pause to joystick button 0. */
    [SDL_CONTROLLER_BUTTON_START] = KEYCODE_BUTTON_A,
};

static float stick_value(Sint16 raw) {
  if (raw == -32768)
    return -1.0f;
  return (float)raw / 32767.0f;
}

static float trigger_value(Sint16 raw) {
  float value = (float)raw / 32767.0f;
  if (value < 0.05f)
    return 0.0f;
  return value > 1.0f ? 1.0f : value;
}

static void inject_key(void *env, void *player, zv_input_inject_fn inject,
                       int action, int keycode) {
  if (inject)
    (void)inject(env, player, ab_jni_key_event(action, keycode, 0));
}

static void inject_pointer_tap_down(void *env, void *player,
                                    zv_input_inject_fn inject) {
  if (!inject)
    return;
  g_pointer_tap_x = g_pointer_x;
  g_pointer_tap_y = g_pointer_y;
  (void)inject(env, player, ab_jni_touch_event(TOUCH_ACTION_DOWN,
                                               g_pointer_tap_x,
                                               g_pointer_tap_y));
  g_pointer_tap_release_pending = 1;
}

static void inject_pointer_tap_up(void *env, void *player,
                                  zv_input_inject_fn inject) {
  if (inject)
    (void)inject(env, player,
                 ab_jni_touch_event(TOUCH_ACTION_UP, g_pointer_tap_x,
                                    g_pointer_tap_y));
  g_pointer_tap_release_pending = 0;
}

static float clamp_axis(float value) {
  if (value < -1.0f)
    return -1.0f;
  if (value > 1.0f)
    return 1.0f;
  return value;
}

static void move_pointer(float dpad_x, float dpad_y) {
  uint32_t now = SDL_GetTicks();
  uint32_t elapsed = now - g_pointer_last_ticks;
  if (elapsed > 100)
    elapsed = 100;
  g_pointer_last_ticks = now;
  g_pointer_x += dpad_x * POINTER_SPEED_PIXELS_PER_SECOND *
                 ((float)elapsed / 1000.0f);
  g_pointer_y += dpad_y * POINTER_SPEED_PIXELS_PER_SECOND *
                 ((float)elapsed / 1000.0f);
  if (g_pointer_x < 0.0f)
    g_pointer_x = 0.0f;
  if (g_pointer_y < 0.0f)
    g_pointer_y = 0.0f;
  if (g_pointer_x > (float)(g_display_width - 1))
    g_pointer_x = (float)(g_display_width - 1);
  if (g_pointer_y > (float)(g_display_height - 1))
    g_pointer_y = (float)(g_display_height - 1);
}

static void read_controller(void) {
  memset(g_buttons, 0, sizeof(g_buttons));
  if (!g_controller)
    return;
  for (int button = 0; button < SDL_CONTROLLER_BUTTON_MAX; button++)
    g_buttons[button] = SDL_GameControllerGetButton(
        g_controller, (SDL_GameControllerButton)button) != 0;
}

static void handle_keyboard(const SDL_Event *event) {
  int down;
  int button = -1;
  if (event->type != SDL_KEYDOWN && event->type != SDL_KEYUP)
    return;
  if (event->key.repeat)
    return;
  down = event->type == SDL_KEYDOWN;
  switch (event->key.keysym.scancode) {
  case SDL_SCANCODE_UP:
  case SDL_SCANCODE_W:
    button = SDL_CONTROLLER_BUTTON_DPAD_UP;
    break;
  case SDL_SCANCODE_DOWN:
  case SDL_SCANCODE_S:
    button = SDL_CONTROLLER_BUTTON_DPAD_DOWN;
    break;
  case SDL_SCANCODE_LEFT:
  case SDL_SCANCODE_A:
    button = SDL_CONTROLLER_BUTTON_DPAD_LEFT;
    break;
  case SDL_SCANCODE_RIGHT:
  case SDL_SCANCODE_D:
    button = SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
    break;
  case SDL_SCANCODE_X:
    button = SDL_CONTROLLER_BUTTON_X;
    break;
  case SDL_SCANCODE_Z:
    button = SDL_CONTROLLER_BUTTON_A;
    break;
  case SDL_SCANCODE_C:
    button = SDL_CONTROLLER_BUTTON_B;
    break;
  case SDL_SCANCODE_Y:
    button = SDL_CONTROLLER_BUTTON_Y;
    break;
  case SDL_SCANCODE_RETURN:
    button = SDL_CONTROLLER_BUTTON_START;
    break;
  case SDL_SCANCODE_ESCAPE:
    g_quit_requested = down;
    break;
  default:
    break;
  }
  if (button >= 0)
    g_buttons[button] = (uint8_t)down;
}

void zv_input_set_display_size(int width, int height) {
  g_display_width = width > 0 ? width : 640;
  g_display_height = height > 0 ? height : 480;
}

void zv_input_init(void) {
  memset(g_buttons, 0, sizeof(g_buttons));
  memset(g_previous_buttons, 0, sizeof(g_previous_buttons));
  g_controller = NULL;
  g_quit_requested = 0;
  g_pointer_mode = 1;
  g_pointer_x = (float)g_display_width * 0.5f;
  g_pointer_y = (float)g_display_height * 0.5f;
  g_pointer_last_ticks = SDL_GetTicks();
  g_pointer_tap_release_pending = 0;
  g_pointer_tap_x = g_pointer_x;
  g_pointer_tap_y = g_pointer_y;
  if (SDL_WasInit(SDL_INIT_GAMECONTROLLER) == 0 &&
      SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) {
    ab_log("[input] SDL gamecontroller init failed: %s", SDL_GetError());
    return;
  }
  SDL_GameControllerEventState(SDL_ENABLE);
  for (int index = 0; index < SDL_NumJoysticks(); index++) {
    if (!SDL_IsGameController(index))
      continue;
    g_controller = SDL_GameControllerOpen(index);
    if (g_controller)
      break;
  }
  if (g_controller)
    ab_log("[input] controller: %s", SDL_GameControllerName(g_controller));
  else
    ab_log("[input] no SDL game controller; keyboard fallback remains active");
  ab_jni_set_gamepad_available(g_controller != NULL);
}

int zv_input_pump(void *env, void *player, zv_input_inject_fn inject) {
  SDL_Event event;
  if (g_pointer_tap_release_pending)
    inject_pointer_tap_up(env, player, inject);
  while (SDL_PollEvent(&event)) {
    switch (event.type) {
    case SDL_QUIT:
      g_quit_requested = 1;
      break;
    case SDL_CONTROLLERDEVICEADDED:
      if (!g_controller && SDL_IsGameController(event.cdevice.which))
        g_controller = SDL_GameControllerOpen(event.cdevice.which);
      ab_jni_set_gamepad_available(g_controller != NULL);
      break;
    case SDL_CONTROLLERDEVICEREMOVED:
      if (g_controller &&
          event.cdevice.which ==
              SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(
                  g_controller))) {
        SDL_GameControllerClose(g_controller);
        g_controller = NULL;
        memset(g_buttons, 0, sizeof(g_buttons));
      }
      ab_jni_set_gamepad_available(g_controller != NULL);
      break;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
      handle_keyboard(&event);
      break;
    default:
      break;
    }
  }
  if (g_controller) {
    SDL_GameControllerUpdate();
    read_controller();
  }

  const float dpad_x =
      (g_buttons[SDL_CONTROLLER_BUTTON_DPAD_RIGHT] ? 1.0f : 0.0f) -
      (g_buttons[SDL_CONTROLLER_BUTTON_DPAD_LEFT] ? 1.0f : 0.0f);
  const float dpad_y =
      (g_buttons[SDL_CONTROLLER_BUTTON_DPAD_DOWN] ? 1.0f : 0.0f) -
      (g_buttons[SDL_CONTROLLER_BUTTON_DPAD_UP] ? 1.0f : 0.0f);

  if (g_buttons[SDL_CONTROLLER_BUTTON_Y] &&
      !g_previous_buttons[SDL_CONTROLLER_BUTTON_Y]) {
    g_pointer_mode = !g_pointer_mode;
    ab_log("[input] D-pad mode: %s",
           g_pointer_mode ? "touch pointer" : "digital movement");
  }
  if (g_pointer_mode)
    move_pointer(dpad_x, dpad_y);

  for (int button = 0; button < SDL_CONTROLLER_BUTTON_MAX; button++) {
    int keycode = g_button_keycode[button];
    if (!keycode || g_buttons[button] == g_previous_buttons[button] ||
        button == SDL_CONTROLLER_BUTTON_Y ||
        button == SDL_CONTROLLER_BUTTON_DPAD_UP ||
        button == SDL_CONTROLLER_BUTTON_DPAD_DOWN ||
        button == SDL_CONTROLLER_BUTTON_DPAD_LEFT ||
        button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
      continue;
    if (button == SDL_CONTROLLER_BUTTON_A && g_pointer_mode) {
      if (g_buttons[button])
        inject_pointer_tap_down(env, player, inject);
      continue;
    }
    inject_key(env, player, inject,
               g_buttons[button] ? KEY_ACTION_DOWN : KEY_ACTION_UP, keycode);
  }
  memcpy(g_previous_buttons, g_buttons, sizeof(g_previous_buttons));

  {
    const float hat_x = g_pointer_mode ? 0.0f : dpad_x;
    const float hat_y = g_pointer_mode ? 0.0f : dpad_y;
    float lx = 0.0f;
    float ly = 0.0f;
    float rx = 0.0f;
    float ry = 0.0f;
    float lt = 0.0f;
    float rt = 0.0f;
    if (g_controller) {
      lx = stick_value(SDL_GameControllerGetAxis(
          g_controller, SDL_CONTROLLER_AXIS_LEFTX));
      ly = stick_value(SDL_GameControllerGetAxis(
          g_controller, SDL_CONTROLLER_AXIS_LEFTY));
      rx = stick_value(SDL_GameControllerGetAxis(
          g_controller, SDL_CONTROLLER_AXIS_RIGHTX));
      ry = stick_value(SDL_GameControllerGetAxis(
          g_controller, SDL_CONTROLLER_AXIS_RIGHTY));
      lt = trigger_value(SDL_GameControllerGetAxis(
          g_controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT));
      rt = trigger_value(SDL_GameControllerGetAxis(
          g_controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT));
      if (!g_pointer_mode) {
        lx = clamp_axis(lx + dpad_x);
        ly = clamp_axis(ly + dpad_y);
      }
    }
    /* Zombieville's analog Vertical axis has invert=true in the APK. The
     * Android MotionEvent uses positive-down Y, so keep SDL's sign here and
     * let Unity apply the serialized inversion. */
    if (inject && g_controller)
      (void)inject(env, player,
                   ab_jni_motion_event(lx, ly, rx, ry, lt, rt, hat_x, hat_y));
  }
  return g_quit_requested;
}

void zv_input_pointer_position(float *x, float *y, int *visible, int *width,
                               int *height) {
  if (x)
    *x = g_pointer_x;
  if (y)
    *y = g_pointer_y;
  if (visible)
    *visible = g_pointer_mode;
  if (width)
    *width = g_display_width;
  if (height)
    *height = g_display_height;
}

void zv_input_shutdown(void) {
  if (g_controller) {
    SDL_GameControllerClose(g_controller);
    g_controller = NULL;
  }
  ab_jni_set_gamepad_available(0);
}
