Amnesia: The Dark Descent — Linux Fork
=======================================

This is an **unofficial community fork** of the Amnesia: The Dark Descent
source code, focused on building and running the game on modern Linux
systems. It is not affiliated with or endorsed by Frictional Games.

Upstream: https://github.com/FrictionalGames/AmnesiaTheDarkDescent

What this fork changes
----------------------
- Replaces the unavailable Autodesk FBX SDK with
  [ufbx](https://github.com/ufbx/ufbx) (`MeshLoaderFBX` was rewritten
  against `ufbx.c`/`ufbx.h`), so the engine actually builds again.
- New `USE_SYSTEM_LIBS` CMake option to link against system
  SDL2/OpenAL/vorbis/ogg instead of the bundled prebuilt libraries.
- Compiler flags for building 2008-era code with modern GCC/Clang:
  `-fpermissive`, `-fno-strict-aliasing`, `-fwrapv` and `-no-pie`
  (the bundled static libs are not PIC).
- New `CrashHandler` that reports crashes with context and a backtrace
  instead of dying silently.
- New script function `ShowScreenImage(...)` plus `LuxScreenImageHandler`,
  allowing custom stories to display images on screen.
- Assorted logging and robustness fixes across engine and game code.
- `HPL2/dependencies/` is vendored unpacked in the tree (upstream ships it
  as `dependencies.zip`), including a rebuilt `libangelscript` compiled
  from the bundled angelscript sources for modern toolchains.

Building (Linux)
----------------
Third-party dependencies are vendored under `HPL2/dependencies/`.

```sh
cd amnesia/src
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

To link against system libraries instead of the bundled ones:

```sh
cmake .. -DUSE_SYSTEM_LIBS=ON
```

License information
-------------------
All game and engine code is under the GNU General Public License version 3
or later — see `LICENSE`. Original code © 2009–2020 Frictional Games;
2026 modifications in this fork are marked in the file headers and released
under the same license.

Bundled third-party code under `HPL2/dependencies/` keeps its own licenses,
notably:

- **OALWrapper** — see `HPL2/dependencies/OALWrapper/LICENSE`
- **ufbx** — MIT or Public Domain (`HPL2/dependencies/sources/ufbx/LICENSE`)
- **Angelscript** — zlib-style license, see the source headers
- **fmod / Cg headers** — proprietary interface headers shipped by upstream
  for build compatibility only; they are not GPL

Note
----
This repository contains only source code. To run the game you need the
original game data, which is not covered by the GPL and must be obtained
by purchasing Amnesia: The Dark Descent.
