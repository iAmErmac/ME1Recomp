# ME1Recomp

A static recompilation of **Mass Effect** (Xbox 360, title 4D5307E8) for Android (ARM64,
through the [XDroid360](https://github.com/udarmolota/XDroid360) launcher) and the PC. The
game's PowerPC code is translated to C++ with XenonRecomp and compiled for the host. The
runtime (kernel, XAM, audio, GPU front end) comes from
[SoDRecomp](https://github.com/udarmolota/SoDRecomp), which is based on
[DAORecomp](https://github.com/96dot/Dragon-Age-Origins-Recomp).

**This repository holds no game code or data.** The game is the player's own copy: the disc's
`default.xex` is recompiled on the player's machine, and the code XenonRecomp generates from it
is never committed. One exception: `android/profile/runtime_shaders` holds the 57 shaders the
game's Direct3D and Scaleform build at run time (64 KB, as the game's hook saved them on a phone).
No file on the disc holds them, and without them the launcher's first build of the shader library
leaves the menus without text until a first run and "Update game".

## Status

Early work.
- The PC build (Xenia's Direct3D 12 GPU) starts the game and reaches the title screen, the main
  menu and character creation.
- Android, with XDroid360's native (EDRAM-free) renderer, in a development build: the intro videos,
  the menus with their text and character creation render on a Galaxy S25 at the game's 30 fps.
  The game hooks are in `ME1Recomp/ME1Recomp/gpu/native_hooks.cpp`: the Direct3D draws and shader
  objects; the shaders Direct3D and Scaleform build at run time, saved to
  `userdata/runtime_shaders` for the shader library; 2x MSAA with predicated tiling turned off.
  The launcher's game profile (`android/profile`) is not in XDroid360 yet.
- The supported program is `default.xex` XEX 0.0.0.5 (media 572BA75D),
  SHA-256 `4beb582540010b25032e3a51e4ce84a6fb1a9f381adddd8b2def0dc5d6bf715d`. Another edition's
  `default.xex` is a different program and needs its own configuration.

## What is here

| Path | What |
|---|---|
| `ME1Recomp/` | the runtime: kernel, XAM, audio, the GPU front end, settings, the PC launcher |
| `android/` | the Android runtime and front end, and the game profile's recipe template (not adapted to Mass Effect yet) |
| `config/` | XenonRecomp's configuration: `ME1.toml` (helpers, setjmp/longjmp, function bounds, data in code) and `ME1_switch_tables.toml` |
| `scripts/` | `patch_xenonrecomp.py` (the XDroid360 games' shared recompiler patch), `patch_xenonrecomp_me1.py` (Mass Effect's extra instructions), the function and jump-table finders (`find_helpers.py`, `find_switches.py`, `fix_functions.py`, `ppc.py`), `run_game.py` |
| `tests/insn/` | unit checks for the XenonRecomp additions |
| `XenonRecomp/` | submodule: XenonRecomp at ddd128b |
| `ME1Recomp/thirdparty/SDL` | submodule: SDL 3.4.18 |

## Building on the PC

To build the pinned XenonRecomp host tool without game data, run this Windows-first command from
the checkout root:

```powershell
python -I scripts/build_host.py
```

It stages both pinned XenonRecomp patches and all patched build output under the ignored
`build/xenonrecomp/` tree, then configures and builds the `XenonRecomp` CMake target with
clang-cl, Ninja, and the local Visual Studio C++ SDK. It discovers clang-cl from `clang-cl` on
`PATH` or an installed Android NDK; set `ME1_HOST_CLANG_CL`, `ME1_HOST_NINJA`, or
`ME1_HOST_VSDEVCMD` to override discovery. Pass `--generator` only when using another local CMake
generator.

After extracting your supported copy of the game to a local directory, run the code generator.
Use the executable path printed by the build command. For the default Ninja build:

```powershell
python -I scripts/recompile_game.py --game-dir ../game `
    --recompiler build/xenonrecomp/cmake/XenonRecomp/XenonRecomp.exe `
    --context build/xenonrecomp/source/XenonUtils/ppc_context.h
```

The generator checks `default.xex` against the supported SHA-256 and writes to a new ignored
`build/ppc` directory. Set `--output` to generate into a different directory.

Pass that output as `ME1_PPC_DIR` when configuring the Android native build. To build the Windows
development executable, configure `ME1Recomp/` with CMake and Ninja using
`ME1Recomp/cmake/clang-cl-xwin.cmake` (`ME1_LLVM_BIN`, `ME1_WINSYSROOT`). Set
`XDROID360_ROOT` to a checkout with its `recomp` submodule (Xenia and its third-party sources).
Then run `ME1Recomp.exe <game folder> --play`.

## Standalone Android APK

With the generated PPC files, pinned XDroid360 build dependencies and a local Android NDK,
run `scripts/build_android.ps1` from PowerShell. The script cross-compiles the native game and
SDL libraries for arm64-v8a and packages them with the Gradle project in `android/standalone`.
Use `Get-Help ./scripts/build_android.ps1 -Full` for the build options. The default debug APK is
`android/standalone/app/build/outputs/apk/debug/app-debug.apk`.

Place `default.xex`, `Layer0/` and `Layer1/` directly in `/sdcard/MassEffect1/`. Use the pinned
XDroid360 shader translator, built for Windows by `android/tools/shaderlib`, to prepare the
native shader library at `userdata/nfsmw_shaders.nfsp` in that folder. The app asks for storage
access before launching the game and stores saves, configuration and logs under `userdata/`.
Pass `-ShaderLibrary <path-to-nfsmw_shaders.nfsp>` to build a private APK that installs the library
on its first launch if the destination file is missing. The standalone activity uses the
XDroid360 touch controller overlay.

On first launch, the app creates `/sdcard/MassEffect1/commandline.txt` if it is missing.
Keep `me1` as the first token. On the supported disc build, use `-skipintro` to skip
the startup logos and `-loadgame <package>` to load a specific save. For example:

```text
me1 -skipintro -loadgame John00_01
```

Use the save's folder name under `userdata/content/4D5307E8/00000001/`. Remove the
options to launch normally.

Add `-package-lzo native` to try faster package decompression on the supported Android
disc build. The game uses its original decoder for blocks outside the native decoder's
supported path. Remove the option to use the original decoder for every block.

Add `-internal-res 960x544` to render the scene at a lower internal resolution on the
standalone Android disc build. Remove the option and restart to return to 1280×720.
Regenerate the PPC sources after updating `config/ME1.toml` to include the scene hooks.

Use `-showfps` or `-showfps 1` for the compact game swap counter, or `-showfps 2` to
also show the current Android panel refresh. The counter measures game swap submissions,
not physical scanout, so use the panel field and device tools when checking presentation.

Add `-developer 1` to write developer diagnostics to `userdata/me1.log`. They are
off by default. Remove the option or use `-developer 0` to disable them on the next
launch. Exhaustive guest kernel import tracing uses the separate `ME1_TRACE` and
`ME1_TRACE_AFTER` process environment settings.

On the supported Android disc build, use `-developer 1 -profile-gameplay` to log
inclusive guest CPU and wall time every 600 ticks in `userdata/me1.log`. The report
includes tick wall p50/p95/p99 and counts over 16.67 and 33.33 ms. These measure
game tick duration, not GPU time or displayed frame intervals.

Use `-developer 1 -profile-components` for the same report plus skeletal mesh,
animation node, pose and light environment timings. This samples every 17th tick
within each report window. The two stale groups split skeletal time for meshes
last rendered at least a second ago by whether the engine requires offscreen
pose updates. Nested scopes overlap and timing adds overhead.
Remove the profiling options for throughput comparisons.

## Licence

GPL-3.0 (`LICENSE`). The runtime code from DAORecomp and SoDRecomp keeps its MIT notice, and
third-party parts keep their own licences: see `NOTICE.md`.
