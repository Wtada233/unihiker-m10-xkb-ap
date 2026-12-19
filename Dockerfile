# Automated static build for xkb-ap using Alpine Linux (musl native).
#
#   docker build --build-arg XKB_TARGETS="x86_64 aarch64" -t xkb-ap-builder .
#   ./tools/docker-build.sh
#
# x86_64 uses Alpine's native musl gcc; aarch64 uses the musl.cc
# aarch64-linux-musl cross toolchain downloaded during the build.

FROM alpine:3.22 AS builder

ARG XKB_TARGETS="x86_64 aarch64"

RUN apk add --no-cache \
        build-base linux-headers git patch \
        autoconf automake libtool pkgconf bison flex \
        curl tar

# Cross toolchain is only fetched when an aarch64 target is requested.
# Keep this layer before COPY so source changes do not re-download it.
RUN case " $XKB_TARGETS " in \
        *" aarch64 "*) \
            curl -fsSL https://musl.cc/aarch64-linux-musl-cross.tgz \
                | tar -xz -C /opt ;; \
    esac

WORKDIR /src
COPY . .

RUN set -eu; \
    mkdir -p /out; \
    for arch in $XKB_TARGETS; do \
        case "$arch" in \
            x86_64) \
                XKB_ARCH=x86_64 XKB_CC=/usr/bin/gcc \
                XKB_HOST="$(gcc -dumpmachine)" \
                    ./tools/build.sh; \
                cp build/xkb-ap /out/xkb-ap ;; \
            aarch64) \
                XKB_ARCH=aarch64 \
                XKB_CC=/opt/aarch64-linux-musl-cross/bin/aarch64-linux-musl-gcc \
                    ./tools/build.sh; \
                cp build/xkb-ap-aarch64 /out/xkb-ap-aarch64 ;; \
            *) \
                echo "unsupported XKB_TARGETS entry: $arch" >&2; \
                exit 1 ;; \
        esac; \
    done

FROM scratch
COPY --from=builder /out /out
