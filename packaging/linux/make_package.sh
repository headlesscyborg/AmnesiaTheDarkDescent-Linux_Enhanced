#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)

BUILD_DIR=${1:-}
if [ -z "$BUILD_DIR" ]; then
    if [ -f "$REPO_ROOT/build/Amnesia.bin.x86_64" ]; then
        BUILD_DIR="$REPO_ROOT/build"
    elif [ -f "$REPO_ROOT/build-syslibs/Amnesia.bin.x86_64" ]; then
        BUILD_DIR="$REPO_ROOT/build-syslibs"
    else
        echo "usage: $0 <cmake-build-dir> [output.zip]" >&2
        exit 2
    fi
fi

if [ ! -f "$BUILD_DIR/Amnesia.bin.x86_64" ]; then
    echo "error: Amnesia.bin.x86_64 not found in build directory: $BUILD_DIR" >&2
    exit 1
fi

if ! command -v patchelf >/dev/null 2>&1; then
    echo "error: patchelf is required to make bundled libraries relocatable" >&2
    exit 1
fi

if ! command -v zip >/dev/null 2>&1; then
    echo "error: zip is required to create the package" >&2
    exit 1
fi

OUT=${2:-"$REPO_ROOT/dist/AmnesiaTDD-VulkanRT-linux-x86_64.zip"}
mkdir -p "$(dirname -- "$OUT")"
OUT=$(realpath -m "$OUT")

STAGING=$(mktemp -d)
trap 'rm -rf "$STAGING"' EXIT HUP INT TERM
ROOT_NAME="AmnesiaTDD-VulkanRT-linux-x86_64"
PKG="$STAGING/$ROOT_NAME"
mkdir -p "$PKG/lib64" "$PKG/licenses"

cp "$BUILD_DIR/Amnesia.bin.x86_64" "$PKG/Amnesia.bin.x86_64"
chmod 755 "$PKG/Amnesia.bin.x86_64"
if [ "${STRIP_BINARY:-1}" != "0" ]; then
    strip --strip-all "$PKG/Amnesia.bin.x86_64"
fi

cp "$SCRIPT_DIR/install.sh" "$PKG/install.sh"
cp "$SCRIPT_DIR/patch_deferred_light_rtshadow.py" "$PKG/patch_deferred_light_rtshadow.py"
cp "$SCRIPT_DIR/README-PACKAGE.txt" "$PKG/README.txt"
cp "$REPO_ROOT/CHANGELOG.md" "$PKG/CHANGELOG.md"
cp "$SCRIPT_DIR/THIRD_PARTY_NOTICES.txt" "$PKG/licenses/THIRD_PARTY_NOTICES.txt"
cp "$REPO_ROOT/LICENSE" "$PKG/licenses/GPL-3.0-or-later.txt"
chmod 755 "$PKG/install.sh" "$PKG/patch_deferred_light_rtshadow.py"

copy_system_lib() {
    name=$1
    for dir in /usr/lib /usr/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu /usr/local/lib; do
        if [ -e "$dir/$name" ]; then
            cp -L "$dir/$name" "$PKG/lib64/$name"
            chmod 755 "$PKG/lib64/$name"
            return 0
        fi
    done
    echo "error: required system library not found: $name" >&2
    return 1
}

for lib in \
    libSDL2-2.0.so.0 \
    libSDL3.so.0 \
    libopenal.so.1 \
    libvorbisfile.so.3 \
    libvorbis.so.0 \
    libogg.so.0 \
    libtheora.so.0 \
    libvulkan.so.1 \
    libshaderc_shared.so.1 \
    libglslang.so.16 \
    libSPIRV-Tools.so \
    libSPIRV-Tools-opt.so \
    libGL.so.1 \
    libGLU.so.1 \
    libGLdispatch.so.0 \
    libGLX.so.0 \
    libOpenGL.so.0 \
    libz.so.1 \
    libstdc++.so.6 \
    libgcc_s.so.1
do
    copy_system_lib "$lib"
done

# DevIL is not commonly available as a system package anymore; use the exact
# bundled copy this fork links against.
cp "$REPO_ROOT/HPL2/dependencies/lib/linux/lib64/libIL.so.1.1.0" "$PKG/lib64/libIL.so.1"
chmod 755 "$PKG/lib64/libIL.so.1"
strip --strip-unneeded "$PKG/lib64/libIL.so.1" 2>/dev/null || true

