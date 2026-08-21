# Zombieville USA

An ARMv7 PortMaster port of the Android `Zombieville USA` 1.1 APK. The
repository contains the native compatibility bridge and packaging files, plus
a small APK-specific managed compatibility assembly; it does not contain the
proprietary APK or game data.

Current development evidence:

- `libmain.so`, Mono and Unity 4.7.2 initialize from the owner APK under ARM QEMU.
- Scripted ARM QEMU input reaches the title screen, main menu, character select,
  and live gameplay with the HUD, player, enemies, and controls rendered.
- The APK's OpenSL ES/FMOD stream is delivered through SDL audio; the intro
  was also heard on the handheld.
- The muOS device path has been exercised over ADB through title navigation,
  character selection, gameplay input, performance tracing, and the exit chord.

## Owner data

The supported file is `com.MikaMobile.ZombievilleUSA-1.apk` with package
`com.MikaMobile.ZombievilleUSA`, version code 1, size `21306634` bytes, and
SHA-256:

`dcc54845b87c8f2be986cfe42fed9d3fc727e52be3fdb2961ab82103cf324cad`

Place a lawful copy in the port's `gamedata/` directory. NXExtract verifies
the package, size, and hash before installing `game.apk`.

The port includes `managed/Assembly-UnityScript.dll`, a compatibility build for
this exact APK. The native bridge installs and loads it automatically because
the original title-screen assembly cannot traverse this APK's serialized menu
objects on its own.

## Controls

The native mappings are derived from the APK's serialized Unity InputManager
settings and its managed scripts:

| Control | Android/Unity binding |
| --- | --- |
| Left stick | Moves the target pointer by default; analog `Horizontal` / `Vertical` movement after Y mode shift |
| D-pad | Moves the target pointer by default; digital `Horizontal` / `Vertical` movement after Y mode shift |
| X (north) | `Fire1` (Unity joystick button 0, shoot) |
| A (east) | Tap at the target pointer by default; `Fire2` (Unity joystick button 1) in movement mode |
| B (south) | `Fire3` (Unity joystick button 2) |
| Y (west) | Toggle target-pointer/gameplay-movement mode (starts in pointer mode) |
| Start | Unity `Submit` / joystick button 0 (the in-game pause action uses the same button) |
| Select/Back | Unity `Cancel` / joystick button 1 |
| Start + Select/Back | Hold together for 250 ms to exit the port |
| Keyboard arrows or W/A/S/D, X, Z, C, Y, Enter, Escape | Development fallback |

Right-stick and trigger motion are forwarded by the bridge, but their gameplay
use has not been assigned.

## Performance notes

The original Unity 4 game creates the first level synchronously when New Game
is selected. H700 traces identify the long transition in the managed
`Playercontrol.generateLevel()` `Object.Instantiate` path rather than in the
SDL swap, `glFinish`, cursor, or audio bridge. Motion injection is cached and
limited to changed/non-neutral samples, and `ZV_PERF_TRACE=1` enables frame,
input, and render timing in the port log. Unsafe preload/object-reuse attempts
were rejected after they triggered Mono assertions, so the shipped build keeps
the original level semantics. Removing the redundant title `digit` cleanup
scan reduced the same-trace H700 New Game transition from about 34 seconds to
about 26 seconds, but synchronous house generation remains a known
Unity-on-H700 limitation.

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
