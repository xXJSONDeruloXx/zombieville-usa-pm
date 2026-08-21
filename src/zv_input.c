/* Zombieville USA SDL-to-Android input bridge. */
#define _GNU_SOURCE

#include <SDL.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "ab_port.h"
#include "zv_input.h"

enum {
  KEY_ACTION_DOWN = 0,
  KEY_ACTION_UP = 1,
  KEYCODE_BUTTON_A = 96,
  KEYCODE_BUTTON_B = 97,
  KEYCODE_BUTTON_C = 98,
  TOUCH_ACTION_DOWN = 0,
  TOUCH_ACTION_UP = 1,
};

enum ZvControlMode {
  ZV_CONTROL_MODE_TOUCH = 0,
  ZV_CONTROL_MODE_GAMEPLAY = 1,
};

#define POINTER_SPEED_PIXELS_PER_SECOND 420.0f
#define POINTER_STICK_DEADZONE 0.18f
#define POINTER_TRACE_INTERVAL_MS 250u
#define MOTION_REFRESH_INTERVAL_MS 100u
#define EXIT_CHORD_HOLD_MS 250u

enum {
  /* SDL's Linux joystick enumeration includes the three non-button key
   * capabilities before the H700's BTN_* slots. These indices correspond to
   * the muOS Deeplay-keys device and are only used for that exact mapping. */
  H700_RAW_A = 4,
  H700_RAW_B = 3,
  H700_RAW_X = 6,
  H700_RAW_Y = 7,
  H700_RAW_SELECT = 12,
  H700_RAW_START = 13,
};

static SDL_GameController *g_controller;
static uint8_t g_buttons[SDL_CONTROLLER_BUTTON_MAX];
static uint8_t g_controller_buttons[SDL_CONTROLLER_BUTTON_MAX];
static uint8_t g_keyboard_buttons[SDL_CONTROLLER_BUTTON_MAX];
static uint8_t g_previous_buttons[SDL_CONTROLLER_BUTTON_MAX];
static int g_quit_requested;
static enum ZvControlMode g_control_mode;
static int g_touch_rotation;
static int g_input_trace;
static int g_display_width = 640;
static int g_display_height = 480;
static float g_pointer_x = 320.0f;
static float g_pointer_y = 240.0f;
static uint32_t g_pointer_last_ticks;
static uint32_t g_pointer_last_trace_ticks;
static int g_pointer_tap_release_pending;
static float g_pointer_tap_x;
static float g_pointer_tap_y;
static int g_nintendo_raw_layout;
static int g_motion_initialized;
static uint32_t g_motion_last_ticks;
static float g_motion_last[8];
static uint32_t g_exit_chord_started;

static const int g_button_keycode[SDL_CONTROLLER_BUTTON_MAX] = {
    /* Zombieville USA's serialized InputManager uses Fire1/2/3 on buttons
     * 0/1/2. SDL's logical names are the authority after the device mapping. */
    [SDL_CONTROLLER_BUTTON_A] = KEYCODE_BUTTON_B,
    [SDL_CONTROLLER_BUTTON_B] = KEYCODE_BUTTON_C,
    [SDL_CONTROLLER_BUTTON_X] = KEYCODE_BUTTON_A,
    /* Unity's Cancel and Fire2 axes both use joystick button 1. */
    [SDL_CONTROLLER_BUTTON_BACK] = KEYCODE_BUTTON_B,
    /* The APK's Submit and in-game pause paths use joystick button 0. */
    [SDL_CONTROLLER_BUTTON_START] = KEYCODE_BUTTON_A,
};

static const char *button_name(int button) {
  switch (button) {
  case SDL_CONTROLLER_BUTTON_A:
    return "A";
  case SDL_CONTROLLER_BUTTON_B:
    return "B";
  case SDL_CONTROLLER_BUTTON_X:
    return "X";
  case SDL_CONTROLLER_BUTTON_Y:
    return "Y";
  case SDL_CONTROLLER_BUTTON_BACK:
    return "SELECT";
  case SDL_CONTROLLER_BUTTON_START:
    return "START";
  case SDL_CONTROLLER_BUTTON_DPAD_UP:
    return "DPAD_UP";
  case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
    return "DPAD_DOWN";
  case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
    return "DPAD_LEFT";
  case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
    return "DPAD_RIGHT";
  default:
    return "OTHER";
  }
}

