#!/usr/bin/env bash
# Build the ARMv7 softfp Unity bridge used by the Zombieville USA PortMaster port.
set -euo pipefail

PORT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
IMAGE=${ZV_BUILD_IMAGE:-katamari-build:latest}

if [[ ${ZV_IN_DOCKER:-0} != 1 ]] && command -v docker >/dev/null 2>&1 &&
   docker image inspect "$IMAGE" >/dev/null 2>&1; then
  exec docker run --rm \
    -e ZV_IN_DOCKER=1 \
    -v "$PORT_DIR":/src \
    -w /src \
    "$IMAGE" /src/build.sh
fi

CC=${ARMHF_CC:-arm-linux-gnueabihf-gcc}
command -v "$CC" >/dev/null 2>&1 || {
  printf 'zombievilleusa build error: ARMHF compiler not found: %s\n' "$CC" >&2
  exit 1
}

ROOT=${ZV_ROOT:-$PORT_DIR}
OUTPUT=${ZV_OUTPUT:-$ROOT/zombievilleusa}
export LC_ALL=C
export TZ=UTC

SOURCES=(
  "$ROOT/src/zv_probe.c"
  "$ROOT/src/zv_input.c"
  "$ROOT/src/zv_cursor.c"
  "$ROOT/src/zv_sha1.c"
  "$ROOT/src/zv_time.c"
  "$ROOT/src/zv_egl.c"
  "$ROOT/src/zv_opensles.c"
  "$ROOT/src/ab_log.c"
  "$ROOT/src/ab_apk.c"
  "$ROOT/src/ab_bionic.c"
  "$ROOT/src/ab_pthread.c"
  "$ROOT/src/ab_stdio.c"
  "$ROOT/src/ab_gl.c"
  "$ROOT/src/ab_jni.c"
  "$ROOT/src/ab_locale.c"
  "$ROOT/vendor/nxloader/src/nxloader.c"
  "$ROOT/vendor/nxloader/src/nxloader_elf32.c"
  "$ROOT/vendor/nxloader/src/nxloader_elf64.c"
  "$ROOT/vendor/nxloader/src/nxloader_hooks.c"
  "$ROOT/vendor/nxloader/src/nxloader_protect.c"
  "$ROOT/vendor/nxloader/src/nxloader_registry.c"
  "$ROOT/vendor/nxloader/src/nxloader_softfp.c"
)

INCLUDES=(
  -I"$ROOT/src"
  -I"$ROOT/vendor/nxloader/include"
  -I/usr/include/SDL2
)

CFLAGS=(
  -std=gnu11
  -march=armv7-a
  -mfpu=neon
  -mfloat-abi=hard
  -include "$ROOT/src/ab_build_features.h"
  -include "$ROOT/vendor/nxabi/include/nx_symver.h"
  -include "$ROOT/src/ab_symver.h"
  -O2
  -fPIE
  -fno-strict-aliasing
  -fno-omit-frame-pointer
  -Wall
  -Wextra
  -Wno-unused-parameter
  -Wno-unused-function
  -Wno-format-truncation
  -Wno-int-to-pointer-cast
  -Wno-pointer-to-int-cast
  -fno-builtin-powf
  -fno-builtin-expf
  -fno-builtin-exp2f
  -fno-builtin-logf
  -fno-builtin-log2f
)

"$CC" "${CFLAGS[@]}" "${INCLUDES[@]}" \
  -o "$OUTPUT" \
  "${SOURCES[@]}" \
  -L/usr/lib/arm-linux-gnueabihf \
  -Wl,--no-as-needed \
  -lSDL2 -lEGL -lGLESv2 -lz \
  -Wl,--as-needed \
  -ldl -lm -lpthread \
  -Wl,--unresolved-symbols=ignore-all \
  -Wl,-z,noexecstack

chmod 0755 "$OUTPUT"
printf 'ZOMBIEVILLEUSA BUILD OK: %s\n' "$OUTPUT"
file "$OUTPUT"
sha256sum "$OUTPUT"
