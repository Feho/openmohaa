## Project Overview

OpenMoHAA is an open-source preservation project for Medal of Honor: Allied Assault (including Spearhead and Breakthrough expansions). The codebase is built on top of ioquake3 and the F.A.K.K SDK, providing full compatibility with the original game while adding modern features like bots, improved networking, and cross-platform support.

## Build System

### Building the Project

OpenMoHAA uses CMake as its build system. New `.cpp`/`.h` files added to `code/fgame/` or `code/cgame/` are automatically picked up via `GLOB_RECURSE` in `cmake/basegame.cmake` — no manual `CMakeLists.txt` edits needed.

**Important:** GLOB_RECURSE is evaluated at configure time. After adding new source files, run `cmake ..` from `.cmake/` before building or the new files will be silently ignored.

The conventional build directory is `.cmake/` (gitignored). The project uses the Ninja generator. Basic build commands:

```bash
# First-time setup
mkdir .cmake && cd .cmake
cmake -G Ninja ../

# Subsequent builds (from .cmake/)
ninja
cmake --install .
```

### Just Recipes (Preferred)

The repository-root `justfile` provides quiet, repeatable commands for development and runtime checks. Agents should run `just --list` to discover the current recipes and prefer them over raw CMake/Ninja commands so compiler output stays in `build.log` instead of consuming session context.

Common recipes:

```bash
just doctor             # Verify required tools and the MOHAA asset path
just configure          # Create or refresh the Ninja build
just game               # Quietly build the server game module
just game-refresh       # Refresh CMake source globs, then build game
just deploy             # Build and atomically publish game.so without restarting production
just check              # Build game, run CTest, and check patch whitespace
just bots               # Guarded bot-controller build
just check-bots         # Guarded bot build plus tests and whitespace checks
just server-build       # Quietly build the dedicated server
just server             # Run with full MOHAA assets and an isolated writable home
just server-clean       # Run against an isolated original Pak0-Pak5 fixture
just build <target>     # Quietly build another Ninja target
just build-log          # Show the tail of the most recent quiet build log
```

Both server recipes refuse to use the production `~/.openmohaa` home. Formatting is available through `just format <files...>` and `just format-check <files...>`. Operational recipes from `~/MOHAA/justfile` can be invoked with `just mohaa <recipe>`. Run a raw build command only when explicitly debugging compiler output or when a recipe cannot cover the task.

`just deploy` refreshes the build, builds `game.so`, stages it as `game.so.new` in `MOHAA_DIR` (default `~/MOHAA`), verifies the staged copy, and atomically renames it to `game.so`. It does not deploy `omohaaded` or restart the production server; the new module is loaded on the next game-module reload.

For bot-controller changes under `code/fgame/playerbot*`, use the guarded recipe:

```bash
just bots
```

This recipe invokes `misc/check-bot-build.sh`, which checks the bot movement side-effect allowlist and builds `game` with compiler output redirected to `build.log`. Do not run raw `ninja -C .cmake game` for bot-controller work unless explicitly debugging build output or the user asks for the raw command.

### Build Options

Key CMake options:
- `-DCMAKE_BUILD_TYPE=Debug` - Build debug binaries (adds `-dbg` suffix)
- `-DCMAKE_INSTALL_PREFIX=/path/to/mohaa` - Set installation directory
- `-DBUILD_CLIENT=OFF` - Build only dedicated server binaries
- `-DTARGET_LOCAL_SYSTEM=1` - Remove architecture suffix from binaries
- `-DUSE_SYSTEM_LIBS=1` - Use system libraries instead of embedded ones
- `-DNO_MODERN_DMA=1` - Use basic DMA sound (not recommended)

### Platform-Specific Requirements

**Linux:**
```bash
# One-line install for dependencies
sudo apt-get install -y cmake ninja-build clang lld flex bison libsdl2-dev libopenal-dev libcurl4-openssl-dev
```

**Windows:**
- Visual Studio 2019 or 2022
- Flex/Bison from https://github.com/lexxmark/winflexbison/releases/latest
- Append `-DFLEX_EXECUTABLE=path/to/win_flex.exe -DBISON_EXECUTABLE=path/to/win_bison.exe -DOPENAL_INCLUDE_DIR="path/to/oal/include" -DOPENAL_LIBRARY="path/to/oal"` to CMake command

## Testing

### Running Tests

The project uses CTest (enabled via `include(CTest)` in CMakeLists.txt).

```bash
cd .cmake
ctest
```

### Script Testing

Test scripts manually:
1. Start the game and enable cheats in console:
   ```
   set cheats 1
   set thereisnomonkey 1
   ```
2. Load a map: `set g_gametype 2;devmap dm/mohdm6`
3. Execute test script: `testthread tests/test_script.scr`

### In-Game Debugging Commands

- `classevents <classname>` - List all events for a class
- `dumpclassevents` - Dump all class events
- `version` - Get full version string with build info
