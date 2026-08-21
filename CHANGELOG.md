# Changelog

## 0.1.0-test.2

- Initial Zombieville USA 1.1 ARMv7 compatibility bridge.
- Added APK-derived Unity input mappings for analog axes, D-pad, face buttons,
  pause, and keyboard fallback.
- Added exact owner-data extraction checks for package, size, and SHA-256.
- Added the APK-specific managed compatibility assembly required to traverse
  the serialized title-screen and character-select objects.
- Verified Unity bring-up, Mono initialization, title-screen navigation, and
  live gameplay under ARM QEMU with the HUD, player, enemies, and controls
  rendered.
- Added an OpenSL ES buffer-queue bridge to SDL audio and verified real title
  PCM output under QEMU and on the handheld.
- Added the APK's Cancel/back binding and the documented keyboard axis aliases.
- Changed the default D-pad path to a touchscreen pointer with A tapping at the
  pointer; Y now switches the D-pad to digital movement like the left stick.
- Added Nintendo-layout face-button handling for the H700 mapping, left-stick
  target-pointer control, and a held Start+Select exit chord.
- Removed redundant per-frame diagnostic work from the native bridge and kept
  opt-in `ZV_PERF_TRACE` timing for diagnosing Unity render and level-load cost.
- Removed the redundant title digit cleanup scan; an H700 A/B trace reduced the
  observed New Game transition while preserving the original level generator.
- Reworked the managed compatibility asset's menu and character-select hit
  paths while preserving the original gameplay and level-generation code.
- Documented the remaining synchronous first-level asset-generation wait after
  device traces localized it to `Playercontrol.generateLevel()`.
- Made NXExtract owner-data setup headless so MUOS devices without a visible
  extractor renderer can validate and install the APK.

This is a development release candidate. Final hands-on controller coverage is
still recommended in addition to the completed ADB/muOS validation.
