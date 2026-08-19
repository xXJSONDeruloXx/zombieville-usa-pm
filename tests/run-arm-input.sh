#!/usr/bin/env bash
# Build and run the actual ARM input bridge against an SDL virtual controller.
set -euo pipefail

ROOT=$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
IMAGE=${ZV_BUILD_IMAGE:-katamari-build:latest}

command -v docker >/dev/null 2>&1 || {
  printf 'ARM input test requires Docker and %s\n' "$IMAGE" >&2
  exit 2
}
docker image inspect "$IMAGE" >/dev/null 2>&1 || {
  printf 'ARM input test requires Docker image %s\n' "$IMAGE" >&2
  exit 2
}

work=$(mktemp -d "${TMPDIR:-/tmp}/zombieville2-arm-input.XXXXXX")
trap 'find "$work" -depth -mindepth 1 -delete 2>/dev/null || true; rmdir "$work" 2>/dev/null || true' EXIT INT TERM

docker run --rm \
  -e SDL_VIDEODRIVER=offscreen \
  -v "$ROOT":/src:ro \
  -v "$work":/tmp/zombieville2-arm-input \
  -w /src \
  "$IMAGE" sh -eu -c '
    arm-linux-gnueabihf-gcc -std=gnu11 -O2 -Wall -Wextra -Werror \
      -I/src/src -I/src/vendor/nxloader/include -I/usr/include/SDL2 \
      -o /tmp/zombieville2-arm-input/probe \
      /src/tests/test_arm_input.c /src/src/zv_input.c \
      -L/usr/lib/arm-linux-gnueabihf -lSDL2 -ldl -lm -lpthread
    qemu-arm -L /usr/arm-linux-gnueabihf \
      /tmp/zombieville2-arm-input/probe \
      > /tmp/zombieville2-arm-input/output.txt
  '

output=$work/output.txt
for expected in \
  'virtual index=.*is_controller=1' \
  'gamepad_available=1' \
  'key action=0 keycode=202' \
  'key action=0 keycode=201' \
  'key action=0 keycode=200' \
  'key action=0 keycode=97' \
  'key action=0 keycode=96' \
  'touch action=0 x=320.00 y=240.00' \
  'touch action=0 x=320.00 y=.*' \
  'D-pad mode: digital movement' \
  'motion lx=0.00 ly=-1.00' \
  'key action=0 keycode=201' \
  'motion lx=-1.00 ly=1.00' \
  'pointer_moved=1 dpad_keys=0' \
  'gamepad_available=0' \
  'ARM input bridge probe complete'; do
  rg -q "$expected" "$output" || {
    printf 'ARM input bridge test failed: missing %s\n' "$expected" >&2
    cat "$output" >&2
    exit 1
  }
done

printf 'ARM input bridge: PASS SDL virtual controller and APK keycode mapping\n'
