# Changelog

## 0.1.0-test.1

- Initial Zombieville 2 1.6.1 ARMv7 compatibility bridge.
- Added APK-derived Unity input mappings for analog axes, D-pad, face buttons,
  pause, and keyboard fallback.
- Added exact owner-data extraction checks for package, size, and SHA-256.
- Verified Unity bring-up, Mono initialization, frame 120, and bounded clean
  exit under the QEMU harness.
- Added an OpenSL ES buffer-queue bridge to SDL audio and verified real title
  PCM output under QEMU and on the handheld.
- Added the APK's Cancel/back binding and the documented keyboard axis aliases.
- Changed the default D-pad path to a touchscreen pointer with A tapping at the
  pointer; Y now switches the D-pad to digital movement like the left stick.
- Made NXExtract owner-data setup headless so MUOS devices without a visible
  extractor renderer can validate and install the APK.

This is a development build. Complete physical controller and gameplay support
remain to be validated.
