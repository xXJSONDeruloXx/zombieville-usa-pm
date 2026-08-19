# Installation

This is a bring-your-own-data PortMaster package. It contains no APK or other
proprietary game data.

1. Obtain a lawful copy of `Zombieville 2_1.6.1.apk`.
2. Install the release ZIP through PortMaster, or copy its extracted
   `Zombieville 2.sh` and `zombieville2/` directory into the handheld's
   `ports/` directory.
3. Put the APK in `ports/zombieville2/gamedata/`.
4. Launch `Zombieville 2` from the handheld menu.

NXExtract checks the Android package name, exact file size, and SHA-256 before
installing `game.apk`. Keep `gamedata/`, `cache/`, and `saves/` in place for
future launches.

The supported APK is:

```text
package:   com.MikaMobile.Zombieville2
version:   1.6.1 (6)
size:      68427523 bytes
sha256:    e88b9fdf9ed22b80b8803c7cba5540e3e19afd709803c29f3b757a24042967f6
```