# Make transitive dependencies (notably shaderc -> glslang/SPIRV-Tools)
# resolve from the package directory even when the game is launched directly.
for lib in "$PKG"/lib64/*; do
    patchelf --set-rpath '$ORIGIN' "$lib"
done

copy_license() {
    src=$1
    dst=$2
    if [ -f "$src" ]; then
        cp "$src" "$PKG/licenses/$dst"
    fi
}

copy_license /usr/share/licenses/sdl2-compat/LICENSE SDL2.LICENSE
copy_license /usr/share/licenses/sdl3/LICENSE SDL3.LICENSE
copy_license /usr/share/licenses/libogg/COPYING libogg.COPYING
copy_license /usr/share/licenses/libvorbis/COPYING libvorbis.COPYING
copy_license /usr/share/licenses/libtheora/COPYING libtheora.COPYING
copy_license /usr/share/licenses/libtheora/LICENSE libtheora.LICENSE
copy_license /usr/share/licenses/zlib/LICENSE zlib.LICENSE
copy_license /usr/share/licenses/glslang/LICENSE glslang.LICENSE
copy_license /usr/share/licenses/glu/LICENSE GLU.LICENSE
copy_license /usr/share/licenses/libglvnd/LICENSE libglvnd.LICENSE
copy_license /usr/share/licenses/spdx/Apache-2.0.txt Apache-2.0.txt
copy_license /usr/share/licenses/spdx/LGPL-2.1-or-later.txt LGPL-2.1-or-later.txt
copy_license /usr/share/licenses/libstdc++/RUNTIME.LIBRARY.EXCEPTION GCC-Runtime-Library-Exception.txt
copy_license "$REPO_ROOT/HPL2/dependencies/include/vulkan/LICENSE.md" Vulkan-headers.LICENSE.md

{
    echo "AmnesiaTDD Vulkan/RT Linux package"
    echo "built: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    if git -C "$REPO_ROOT" rev-parse --short HEAD >/dev/null 2>&1; then
        echo "git-revision: $(git -C "$REPO_ROOT" describe --always --dirty 2>/dev/null || git -C "$REPO_ROOT" rev-parse --short HEAD)"
    fi
    echo "build-system: $(uname -srm)"
    echo "build-host-glibc: $(ldd --version 2>/dev/null | head -n 1)"
    echo "cxx: $(${CXX:-c++} --version 2>/dev/null | head -n 1)"
    if command -v objdump >/dev/null 2>&1; then
        max_glibc=$(objdump -T "$PKG/Amnesia.bin.x86_64" "$PKG"/lib64/* 2>/dev/null | sed -n 's/.*GLIBC_\([0-9][0-9.]*\).*/\1/p' | sort -Vu | tail -n 1)
        if [ -n "$max_glibc" ]; then
            echo "max-glibc-symbol: GLIBC_$max_glibc"
        fi
    fi
    echo "amnesia-sha256: $(sha256sum "$PKG/Amnesia.bin.x86_64" | awk '{print $1}')"
} > "$PKG/BUILD-INFO.txt"

# Sanity-check that every direct non-libc runtime dependency is actually in
# the overlay, not merely resolvable on the machine where the package is built.
if command -v objdump >/dev/null 2>&1; then
    missing_direct=0
    for needed in $(objdump -p "$PKG/Amnesia.bin.x86_64" 2>/dev/null | awk '/NEEDED/ {print $2}'); do
        case "$needed" in
            libc.so.6|libm.so.6|libdl.so.2|libpthread.so.0|librt.so.1)
                continue
                ;;
        esac
        if [ ! -e "$PKG/lib64/$needed" ]; then
            echo "error: direct dependency missing from package: $needed" >&2
            missing_direct=1
        fi
    done
    if [ "$missing_direct" != 0 ]; then
        exit 1
    fi
fi

if LD_LIBRARY_PATH="$PKG/lib64" ldd "$PKG/Amnesia.bin.x86_64" 2>&1 | grep -q 'not found'; then
    echo "error: packaged executable has unresolved runtime dependencies" >&2
    LD_LIBRARY_PATH="$PKG/lib64" ldd "$PKG/Amnesia.bin.x86_64" 2>&1 | grep 'not found' >&2
    exit 1
fi

rm -f "$OUT"
(
    cd "$STAGING"
    zip -qr "$OUT" "$ROOT_NAME"
)

echo "created: $OUT"
ls -lh "$OUT"