static const char *mode_name(enum ZvControlMode mode) {
  return mode == ZV_CONTROL_MODE_TOUCH ? "target touch" : "gameplay movement";
}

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

static float apply_deadzone(float value) {
  float magnitude = value < 0.0f ? -value : value;
  if (magnitude <= POINTER_STICK_DEADZONE)
    return 0.0f;
  magnitude = (magnitude - POINTER_STICK_DEADZONE) /
              (1.0f - POINTER_STICK_DEADZONE);
  return value < 0.0f ? -magnitude : magnitude;
}

static float clamp_axis(float value) {
  if (value < -1.0f)
    return -1.0f;
  if (value > 1.0f)
    return 1.0f;
  return value;
}

static int motion_changed(const float *values) {
  for (int index = 0; index < 8; index++)
    if (fabsf(values[index] - g_motion_last[index]) > 0.005f)
      return 1;
  return 0;
}

static void trace_button(int button, int down) {
  if (g_input_trace)
    ab_log("[input] button=%s action=%s mode=%s", button_name(button),
           down ? "down" : "up", mode_name(g_control_mode));
}

static void trace_pointer(int force) {
  uint32_t now;
  if (!g_input_trace)
    return;
  now = SDL_GetTicks();
  if (!force && now - g_pointer_last_trace_ticks < POINTER_TRACE_INTERVAL_MS)
    return;
  g_pointer_last_trace_ticks = now;
  ab_log("[input] pointer x=%.1f y=%.1f rotation=%d", g_pointer_x,
         g_pointer_y, g_touch_rotation);
}

static void transform_touch(float x, float y, float *transformed_x,
                            float *transformed_y) {
  float width = (float)(g_display_width > 1 ? g_display_width - 1 : 1);
  float height = (float)(g_display_height > 1 ? g_display_height - 1 : 1);

  switch (g_touch_rotation) {
  case 90:
    /* The H700 panel is portrait-oriented underneath the landscape renderer.
     * Preserve the physical 480x640 coordinate space while rotating the
     * logical pointer. Unity's touch Y origin is bottom-left, so the rotated
     * pair is (logical Y, logical X). */
    *transformed_x = y;
    *transformed_y = x;
    break;
  case 180:
    *transformed_x = width - x;
    *transformed_y = height - y;
    break;
  case 270:
    *transformed_x = height - y;
    *transformed_y = x;
    break;
  case 0:
  default:
    *transformed_x = x;
    /* Unity screen points use a bottom-left origin, while the logical
     * renderer and the cursor use a top-left origin. */
    *transformed_y = height - y;
    break;
  }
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
  transform_touch(g_pointer_tap_x, g_pointer_tap_y, &g_pointer_tap_x,
                  &g_pointer_tap_y);
  if (g_input_trace)
    ab_log("[input] touch action=down logical=(%.1f,%.1f) injected=(%.1f,%.1f)",
           g_pointer_x, g_pointer_y, g_pointer_tap_x, g_pointer_tap_y);
  (void)inject(env, player, ab_jni_touch_event(TOUCH_ACTION_DOWN,
                                               g_pointer_tap_x,
                                               g_pointer_tap_y));
  g_pointer_tap_release_pending = 1;
}

static void inject_pointer_tap_up(void *env, void *player,
                                  zv_input_inject_fn inject) {
  if (inject) {
    if (g_input_trace)
      ab_log("[input] touch action=up injected=(%.1f,%.1f)",
             g_pointer_tap_x, g_pointer_tap_y);
    (void)inject(env, player,
                 ab_jni_touch_event(TOUCH_ACTION_UP, g_pointer_tap_x,
                                    g_pointer_tap_y));
  }
  g_pointer_tap_release_pending = 0;
}

