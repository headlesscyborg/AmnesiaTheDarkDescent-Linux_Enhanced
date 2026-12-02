Amnesia: The Dark Descent — Linux/Vulkan Fork
=============================================

This is an **unofficial community fork** of the Amnesia: The Dark Descent
source code, focused on building and running the game on modern Linux
systems. It is not affiliated with or endorsed by Frictional Games.

Upstream: https://github.com/FrictionalGames/AmnesiaTheDarkDescent

The Vulkan and ray-tracing renderer is experimental. The original OpenGL
renderer is still present and can be selected instead.

What this fork changes
----------------------
- Adds a Vulkan renderer backend using dynamic rendering, runtime GLSL to
  SPIR-V compilation through shaderc, and SDL2 Vulkan integration.
- Adds optional Vulkan ray tracing support on capable drivers/GPUs:
  ray-traced ambient occlusion, point/spot-light shadow masks, and hybrid
  reflections.
- Adds graphics menu/configuration options for Vulkan and the individual
  ray-tracing effects.
- Keeps the OpenGL backend available as a fallback.
- Replaces the unavailable Autodesk FBX SDK with
  [ufbx](https://github.com/ufbx/ufbx), so the engine builds again.
- Uses system SDL2/OpenAL/ogg/vorbis libraries on Linux. The SDL2 version
  bundled by upstream is too old for `SDL_vulkan` and is no longer used.
- Updates the CMake build for current CMake/toolchains.
- Rebuilds the bundled Angelscript library and fixes imported-function ID
  masking plus script garbage collection behavior.
- Adds a configurable engine update rate, crash reporting improvements,
  `ShowScreenImage(...)` support, and assorted robustness fixes.

See `CHANGELOG.md` for a more detailed comparison with the original upstream
source release.

Building (Linux)
----------------
Requirements:

- CMake 3.10 or newer and a modern C++ compiler
- SDL2 development files (SDL 2.0.6 or newer, or a compatible SDL2 layer)
- OpenAL, libogg and libvorbis development files
- OpenGL/GLU development files
- Vulkan loader development files (`libvulkan`)
- shaderc shared library and development headers (`shaderc/shaderc.h`)

Most other third-party dependencies are vendored under `HPL2/dependencies/`.

```sh
cmake -S amnesia/src -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -- -j"$(nproc)"
```

The main output is:

```text
build/Amnesia.bin.x86_64
```

`USE_SYSTEM_LIBS` is mandatory on Linux because the bundled SDL2 is too old
for Vulkan. Passing `-DUSE_SYSTEM_LIBS=OFF` intentionally fails configure.

Running the build
-----------------
This repository contains only source code. To run the game you need the
original proprietary game data from a purchased copy of Amnesia: The Dark
Descent. The executable is intended as an overlay into an existing Linux
installation of the game.

The Vulkan build needs several runtime libraries that are not part of the
original game installation, including a Vulkan-capable SDL2, shaderc,
glslang, and SPIRV-Tools. A Vulkan loader can be bundled, but the actual GPU
Vulkan driver cannot; the target machine must already have a working Vulkan
driver.

Linux overlay package
---------------------
A redistributable overlay ZIP can be created after building:

```sh
packaging/linux/make_package.sh build dist/AmnesiaTDD-VulkanRT-linux-x86_64.zip
```

The script copies the executable and runtime libraries, sets relative runtime
library paths, strips the release executable by default, and adds a simple
installer. Set `STRIP_BINARY=0` before running it if you want to keep debug
symbols.

On the target machine, unpack the ZIP and run:

```sh
./install.sh "/path/to/Amnesia The Dark Descent"
```

For a standard Steam installation the path argument can usually be omitted.
The installer only copies files into the existing game directory and creates
a backup of replaced files; it does not install anything system-wide.

RT shadows require a small modification to the proprietary shader
`core/shaders/deferred_light_frag.glsl`. Because that file is part of the
game data, it is not included in the source tree or package. The installer
patches the existing file in the target installation with
`packaging/linux/patch_deferred_light_rtshadow.py`.

Configuration
-------------
Vulkan can be enabled in the graphics options or through the user
configuration:

```ini
UseVulkan="true"
RayTracing="true"
RTAmbientOcclusion="true"
RTShadows="true"
RTShadowsAllLights="false"
RTReflections="true"
RTQuality="1"
```

Ray tracing requires a Vulkan driver exposing ray query and acceleration
structure support. If initialization fails, the engine falls back to the
non-RT Vulkan path; the OpenGL path ignores the RT settings.

Known RT limitations
--------------------
- Reflections are hybrid/screen-space: they can only shade hits for which a
  visible scene color is available.
- Alpha-tested and translucent geometry is not represented in the ray-traced
  scene.
- Box lights do not get RT shadow masks.
- Spot-light RT shadows use an approximate point-source treatment.
- The feature is experimental and may have a substantial performance cost.

Renderer debugging environment variables
----------------------------------------
These are opt-in development features and are inactive by default:

- `HPL_VK_VALIDATION=1` — request the Vulkan validation layer.
- `HPL_VK_DUMP_FRAME=N`, `HPL_VK_DUMP_EVERY=N`, `HPL_VK_DUMP_PATH=path` —
  dump Vulkan frames to PPM files.
- `HPL_VK_DUMP_TEX=name` — dump matching textures.
- `HPL_VK_DUMP_SHADER_SRC=1` — dump translated shader sources.
- `HPL_RT_SHADOW_DEBUG=N` — RT shadow visualization modes.
- `HPL_RT_REFL_DEBUG=N` — RT reflection visualization modes.
- `HPL_RENDERER_LOG=1` — verbose deferred-renderer logging.
- `HPL_GL_DUMP_FRAME=N`, `HPL_GL_DUMP_EVERY=N`, `HPL_GL_DUMP_PATH=path` —
  equivalent OpenGL frame dumps.

License information
-------------------
All game and engine code is under the GNU General Public License version 3
or later — see `LICENSE`. Original code © 2009–2020 Frictional Games;
2026 modifications in this fork are released under the same license.

Bundled third-party code under `HPL2/dependencies/` keeps its own licenses,
notably:

- **OALWrapper** — see `HPL2/dependencies/OALWrapper/LICENSE`
- **ufbx** — MIT or Public Domain (`HPL2/dependencies/sources/ufbx/LICENSE`)
- **Angelscript** — zlib-style license, see the source headers
- **Vulkan headers** — see `HPL2/dependencies/include/vulkan/LICENSE.md`
- **fmod / Cg headers** — proprietary interface headers shipped by upstream
  for build compatibility only; they are not GPL

The proprietary Amnesia game data is not covered by the GPL, is not included,
and must be obtained by purchasing the game.
