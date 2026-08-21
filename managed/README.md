# Managed compatibility asset

`Assembly-UnityScript.dll` is the compatibility build for the exact owner APK
validated by `extractor.json`:

- Original SHA-256: `9406504096d9bc70716cc749a4c09ff4770b754d2595fca51ff6db8e44c82a47`
- Replacement SHA-256: `8cf7f9235f81e438fd6eb3e0c8cf4f79ca7c3240f5b6533bf5afd1cb0cdfd0bf`

The replacement removes the title-screen digit-score instantiation that is
null in this APK's serialized data, supplies deterministic portrait touch bands
for the title-screen New Game, Resume, Options, and Tutorial handlers because
the port's physics raycast does not return the serialized menu colliders, and
adds the same explicit touch treatment for character selection and the GO
button. It preserves the serialized gameplay and level-generation paths; the
native bridge copies it over the extracted owner assembly and also supplies it
through Mono's image loader before Mono starts. The start coroutine also omits
the redundant global `digit` cleanup scan after the broken title digit path is
removed; this was A/B-tested on the H700 without changing gameplay generation.

This binary was generated from the exact owner assembly with the APK-specific
patch and is intentionally pinned by the package contract. Experimental
preload and object-reuse variants are not included because they triggered
Mono runtime assertions during device testing.