static void move_pointer(float direction_x, float direction_y) {
  uint32_t now = SDL_GetTicks();
  uint32_t elapsed = now - g_pointer_last_ticks;
  if (elapsed > 100)
    elapsed = 100;
  g_pointer_last_ticks = now;
  g_pointer_x += direction_x * POINTER_SPEED_PIXELS_PER_SECOND *
                 ((float)elapsed / 1000.0f);
  g_pointer_y += direction_y * POINTER_SPEED_PIXELS_PER_SECOND *
                 ((float)elapsed / 1000.0f);
  if (g_pointer_x < 0.0f)
    g_pointer_x = 0.0f;
  if (g_pointer_y < 0.0f)
    g_pointer_y = 0.0f;
  if (g_pointer_x > (float)(g_display_width - 1))
    g_pointer_x = (float)(g_display_width - 1);
  if (g_pointer_y > (float)(g_display_height - 1))
    g_pointer_y = (float)(g_display_height - 1);
  if (direction_x != 0.0f || direction_y != 0.0f)
    trace_pointer(0);
}

static void read_controller(void) {
  memset(g_controller_buttons, 0, sizeof(g_controller_buttons));
  if (g_controller) {
    SDL_Joystick *joystick = SDL_GameControllerGetJoystick(g_controller);
    for (int button = 0; button < SDL_CONTROLLER_BUTTON_MAX; button++)
      g_controller_buttons[button] = SDL_GameControllerGetButton(
          g_controller, (SDL_GameControllerButton)button) != 0;
    if (g_nintendo_raw_layout && joystick) {
      /* The muOS Deeplay mapping exposes the RG28XX-H's Linux face-button
       * positions as SDL A/B/Y/shoulder. Read the stable raw joystick slots so
       * the physical Nintendo layout remains A=east, B=south, X=north, Y=west.
       * Its SELECT/START slots are also outside the SDL controller mapping,
       * so normalize those labels before the generic chord/key handling. */
      g_controller_buttons[SDL_CONTROLLER_BUTTON_A] =
          SDL_JoystickGetButton(joystick, H700_RAW_A) != 0;
      g_controller_buttons[SDL_CONTROLLER_BUTTON_B] =
          SDL_JoystickGetButton(joystick, H700_RAW_B) != 0;
      g_controller_buttons[SDL_CONTROLLER_BUTTON_X] =
          SDL_JoystickGetButton(joystick, H700_RAW_X) != 0;
      g_controller_buttons[SDL_CONTROLLER_BUTTON_Y] =
          SDL_JoystickGetButton(joystick, H700_RAW_Y) != 0;
      g_controller_buttons[SDL_CONTROLLER_BUTTON_BACK] =
          SDL_JoystickGetButton(joystick, H700_RAW_SELECT) != 0;
      g_controller_buttons[SDL_CONTROLLER_BUTTON_START] =
          SDL_JoystickGetButton(joystick, H700_RAW_START) != 0;
    }
  }
  for (int button = 0; button < SDL_CONTROLLER_BUTTON_MAX; button++)
    g_buttons[button] = g_controller_buttons[button] || g_keyboard_buttons[button];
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
    if (down)
      g_quit_requested = 1;
    break;
  default:
    break;
  }
  if (button >= 0)
    g_keyboard_buttons[button] = (uint8_t)down;
}

void zv_input_set_display_size(int width, int height) {
  g_display_width = width > 0 ? width : 640;
  g_display_height = height > 0 ? height : 480;
}

void zv_input_set_touch_rotation(int rotation) {
  switch (rotation) {
  case 90:
  case 180:
  case 270:
    g_touch_rotation = rotation;
    break;
  default:
    g_touch_rotation = 0;
    break;
  }
}

