#!/usr/bin/env python3
"""Patch Amnesia's deferred light shader for the Vulkan RT shadow mask.

The shader is part of the proprietary game data, so it cannot be shipped in
this package. This script patches the copy inside an existing game install.
It is idempotent and preserves the original file's CRLF/LF line endings.
"""

from pathlib import Path
import shutil
import sys


def resolve_shader_path(arg: str) -> Path:
    path = Path(arg).expanduser()
    if path.is_dir():
        path = path / "core" / "shaders" / "deferred_light_frag.glsl"
    return path


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {Path(sys.argv[0]).name} <game-directory-or-deferred_light_frag.glsl>", file=sys.stderr)
        return 2

    shader = resolve_shader_path(sys.argv[1])
    if not shader.is_file():
        print(f"error: shader not found: {shader}", file=sys.stderr)
        return 1

    raw = shader.read_bytes()
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        print(f"error: shader is not valid UTF-8: {shader}", file=sys.stderr)
        return 1

    newline = "\r\n" if b"\r\n" in raw else "\n"
    lines = text.splitlines(True)

    if any("aRTShadowMask" in line for line in lines):
        print(f"already patched: {shader}")
        return 0

    sampler_block = [
        "//Ray traced shadow mask (mutually exclusive with UseShadowMap)" + newline,
        "@ifdef UseRTShadow" + newline,
        "\tuniform sampler2DRect aRTShadowMask;" + newline,
        "\t@define sampler_aRTShadowMask 6" + newline,
        "@endif" + newline,
        newline,
    ]

    attenuation_block = [
        "\t//////////////////////" + newline,
        "\t//Ray traced shadow mask" + newline,
        "\t@ifdef UseRTShadow" + newline,
        "\t\tfAttenuatuion *= texture2DRect(aRTShadowMask, vMapCoords).x;" + newline,
        "\t@endif" + newline,
        "\t" + newline,
    ]

    # Insert the sampler declaration after the shadow-map declarations and
    # before the first separator that precedes main().
    sampler_index = None
    shadow_decl = next((i for i, line in enumerate(lines) if line.strip() == "//Shadow map"), None)
    if shadow_decl is not None:
        for i in range(shadow_decl + 1, len(lines)):
            if lines[i].strip() == "//--------------------------------------------------------------":
                sampler_index = i
                break
    if sampler_index is None:
        print("error: could not find the shadow sampler insertion point", file=sys.stderr)
        return 1

    # Apply the mask immediately before the separator of the final-color
    # section, matching the manually validated shader patch.
    final_color_index = next((i for i, line in enumerate(lines) if line.strip() == "//Final color"), None)
    if final_color_index is None:
        print("error: could not find the final-color insertion point", file=sys.stderr)
        return 1
    attenuation_index = final_color_index
    while attenuation_index > 0 and lines[attenuation_index - 1].strip() == "":
        attenuation_index -= 1
    if attenuation_index > 0 and lines[attenuation_index - 1].strip() == "/////////////////////////////////":
        attenuation_index -= 1

    backup = shader.with_name(shader.name + ".before_rtshadow")
    if not backup.exists():
        shutil.copy2(shader, backup)

    lines[sampler_index:sampler_index] = sampler_block
    # The sampler insertion shifts every later line by len(sampler_block).
    attenuation_index += len(sampler_block)
    lines[attenuation_index:attenuation_index] = attenuation_block

    shader.write_bytes("".join(lines).encode("utf-8"))
    print(f"patched: {shader}")
    print(f"backup:  {backup}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
