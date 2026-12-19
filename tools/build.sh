#!/bin/sh
# Build the single static xkb-ap binary from the forked hostapd + dnsmasq
# sources and the bundled libnl.
#
# Sources are copied into build/src/ and patched/built there; the submodule
# working trees are never modified.
#
# Default target is x86_64 using the musl headers/libc.a from sda3
# (tools/musl-gcc).  For the UNIHIKER board (aarch64):
#   XKB_ARCH=aarch64 ./tools/build.sh
# optionally pointing XKB_CC at another aarch64-linux-musl-gcc.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

ARCH="${XKB_ARCH:-x86_64}"
BUILD_DIR="$ROOT/build"
SRC_DIR="$BUILD_DIR/src"
case "$ARCH" in
  x86_64)
    CC="${XKB_CC:-$ROOT/tools/musl-gcc}"
    HOST="${XKB_HOST:-x86_64-linux-musl}"
    OUT="$BUILD_DIR/xkb-ap"
    ;;
  aarch64)
    CC="${XKB_CC:-/home/LankeOS/work/toolchains/aarch64-linux-musl-cross/bin/aarch64-linux-musl-gcc}"
    HOST="${XKB_HOST:-aarch64-linux-musl}"
    OUT="$BUILD_DIR/xkb-ap-aarch64"
    ;;
  *)
    echo "unsupported XKB_ARCH: $ARCH" >&2
    exit 1
    ;;
esac

LIBNL="$SRC_DIR/third_party/libnl"
CFLAGS_COMMON="-O2 -fno-pie"
LDFLAGS_COMMON="-static -no-pie"

# Use the cross objcopy matching the compiler when available.
CC_PREFIX=${CC%gcc}
if [ -x "${CC_PREFIX}objcopy" ]; then
    OBJCOPY="${CC_PREFIX}objcopy"
else
    OBJCOPY=objcopy
fi

# Submodules are pinned at upstream release commits.
if [ ! -f hostapd/hostapd/main.c ] || [ ! -f dnsmasq/src/option.c ] || \
   [ ! -f third_party/libnl/configure.ac ]; then
    echo "==> initializing git submodules"
    git -C "$ROOT" submodule update --init hostapd dnsmasq third_party/libnl
fi

copy_repo() {
    repo="$1"
    dest="$SRC_DIR/$repo"
    rm -rf "$dest"
    mkdir -p "$dest"
    cp -a "$ROOT/$repo/." "$dest/"
    rm -rf "$dest/.git"
}

echo "==> copying sources to build/src ($ARCH)"
mkdir -p "$BUILD_DIR"
rm -rf "$SRC_DIR"
mkdir -p "$SRC_DIR"
copy_repo hostapd
copy_repo dnsmasq
copy_repo third_party/libnl

apply_patch() {
    repo="$1"
    patch_file="$2"
    if [ ! -f "$patch_file" ]; then
        return 0
    fi
    if patch -p1 -d "$SRC_DIR/$repo" --dry-run --reverse -s -f < "$patch_file" \
        >/dev/null 2>&1; then
        echo "==> patch already applied in build/src/$repo: $(basename "$patch_file")"
    else
        echo "==> applying $(basename "$patch_file") to build/src/$repo"
        patch -p1 -d "$SRC_DIR/$repo" -s -f --no-backup-if-mismatch < "$patch_file"
    fi
}
for p in "$ROOT"/patches/hostapd-*.patch; do
    [ -f "$p" ] && apply_patch hostapd "$p"
done
for p in "$ROOT"/patches/dnsmasq-*.patch; do
    [ -f "$p" ] && apply_patch dnsmasq "$p"
done

echo "$ARCH" > "$BUILD_DIR/.arch"

echo "==> libnl ($ARCH)"
(
    cd "$LIBNL"
    if [ ! -f configure ]; then
        autoreconf -fi
    fi
    ./configure --host="$HOST" --disable-shared \
        --enable-static --disable-cli --disable-manpages \
        --disable-doc CC="$CC" CFLAGS="$CFLAGS_COMMON" \
        LDFLAGS="$LDFLAGS_COMMON"
    make -j"$(nproc)"
)

echo "==> hostapd ($ARCH)"
cat > "$SRC_DIR/hostapd/hostapd/.config" <<'EOF2'
CONFIG_DRIVER_NL80211=y
CONFIG_LIBNL32=y
CONFIG_TLS=internal
CONFIG_INTERNAL_LIBTOMMATH=y
CONFIG_IEEE80211N=y
CONFIG_NO_ACCOUNTING=y
CONFIG_NO_RADIUS=y
CONFIG_NO_VLAN=y
CONFIG_NO_DUMP_STATE=y
EOF2
# Build only link hostapd (no hostapd_cli).
env CC="$CC" CFLAGS="$CFLAGS_COMMON -I$LIBNL/include" \
    LDFLAGS="$LDFLAGS_COMMON -L$LIBNL/lib/.libs" \
    make -C "$SRC_DIR/hostapd/hostapd" -j"$(nproc)" hostapd

echo "==> dnsmasq ($ARCH)"
make -C "$SRC_DIR/dnsmasq" -j"$(nproc)" CC="$CC" CFLAGS="$CFLAGS_COMMON -Wall -W" \
    LDFLAGS="$LDFLAGS_COMMON" COPTS=""

echo "==> combine objects ($ARCH)"
rm -rf "$BUILD_DIR/objs"
mkdir -p "$BUILD_DIR/objs/hostapd" "$BUILD_DIR/objs/dnsmasq"

# hostapd objects (mirror the build tree layout)
(
    cd "$SRC_DIR/hostapd/build/hostapd"
    find . -name '*.o' -print
) | while IFS= read -r rel; do
    mkdir -p "$BUILD_DIR/objs/hostapd/$(dirname "$rel")"
    cp "$SRC_DIR/hostapd/build/hostapd/$rel" "$BUILD_DIR/objs/hostapd/$rel"
done

# Rename hostapd's main() so it can be called from our wrapper.
"$OBJCOPY" --redefine-sym main=hostapd_main "$BUILD_DIR/objs/hostapd/main.o"

# dnsmasq objects: rename main() and the one colliding global symbol.
for o in "$SRC_DIR/dnsmasq/src/"*.o; do
    b=$(basename "$o")
    cp "$o" "$BUILD_DIR/objs/dnsmasq/$b"
    "$OBJCOPY" --redefine-sym main=dnsmasq_main \
            --redefine-sym netlink_init=dnsmasq_netlink_init \
            "$BUILD_DIR/objs/dnsmasq/$b"
done

echo "==> xkb-ap ($ARCH)"
"$CC" $CFLAGS_COMMON -c src/xkb-ap.c -o "$BUILD_DIR/xkb-ap.o"
find "$BUILD_DIR/objs" -name '*.o' -print > "$BUILD_DIR/objs.list"
# shellcheck disable=SC2046
"$CC" $LDFLAGS_COMMON -o "$OUT" \
    "$BUILD_DIR/xkb-ap.o" $(cat "$BUILD_DIR/objs.list") \
    -L"$LIBNL/lib/.libs" -lnl-3 -lnl-genl-3 -lm

echo "built: $OUT"