void zv_input_init(void) {
  memset(g_buttons, 0, sizeof(g_buttons));
  memset(g_controller_buttons, 0, sizeof(g_controller_buttons));
  memset(g_keyboard_buttons, 0, sizeof(g_keyboard_buttons));
  memset(g_previous_buttons, 0, sizeof(g_previous_buttons));
  g_nintendo_raw_layout = 0;
  g_motion_initialized = 0;
  g_motion_last_ticks = 0;
  memset(g_motion_last, 0, sizeof(g_motion_last));
  g_exit_chord_started = 0;
  g_controller = NULL;
  g_quit_requested = 0;
  g_control_mode = ZV_CONTROL_MODE_TOUCH;
  g_input_trace = ab_env_int("ZV_INPUT_TRACE", 0) != 0;
  g_pointer_x = (float)g_display_width * 0.5f;
  g_pointer_y = (float)g_display_height * 0.5f;
  if (g_pointer_x > (float)(g_display_width - 1))
    g_pointer_x = (float)(g_display_width - 1);
  if (g_pointer_y > (float)(g_display_height - 1))
    g_pointer_y = (float)(g_display_height - 1);
  g_pointer_last_ticks = SDL_GetTicks();
  g_pointer_last_trace_ticks = g_pointer_last_ticks;
  g_pointer_tap_release_pending = 0;
  g_pointer_tap_x = g_pointer_x;
  g_pointer_tap_y = g_pointer_y;
  if (g_input_trace)
    ab_log("[input] mode=%s touch_rotation=%d display=%dx%d",
           mode_name(g_control_mode), g_touch_rotation, g_display_width,
           g_display_height);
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
    g_nintendo_raw_layout =
        strcmp(SDL_GameControllerName(g_controller), "Deeplay-keys") == 0;
  if (g_controller)
    ab_log("[input] controller: %s", SDL_GameControllerName(g_controller));
  if (g_nintendo_raw_layout)
    ab_log("[input] Nintendo face layout: raw SOUTH/EAST/NORTH/WEST");
  else
    ab_log("[input] no SDL game controller; keyboard fallback remains active");
  ab_jni_set_gamepad_available(g_controller != NULL);
}

