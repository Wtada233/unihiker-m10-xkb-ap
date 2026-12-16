#!/bin/sh
# Build the single static xkb-ap binary from the forked hostapd + dnsmasq
# sources and the bundled libnl.
#
# Default target is x86_64 using the musl headers/libc.a from sda3
# (tools/musl-gcc).  For the UNIHIKER board (aarch64):
#   XKB_ARCH=aarch64 ./tools/build.sh
# optionally pointing XKB_CC at another aarch64-linux-musl-gcc.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

ARCH="${XKB_ARCH:-x86_64}"
case "$ARCH" in
  x86_64)
    CC="${XKB_CC:-$ROOT/tools/musl-gcc}"
    HOST="${XKB_HOST:-x86_64-linux-musl}"
    OUT="$ROOT/build/xkb-ap"
    ;;
  aarch64)
    CC="${XKB_CC:-/home/LankeOS/work/toolchains/aarch64-linux-musl-cross/bin/aarch64-linux-musl-gcc}"
    HOST="${XKB_HOST:-aarch64-linux-musl}"
    OUT="$ROOT/build/xkb-ap-aarch64"
    ;;
  *)
    echo "unsupported XKB_ARCH: $ARCH" >&2
    exit 1
    ;;
esac

LIBNL="$ROOT/third_party/libnl"
CFLAGS_COMMON="-O2 -fno-pie"
LDFLAGS_COMMON="-static -no-pie"

# Use the cross objcopy matching the compiler when available.
CC_PREFIX=${CC%gcc}
if [ -x "${CC_PREFIX}objcopy" ]; then
    OBJCOPY="${CC_PREFIX}objcopy"
else
    OBJCOPY=objcopy
fi

# Submodules are pinned at upstream release commits; local changes live in
# patches/ and are applied to the submodule working trees at build time.
if [ ! -f hostapd/hostapd/main.c ] || [ ! -f dnsmasq/src/option.c ] || \
   [ ! -f "$LIBNL/configure.ac" ]; then
    echo "==> initializing git submodules"
    git -C "$ROOT" submodule update --init hostapd dnsmasq third_party/libnl
fi

apply_patch() {
    repo="$1"
    patch="$2"
    if [ ! -f "$ROOT/$patch" ]; then
        return 0
    fi
    if git -C "$ROOT/$repo" apply --reverse --check "$ROOT/$patch" \
        >/dev/null 2>&1; then
        echo "==> patch already applied: $patch"
    else
        echo "==> applying $patch to $repo"
        git -C "$ROOT/$repo" apply "$ROOT/$patch"
    fi
}
for p in "$ROOT"/patches/hostapd-*.patch; do
    [ -f "$p" ] && apply_patch hostapd "patches/$(basename "$p")"
done
for p in "$ROOT"/patches/dnsmasq-*.patch; do
    [ -f "$p" ] && apply_patch dnsmasq "patches/$(basename "$p")"
done

mkdir -p build
PREV_ARCH=""
[ -f build/.arch ] && PREV_ARCH=$(cat build/.arch)
if [ "$PREV_ARCH" != "$ARCH" ]; then
    echo "==> switching build arch ${PREV_ARCH:-none} -> $ARCH"
    rm -rf hostapd/build hostapd/hostapd/hostapd
    make -C dnsmasq clean >/dev/null 2>&1 || true
    if [ -f "$LIBNL/Makefile" ]; then
        make -C "$LIBNL" clean >/dev/null 2>&1 || true
        rm -f "$LIBNL/Makefile" "$LIBNL/config.status" "$LIBNL/config.log"
    fi
fi
echo "$ARCH" > build/.arch

echo "==> libnl ($ARCH)"
if [ ! -f "$LIBNL/lib/.libs/libnl-3.a" ]; then
    (
        cd "$LIBNL"
        if [ ! -f configure ]; then
            autoreconf -fi
        fi
        if [ ! -f Makefile ]; then
            ./configure --host="$HOST" --disable-shared \
                --enable-static --disable-cli --disable-manpages \
                --disable-doc CC="$CC" CFLAGS="$CFLAGS_COMMON" \
                LDFLAGS="$LDFLAGS_COMMON"
        fi
        make -j"$(nproc)"
    )
fi

echo "==> hostapd ($ARCH)"
if [ ! -f hostapd/hostapd/.config ]; then
    cat > hostapd/hostapd/.config <<'EOF'
CONFIG_DRIVER_NL80211=y
CONFIG_LIBNL32=y
CONFIG_TLS=internal
CONFIG_INTERNAL_LIBTOMMATH=y
CONFIG_IEEE80211N=y
CONFIG_NO_ACCOUNTING=y
CONFIG_NO_RADIUS=y
CONFIG_NO_VLAN=y
CONFIG_NO_DUMP_STATE=y
EOF
fi
# Build any missing/outdated objects, but only link hostapd (no hostapd_cli).
env CC="$CC" CFLAGS="$CFLAGS_COMMON -I$LIBNL/include" \
    LDFLAGS="$LDFLAGS_COMMON -L$LIBNL/lib/.libs" \
    make -C hostapd/hostapd -j"$(nproc)" hostapd

echo "==> dnsmasq ($ARCH)"
make -C dnsmasq -j"$(nproc)" CC="$CC" CFLAGS="$CFLAGS_COMMON -Wall -W" \
    LDFLAGS="$LDFLAGS_COMMON" COPTS=""

echo "==> combine objects ($ARCH)"
rm -rf build/objs
mkdir -p build/objs/hostapd build/objs/dnsmasq

# hostapd objects (mirror the build tree layout)
(
    cd hostapd/build/hostapd
    find . -name '*.o' -print
) | while IFS= read -r rel; do
    mkdir -p "build/objs/hostapd/$(dirname "$rel")"
    cp "hostapd/build/hostapd/$rel" "build/objs/hostapd/$rel"
done

# Rename hostapd's main() so it can be called from our wrapper.
"$OBJCOPY" --redefine-sym main=hostapd_main build/objs/hostapd/main.o

# dnsmasq objects: rename main() and the one colliding global symbol.
for o in dnsmasq/src/*.o; do
    b=$(basename "$o")
    cp "$o" "build/objs/dnsmasq/$b"
    "$OBJCOPY" --redefine-sym main=dnsmasq_main \
            --redefine-sym netlink_init=dnsmasq_netlink_init \
            "build/objs/dnsmasq/$b"
done

echo "==> xkb-ap ($ARCH)"
"$CC" $CFLAGS_COMMON -c src/xkb-ap.c -o build/xkb-ap.o
find build/objs -name '*.o' -print > build/objs.list
# shellcheck disable=SC2046
"$CC" $LDFLAGS_COMMON -o "$OUT" \
    build/xkb-ap.o $(cat build/objs.list) \
    -L"$LIBNL/lib/.libs" -lnl-3 -lnl-genl-3 -lm

echo "built: $OUT"
