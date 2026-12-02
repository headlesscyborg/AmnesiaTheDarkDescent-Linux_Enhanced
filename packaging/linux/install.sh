#!/bin/sh
set -eu

PACKAGE_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
DEFAULT_TARGET="$HOME/.local/share/Steam/steamapps/common/Amnesia The Dark Descent"
TARGET=${1:-$DEFAULT_TARGET}

if [ ! -d "$TARGET" ]; then
    echo "error: Amnesia install directory not found: $TARGET" >&2
    echo "usage: ./install.sh [/path/to/Amnesia The Dark Descent]" >&2
    exit 1
fi

SHADER="$TARGET/core/shaders/deferred_light_frag.glsl"
if [ ! -f "$SHADER" ]; then
    echo "error: this does not look like a complete Amnesia installation;" >&2
    echo "missing: $SHADER" >&2
    exit 1
fi

if [ ! -f "$PACKAGE_DIR/Amnesia.bin.x86_64" ]; then
    echo "error: package is incomplete; Amnesia.bin.x86_64 is missing" >&2
    exit 1
fi

if ! command -v python3 >/dev/null 2>&1; then
    echo "error: python3 is required to patch the deferred light shader" >&2
    exit 1
fi

BACKUP="$TARGET/vulkan_rt_backup_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$BACKUP/lib64"

if [ -f "$TARGET/Amnesia.bin.x86_64" ]; then
    cp -a "$TARGET/Amnesia.bin.x86_64" "$BACKUP/"
fi
cp -a "$SHADER" "$BACKUP/deferred_light_frag.glsl"

if [ -d "$TARGET/lib64" ]; then
    for lib in "$PACKAGE_DIR"/lib64/*; do
        base=$(basename "$lib")
        if [ -e "$TARGET/lib64/$base" ]; then
            cp -a "$TARGET/lib64/$base" "$BACKUP/lib64/"
        fi
    done
fi

cp "$PACKAGE_DIR/Amnesia.bin.x86_64" "$TARGET/Amnesia.bin.x86_64"
chmod +x "$TARGET/Amnesia.bin.x86_64"

mkdir -p "$TARGET/lib64"
cp -a "$PACKAGE_DIR"/lib64/. "$TARGET/lib64/"

python3 "$PACKAGE_DIR/patch_deferred_light_rtshadow.py" "$TARGET"

echo ""
echo "Installed Vulkan/RT build into:"
echo "  $TARGET"
echo "Backup of replaced files:"
echo "  $BACKUP"
echo ""
echo "Start the game normally, then enable Vulkan in Graphics options."
echo "Ray tracing options are in the Ray Tracing options page."
