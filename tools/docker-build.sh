#!/bin/sh
# Build xkb-ap inside an Alpine Docker container and copy the resulting
# static binaries out to ./build/.
#
#   ./tools/docker-build.sh
#   XKB_TARGETS="x86_64" ./tools/docker-build.sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

# Submodule sources must be present in the build context.
if [ ! -f hostapd/hostapd/main.c ] || [ ! -f dnsmasq/src/option.c ] || \
   [ ! -f third_party/libnl/configure.ac ]; then
    echo "==> initializing git submodules"
    git submodule update --init hostapd dnsmasq third_party/libnl
fi

TARGETS="${XKB_TARGETS:-x86_64 aarch64}"
IMAGE="${XKB_IMAGE:-xkb-ap-builder}"

echo "==> docker build ($TARGETS)"
docker build --build-arg "XKB_TARGETS=$TARGETS" -t "$IMAGE" .

cid=$(docker create "$IMAGE" /bin/true)
trap 'docker rm -f "$cid" >/dev/null 2>&1 || true' EXIT
mkdir -p build
docker cp "$cid:/out/." build/
docker rm "$cid" >/dev/null
trap - EXIT

echo "==> built:"
ls -lh build/xkb-ap build/xkb-ap-aarch64 2>/dev/null || ls -lh build/
