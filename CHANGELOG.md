# Changelog

This file summarizes the notable differences between this unofficial
Linux/Vulkan fork and the original Frictional Games source release
(`FrictionalGames/AmnesiaTheDarkDescent`). It is not a complete commit list.

## Unreleased — Vulkan and ray-tracing update

### Renderer and graphics

- Added an experimental Vulkan renderer backend while keeping the original
  OpenGL renderer available as a fallback.
- Added SDL2/Vulkan window and surface integration and Vulkan implementations
  for textures, framebuffers, vertex buffers, GPU programs and occlusion
  queries.
- Added runtime translation of the engine's legacy GLSL shaders to SPIR-V
  through shaderc, including the OpenGL-to-Vulkan depth-domain conversion.
- Added optional hardware ray tracing on Vulkan drivers/GPUs exposing ray
  query and acceleration-structure support:
  - ray-traced ambient occlusion,
  - ray-traced shadow masks for point and spot lights,
  - optional shadows for all visible point lights,
  - hybrid/screen-space reflections.
- Added low/medium/high ray-tracing quality modes. Current ray counts are:
  - ambient occlusion: 4/8/16 rays,
  - shadows: 1/2/4 rays,
  - reflections: 1/2/4 rays.
- Added ray-tracing scene collection with per-instance masks so objects that
  do not cast shadows are still visible to AO/reflection rays but do not block
  shadow rays.
- Added a graphics API selector and a separate Ray Tracing options page with
  effect, quality and status controls.
- Added persistent configuration keys: `UseVulkan`, `RayTracing`,
  `RTAmbientOcclusion`, `RTShadows`, `RTShadowsAllLights`, `RTReflections`
  and `RTQuality`.
- Added a depth-only GPU program path for occlusion-query rendering.
- Depth-culled deferred light-volume passes now use polygon offset to reduce
  depth artifacts.
- OpenGL immediate-mode batch arrays now grow dynamically instead of relying
  on the original unimplemented “make array larger” branches.
- Added opt-in renderer debugging environment variables for validation,
  renderer logging and frame/texture/shader dumps. They are inactive by
  default.

### Vulkan correctness and performance fixes

- Fixed transient staging-buffer lifetime ordering for large vertex/texture
  uploads; this avoids invalidating a staging buffer before its copy command
  is recorded.
- Reworked mid-frame Vulkan submissions to use a ring of command buffers and
  fences instead of repeatedly waiting on a single spare slot.
- Fixed swapchain/readback transfer usage so transfer-source usage is only
  requested when supported.
- Fixed lazy RT texture/framebuffer recreation when renderer data is
  destroyed and reloaded, for example during a graphics-data reload.
- Added a cheaper affine matrix inverse used by the Vulkan fixed-function
  matrix path.

### Engine and scripting

- Added configurable engine `UpdateRate`, clamped to 15–1000 Hz.
- Fixed Angelscript imported-function ID handling so imported bits are masked
  with `FUNC_IMPORTED` rather than a hard-coded 16-bit mask.
- Added periodic Angelscript garbage collection around repeated dynamic script
  execution so temporary function IDs can be recycled.
- Rebuilt the bundled Angelscript library from the patched sources and removed
  the separate ad-hoc `libangelscript_patched.a` binary.

### Custom stories and Workshop

- Fixed detection of full-conversion Workshop items whose start map is only
  defined through the conversion init config or resolved through resource
  directories, matching the Amnesia 1.5 custom-story menu behavior.
- Fixed reading `ShowLocalCustomStoriesOnly` from the documented `Variables`
  section of `main_init.cfg`.

### Build system

- Raised the CMake minimum to 3.10 in the affected projects for compatibility
  with current CMake versions.
- Made system SDL2/OpenAL mandatory for this Linux Vulkan fork; the bundled
  SDL2 is too old for Vulkan integration.
- Added compatibility handling for system SDL2/OpenAL header layouts.
- Added Vulkan loader and shaderc discovery to the build.
- Vendored the required Khronos Vulkan headers under
  `HPL2/dependencies/include/vulkan/` and `vk_video/`.
- Corrected the custom `FindVorbis` and `FindVorbisFile` package names.
- Changed the build-ID script so it no longer rewrites the tracked constant
  header on every build.

### Linux overlay packaging

- Added `packaging/linux/make_package.sh`, which creates a redistributable
  Linux x86-64 overlay ZIP containing the replacement executable, required
  runtime libraries, license notices and an installer.
- Added `install.sh`, a small overlay installer which backs up replaced files,
  copies the executable/libraries into an existing licensed game installation
  and runs the shader patcher.
- Added an idempotent patcher for the existing proprietary
  `core/shaders/deferred_light_frag.glsl`; the shader itself is not included in
  the repository or package.
- Added package documentation and third-party runtime notices.

### Known Vulkan/RT limitations

- Vulkan/RT is experimental and can have a substantial performance cost.
- Reflections are hybrid/screen-space and can only shade hits for which a
  visible scene color is available.
- Alpha-tested and translucent geometry is not represented in the ray-traced
  scene.
- Box lights do not get RT shadow masks.
- Spot-light RT shadows use an approximate point-source treatment.
- The generated ZIP depends on the glibc version of the build host; see
  `BUILD-INFO.txt` in the package.

## cf9454c — Port to modern Linux toolchains

These changes were already present in the fork before the Vulkan/RT update:

- Replaced the unavailable Autodesk FBX SDK with ufbx and rewrote the FBX mesh
  loader accordingly.
- Added a `USE_SYSTEM_LIBS` CMake option for linking system SDL2, OpenAL and
  codec libraries.
- Hardened the legacy codebase for modern compilers with compatibility flags
  such as `-fpermissive`, `-fno-strict-aliasing`, `-fwrapv` and `-no-pie`.
- Added a Linux crash handler producing crash reports with backtraces.
- Added `ShowScreenImage(...)` script support and the Lux screen-image handler
  for custom stories.
- Added assorted logging and robustness fixes needed by the modern Linux port.
- Unpacked the vendored HPL2 dependencies in place of the original
  `dependencies.zip` archive.
