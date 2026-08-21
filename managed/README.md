# Managed compatibility asset

`Assembly-UnityScript.dll` is the compatibility build for the exact owner APK
validated by `extractor.json`:

- Original SHA-256: `9406504096d9bc70716cc749a4c09ff4770b754d2595fca51ff6db8e44c82a47`
- Replacement SHA-256: `22b921810e671beb4f23920ea7578315ecf95749b62a262fdc2f97c32ee5b115`

The replacement removes the title-screen digit-score instantiation that is
null in this APK's serialized data, supplies deterministic portrait touch bands
for the title-screen New Game, Resume, Options, and Tutorial handlers because
the port's physics raycast does not return the serialized menu colliders, and
adds the same explicit touch treatment for character selection and the GO
button. It preserves the serialized gameplay and level-generation paths; the
native bridge copies it over the extracted owner assembly and also supplies it
through Mono's image loader before Mono starts.

This binary was generated from the exact owner assembly with the APK-specific
patch and is intentionally pinned by the package contract. Experimental
preload and object-reuse variants are not included because they triggered
Mono runtime assertions during device testing.
