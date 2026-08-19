# Zombieville 2

An experimental PortMaster port of the Android `Zombieville 2` 1.6.1 APK for
ARMv7 handhelds. The repository contains the native compatibility bridge and
packaging files; it does not contain the proprietary APK or game data.

Current development evidence:

- `libmain.so`, Mono and Unity 5.4 initialize from the owner APK under ARM QEMU.
- The bridge reaches Unity's render loop and exits cleanly at a bounded run in
  the QEMU harness.
- The APK's OpenSL ES/FMOD stream is delivered through SDL audio; the intro
  was also heard on the handheld.
- Complete physical controller and gameplay testing is still pending.

## Owner data

The supported file is `Zombieville 2_1.6.1.apk` with package
`com.MikaMobile.Zombieville2`, version code 6, size `68427523` bytes, and
SHA-256:

`e88b9fdf9ed22b80b8803c7cba5540e3e19afd709803c29f3b757a24042967f6`

Place a lawful copy in the port's `gamedata/` directory. NXExtract verifies
the package, size, and hash before installing `game.apk`.

## Controls

The native mappings are derived from the APK's serialized Unity InputManager
settings and its managed scripts:

| Control | Android/Unity binding |
| --- | --- |
| Left stick | Always `Horizontal` / `Vertical` analog movement (touch `joystick`) |
| D-pad | Touchscreen pointer by default; digital `Horizontal` / `Vertical` movement after mode shift |
| X | `Fire1` (touch `fire1`, weapon slot 1) |
| A | Tap at the pointer by default; `Fire2` (touch `fire2`, weapon slot 2) in movement mode |
| B | `Fire3` (touch `fire3`, weapon slot 3) |
| Y | Toggle D-pad pointer/movement mode (starts in pointer mode) |
| Start | `Pause` / Unity joystick button 0 (touch `Clock`) |
| Select/Back | Unity `Cancel` / joystick button 1 |
| Keyboard arrows or W/A/S/D, X, Z, C, Y, Enter, Escape | Development fallback |

Right-stick and trigger motion are forwarded by the bridge, but their gameplay
use has not been assigned until physical testing confirms the game's behavior.

## Development

Build with the included Docker-aware script:

```sh
./build.sh
```

Run host checks with:

```sh
./tests/run-host.sh
```

When the ARM build container is available, run the actual ARM input bridge
against an SDL virtual controller with:

```sh
./tests/run-arm-input.sh
```

The build requires the `katamari-build:latest` image or an ARMHF compiler and
SDL2/EGL/GLES2 development libraries. The APK is intentionally ignored by
Git and is never copied into release artifacts.
