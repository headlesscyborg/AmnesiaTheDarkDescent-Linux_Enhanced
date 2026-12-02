Amnesia: The Dark Descent - unofficial Linux Vulkan/RT build
=============================================================

This package is an overlay for an existing Linux installation of
Amnesia: The Dark Descent. It does NOT contain the proprietary game data.
You must own and install the original game first.

Contents
--------
- Amnesia.bin.x86_64                  replacement game executable
- lib64/                              required runtime libraries
- install.sh                          simple overlay installer
- patch_deferred_light_rtshadow.py    patches the existing game shader for RT shadows
- CHANGELOG.md                        differences from the original source release
- licenses/                           GPL and third-party license notices

Requirements
------------
- 64-bit Linux
- a working Vulkan driver for your GPU
- for ray tracing: a GPU/driver with Vulkan ray query and acceleration
  structure support
- a sufficiently recent glibc. The exact highest GLIBC symbol referenced by
  this build is listed in BUILD-INFO.txt; older distributions may not run it.
- python3 (used only by the installer to patch the existing shader)
- X11 client libraries. They are normally present on desktop/Steam Linux
  systems, including Wayland systems with XWayland support.

The Vulkan driver itself cannot be bundled. On NVIDIA install the proprietary
driver or a current Vulkan-capable open driver; on AMD/Intel install the
distribution's Vulkan driver package.

Installation
------------
For a standard Steam installation, extracting this package and running:

    ./install.sh

should be enough. If the game is installed somewhere else, pass its path:

    ./install.sh "/path/to/Amnesia The Dark Descent"

The installer:
1. backs up the replaced executable, shader, and libraries,
2. copies Amnesia.bin.x86_64 and lib64/ into the game directory,
3. patches the existing core/shaders/deferred_light_frag.glsl in place.

Manual installation is also possible: copy Amnesia.bin.x86_64 and the
contents of lib64/ into the game directory, then run:

    python3 patch_deferred_light_rtshadow.py "/path/to/Amnesia The Dark Descent"

Use
---
Start the game normally. Enable Vulkan in the graphics options. Ray tracing
AO, shadows, and reflections can then be enabled in the Ray Tracing options
page. RT shadows require the shader patch installed by the installer.

Troubleshooting
---------------
- If the game does not start, run it from a terminal and check the error.
- Verify that Vulkan works on the system, for example with `vulkaninfo`.
- If ray tracing is unavailable or unstable, disable RayTracing or the
  individual RT effects in the options menu.
- The installer-created backup directory is named
  `vulkan_rt_backup_YYYYMMDD_HHMMSS` inside the game directory.

License and source code
-----------------------
The game executable in this overlay is built from the GPL-licensed Amnesia
engine source code. The GPL text and third-party runtime notices are in the
licenses/ directory. If this ZIP is distributed through a source-code hosting
release page, the corresponding source is the repository associated with that
release. The proprietary Amnesia game data remains excluded.