int zv_input_pump(void *env, void *player, zv_input_inject_fn inject) {
  SDL_Event event;
  while (SDL_PollEvent(&event)) {
    switch (event.type) {
    case SDL_QUIT:
      g_quit_requested = 1;
      break;
    case SDL_CONTROLLERDEVICEADDED:
      if (!g_controller && SDL_IsGameController(event.cdevice.which))
        g_controller = SDL_GameControllerOpen(event.cdevice.which);
      if (g_controller)
        ab_log("[input] controller connected: %s",
               SDL_GameControllerName(g_controller));
      g_nintendo_raw_layout =
          g_controller &&
          strcmp(SDL_GameControllerName(g_controller), "Deeplay-keys") == 0;
      ab_jni_set_gamepad_available(g_controller != NULL);
      break;
    case SDL_CONTROLLERDEVICEREMOVED:
      if (g_controller &&
          event.cdevice.which ==
              SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(
                  g_controller))) {
        SDL_GameControllerClose(g_controller);
        g_controller = NULL;
        memset(g_controller_buttons, 0, sizeof(g_controller_buttons));
        g_motion_initialized = 0;
        g_nintendo_raw_layout = 0;
        ab_log("[input] controller disconnected");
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
  } else {
    for (int button = 0; button < SDL_CONTROLLER_BUTTON_MAX; button++)
      g_buttons[button] = g_keyboard_buttons[button];
  }

  if (g_buttons[SDL_CONTROLLER_BUTTON_START] &&
      g_buttons[SDL_CONTROLLER_BUTTON_BACK]) {
    uint32_t now = SDL_GetTicks();
    if (g_exit_chord_started == 0)
      g_exit_chord_started = now;
    else if (now - g_exit_chord_started >= EXIT_CHORD_HOLD_MS) {
      g_quit_requested = 1;
      if (g_input_trace)
        ab_log("[input] Start+Select exit chord accepted");
    }
  } else {
    g_exit_chord_started = 0;
  }

  const float dpad_x =
      (g_buttons[SDL_CONTROLLER_BUTTON_DPAD_RIGHT] ? 1.0f : 0.0f) -
      (g_buttons[SDL_CONTROLLER_BUTTON_DPAD_LEFT] ? 1.0f : 0.0f);
  const float dpad_y =
      (g_buttons[SDL_CONTROLLER_BUTTON_DPAD_DOWN] ? 1.0f : 0.0f) -
      (g_buttons[SDL_CONTROLLER_BUTTON_DPAD_UP] ? 1.0f : 0.0f);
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
  }

  if (g_buttons[SDL_CONTROLLER_BUTTON_Y] &&
      !g_previous_buttons[SDL_CONTROLLER_BUTTON_Y]) {
    if (g_control_mode == ZV_CONTROL_MODE_TOUCH &&
        g_pointer_tap_release_pending)
      inject_pointer_tap_up(env, player, inject);
    g_control_mode = g_control_mode == ZV_CONTROL_MODE_TOUCH
                         ? ZV_CONTROL_MODE_GAMEPLAY
                         : ZV_CONTROL_MODE_TOUCH;
    ab_log("[input] D-pad mode: %s", mode_name(g_control_mode));
    trace_pointer(1);
  }

  if (g_control_mode == ZV_CONTROL_MODE_TOUCH) {
    float pointer_x = dpad_x + apply_deadzone(lx);
    float pointer_y = dpad_y + apply_deadzone(ly);
    move_pointer(clamp_axis(pointer_x), clamp_axis(pointer_y));
  }

  for (int button = 0; button < SDL_CONTROLLER_BUTTON_MAX; button++) {
    int keycode = g_button_keycode[button];
    if (g_buttons[button] != g_previous_buttons[button])
      trace_button(button, g_buttons[button] != 0);
    if (!keycode || g_buttons[button] == g_previous_buttons[button] ||
        button == SDL_CONTROLLER_BUTTON_Y ||
        button == SDL_CONTROLLER_BUTTON_DPAD_UP ||
        button == SDL_CONTROLLER_BUTTON_DPAD_DOWN ||
        button == SDL_CONTROLLER_BUTTON_DPAD_LEFT ||
        button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
      continue;
    if (button == SDL_CONTROLLER_BUTTON_A &&
        g_control_mode == ZV_CONTROL_MODE_TOUCH) {
      if (g_buttons[button])
        inject_pointer_tap_down(env, player, inject);
      else if (g_pointer_tap_release_pending)
        inject_pointer_tap_up(env, player, inject);
      continue;
    }
    inject_key(env, player, inject,
               g_buttons[button] ? KEY_ACTION_DOWN : KEY_ACTION_UP, keycode);
  }
  memcpy(g_previous_buttons, g_buttons, sizeof(g_previous_buttons));

  {
    const float hat_x = g_control_mode == ZV_CONTROL_MODE_GAMEPLAY ? dpad_x : 0.0f;
    const float hat_y = g_control_mode == ZV_CONTROL_MODE_GAMEPLAY ? dpad_y : 0.0f;
    if (g_control_mode == ZV_CONTROL_MODE_GAMEPLAY) {
      lx = clamp_axis(lx + dpad_x);
      ly = clamp_axis(ly + dpad_y);
    } else {
      /* Target-touch mode owns the left stick as a pointer and should not
       * move the character behind a menu or while selecting a target. */
      lx = 0.0f;
      ly = 0.0f;
      rx = 0.0f;
      ry = 0.0f;
      lt = 0.0f;
      rt = 0.0f;
    }
    /* Zombieville's analog Vertical axis has invert=true in the APK. The
     * Android MotionEvent uses positive-down Y, so keep SDL's sign here and
     * let Unity apply the serialized inversion. */
    if (inject && g_controller) {
      const float motion[] = {lx, ly, rx, ry, lt, rt, hat_x, hat_y};
      const uint32_t now = SDL_GetTicks();
      const int non_neutral = motion[0] != 0.0f || motion[1] != 0.0f ||
                              motion[2] != 0.0f || motion[3] != 0.0f ||
                              motion[4] != 0.0f || motion[5] != 0.0f ||
                              motion[6] != 0.0f || motion[7] != 0.0f;
      if (!g_motion_initialized || motion_changed(motion) ||
          (non_neutral &&
           now - g_motion_last_ticks >= MOTION_REFRESH_INTERVAL_MS)) {
        (void)inject(env, player,
                     ab_jni_motion_event(lx, ly, rx, ry, lt, rt, hat_x,
                                         hat_y));
        memcpy(g_motion_last, motion, sizeof(g_motion_last));
        g_motion_last_ticks = now;
        g_motion_initialized = 1;
      }
    }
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
    *visible = g_control_mode == ZV_CONTROL_MODE_TOUCH;
  if (width)
    *width = g_display_width;
  if (height)
    *height = g_display_height;
}

void zv_input_shutdown(void) {
  if (g_pointer_tap_release_pending)
    g_pointer_tap_release_pending = 0;
  if (g_controller) {
    SDL_GameControllerClose(g_controller);
    g_controller = NULL;
  }
  ab_jni_set_gamepad_available(0);
}
