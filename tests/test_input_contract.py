#!/usr/bin/env python3
"""Fail closed if the APK-derived Zombieville 2 input contract regresses."""

from pathlib import Path


source = (Path(__file__).resolve().parents[1] / "src" / "zv_input.c").read_text(
    encoding="utf-8"
)

checks = {
    "A follows the APK Fire2 binding":
        "[SDL_CONTROLLER_BUTTON_A] = KEYCODE_BUTTON_14," in source,
    "B follows the APK Fire3 binding":
        "[SDL_CONTROLLER_BUTTON_B] = KEYCODE_BUTTON_13," in source,
    "X follows the APK Fire1 binding":
        "[SDL_CONTROLLER_BUTTON_X] = KEYCODE_BUTTON_15," in source,
    "Back follows the APK Cancel binding":
        "[SDL_CONTROLLER_BUTTON_BACK] = KEYCODE_BUTTON_B," in source
        and "KEYCODE_BUTTON_B = 97" in source,
    "D-pad defaults to the touchscreen pointer": all(
        token in source for token in (
            "g_pointer_mode = 1",
            "move_pointer(dpad_x, dpad_y)",
            "ab_jni_touch_event(TOUCH_ACTION_DOWN",
            "ab_jni_touch_event(TOUCH_ACTION_UP",
        )
    ),
    "Y toggles D-pad pointer and movement modes": all(
        token in source for token in (
            "SDL_CONTROLLER_BUTTON_Y",
            "g_pointer_mode = !g_pointer_mode",
            "digital movement",
        )
    ),
    "movement mode merges D-pad with the left stick": all(
        token in source for token in (
            "lx = clamp_axis(lx + dpad_x)",
            "ly = clamp_axis(ly + dpad_y)",
        )
    ),
    "Pause uses Unity joystick button 0":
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
    "Unity device availability follows SDL device state":
        "ab_jni_set_gamepad_available(g_controller != NULL);" in source
        and "ab_jni_set_gamepad_available(0);" in source,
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
    raise SystemExit("zombieville2 input contract: FAIL: " + "; ".join(failed))

print("zombieville2 input contract: PASS APK-bindings=1 pointer=1 analog=1 keyboard=1")
