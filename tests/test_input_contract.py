#!/usr/bin/env python3
"""Fail closed if the APK-derived Zombieville USA input contract regresses."""

from pathlib import Path


source = (Path(__file__).resolve().parents[1] / "src" / "zv_input.c").read_text(
    encoding="utf-8"
)

checks = {
    "A follows the APK Fire2 binding":
        "[SDL_CONTROLLER_BUTTON_A] = KEYCODE_BUTTON_B," in source,
    "B follows the APK Fire3 binding":
        "[SDL_CONTROLLER_BUTTON_B] = KEYCODE_BUTTON_C," in source,
    "X follows the APK Fire1 binding":
        "[SDL_CONTROLLER_BUTTON_X] = KEYCODE_BUTTON_A," in source,
    "Back follows the APK Cancel binding":
        "[SDL_CONTROLLER_BUTTON_BACK] = KEYCODE_BUTTON_B," in source
        and "KEYCODE_BUTTON_B = 97" in source,
    "D-pad defaults to the touchscreen pointer": all(
        token in source for token in (
            "g_control_mode = ZV_CONTROL_MODE_TOUCH",
            "move_pointer(clamp_axis(pointer_x), clamp_axis(pointer_y))",
            "ab_jni_touch_event(TOUCH_ACTION_DOWN",
            "ab_jni_touch_event(TOUCH_ACTION_UP",
        )
    ),
    "Y toggles D-pad pointer and movement modes": all(
        token in source for token in (
            "SDL_CONTROLLER_BUTTON_Y",
            "g_control_mode == ZV_CONTROL_MODE_TOUCH",
            "ZV_CONTROL_MODE_GAMEPLAY",
            "gameplay movement",
        )
    ),
    "movement mode merges D-pad with the left stick": all(
        token in source for token in (
            "lx = clamp_axis(lx + dpad_x)",
            "ly = clamp_axis(ly + dpad_y)",
        )
    ),
    "Submit and pause use Unity joystick button 0":
        "[SDL_CONTROLLER_BUTTON_START] = KEYCODE_BUTTON_A," in source
        and "KEYCODE_BUTTON_A = 96" in source,
    "left and right analog axes are forwarded": all(
        token in source for token in (
            "SDL_CONTROLLER_AXIS_LEFTX",
            "SDL_CONTROLLER_AXIS_LEFTY",
            "SDL_CONTROLLER_AXIS_RIGHTX",
            "SDL_CONTROLLER_AXIS_RIGHTY",
        )
    ),
    "analog events require a real controller":
        "if (inject && g_controller)" in source,
    "H700 touch rotation is normalized and configurable": all(
        token in source for token in (
            "zv_input_set_touch_rotation",
            "case 90:",
            "*transformed_x = y",
            "*transformed_y = x",
            "*transformed_y = height - y",
            "transform_touch",
        )
    ),
    "the left stick can move the target pointer": all(
        token in source for token in (
            "apply_deadzone(lx)",
            "apply_deadzone(ly)",
            "POINTER_STICK_DEADZONE",
        )
    ),
    "H700 normalizes physical Start and Select": all(
        token in source
        for token in (
            "H700_RAW_SELECT = 12",
            "H700_RAW_START = 13",
            "SDL_CONTROLLER_BUTTON_BACK",
            "SDL_CONTROLLER_BUTTON_START",
        )
    ),
    "keyboard fallback is retained alongside a controller": all(
        token in source for token in (
            "g_keyboard_buttons",
            "g_controller_buttons",
            "g_buttons[button] = g_controller_buttons[button] ||",
        )
    ),
    "Unity device availability follows SDL device state":
        "ab_jni_set_gamepad_available(g_controller != NULL);" in source
        and "ab_jni_set_gamepad_available(0);" in source,
    "Start+Select exits after a held chord": all(
        token in source
        for token in (
            "EXIT_CHORD_HOLD_MS 250u",
            "g_buttons[SDL_CONTROLLER_BUTTON_START]",
            "g_buttons[SDL_CONTROLLER_BUTTON_BACK]",
            "Start+Select exit chord accepted",
        )
    ),
    "keyboard fallback remains available": all(
        token in source for token in (
            "SDL_SCANCODE_UP",
            "SDL_SCANCODE_W",
            "SDL_SCANCODE_X",
            "SDL_SCANCODE_RETURN",
            "SDL_SCANCODE_ESCAPE",
        )
    ),
    "vertical inversion is delegated to the APK mapping":
        "let Unity apply the serialized inversion" in source,
}

failed = [name for name, passed in checks.items() if not passed]
if failed:
    raise SystemExit("zombievilleusa input contract: FAIL: " + "; ".join(failed))

print("zombievilleusa input contract: PASS APK-bindings=1 pointer=1 analog=1 keyboard=1")
