# Installation

This is a bring-your-own-data PortMaster package. It contains no APK or other
proprietary game data. It does include the small managed compatibility
assembly needed by this APK's title-screen path.

1. Obtain a lawful copy of `com.MikaMobile.ZombievilleUSA-1.apk`.
2. Install the release ZIP through PortMaster, or copy its extracted
   `Zombieville USA.sh` and `zombievilleusa/` directory into the handheld's
   `ports/` directory.
3. Put the APK in `ports/zombievilleusa/gamedata/`.
4. Launch `Zombieville USA` from the handheld menu.

NXExtract checks the Android package name, exact file size, and SHA-256 before
installing `game.apk`. Keep `gamedata/`, `cache/`, and `saves/` in place for
future launches.

The supported APK is:

```text
package:   com.MikaMobile.ZombievilleUSA
version:   1.1 (1)
size:      21306634 bytes
sha256:    dcc54845b87c8f2be986cfe42fed9d3fc727e52be3fdb2961ab82103cf324cad
```
