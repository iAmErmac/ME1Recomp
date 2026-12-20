# ME1Recomp's runtime for ARM64 Android: the kernel (threads, objects, memory, VFS, XAM),
# the XMA audio decoder, Xenia's Vulkan GPU (xenia-vulkan/), the null command processor,
# the game's hooks, menu patches, settings and the generated game code, as one static
# library (daodroid-runtime) with two front ends:
#   daodroid_headless  a command-line executable for adb: no window, no SDL (phases 3-4)
#   libdaodroid.so     the app's game library (android/app/src/main/cpp, phase 5)
# See docs/PHASE3_runbook.md, PHASE4_runbook.md and PHASE5_runbook.md.
#
#   cmake -G Ninja -S android/runtime -B build/runtime \
#     -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
#     -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DCMAKE_BUILD_TYPE=Release
cmake_minimum_required(VERSION 3.22)
project(Me1DroidRuntime C CXX ASM)

if (NOT ANDROID)
    message(FATAL_ERROR "This target is for the Android NDK toolchain.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# (SoD) sod360's layout: ME1Recomp/ is the runtime (RECOMP), ppc/ the generated code,
# XenonRecomp/ the patched recompiler checkout; xenia-canary's third_party is read from the
# DAO checkout (never written), as for xenia-vulkan.
set(ME1_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
get_filename_component(ME1_ROOT ${ME1_ROOT} ABSOLUTE)
set(RECOMP ${ME1_ROOT}/ME1Recomp)
set(ME1_SRC ${RECOMP}/ME1Recomp)
# XDROID360_PROFILE_BUILD (the same option in both games' runtimes): build only what the game
# profile ships (the runtime, its dependencies, the front end), with no generated game code.
# The runtime then compiles against android/profile/inputs: the two headers XenonRecomp
# generates that it includes (ppc_config.h: the image's addresses and sizes; ppc_context.h:
# the template plus three lines), committed so that CI needs no game. scripts/make_profile.sh
# builds this way; the phone links the generated code in.
option(XDROID360_PROFILE_BUILD "Build only the game profile's libraries (no generated game code)" OFF)
if (XDROID360_PROFILE_BUILD)
    set(ME1_PPC_DIR ${ME1_ROOT}/android/profile/inputs)
else()
    # The generated code: ../ppc next to this checkout (config/ME1.toml writes it there).
    set(ME1_PPC_DIR ${ME1_ROOT}/../ppc CACHE PATH "XenonRecomp output directory")
endif()
set(XENON_ROOT ${ME1_ROOT}/XenonRecomp)
set(XENON_TP ${XENON_ROOT}/thirdparty)
include(${ME1_ROOT}/cmake/XDroid360Root.cmake)
set(ME1_XENIA_CANARY "${XDROID360_ROOT}/recomp/tools/xenia-canary" CACHE PATH "xenia-canary checkout (third_party)")
set(XE_TP ${ME1_XENIA_CANARY}/third_party)

# ---------------------------------------------------------------- generated game code

if (NOT XDROID360_PROFILE_BUILD)
    add_subdirectory(${ME1_ROOT}/android/ppc ${CMAKE_BINARY_DIR}/ppc)
endif()

# ---------------------------------------------------------------- Xenia (Vulkan GPU)

# (SoD) The Xenia shared with DAO: DAO's xenia-vulkan, on DAORecomp's vendored Xenia, used
# read-only from the DAO checkout (the shared plan's A5-xv).
set(ME1_SHARED_XENIA_VULKAN "${XDROID360_ROOT}/xenia-vulkan" CACHE PATH "DAO's xenia-vulkan (read-only)")
get_filename_component(ME1_SHARED_XENIA ${ME1_SHARED_XENIA_VULKAN}/../recomp/xenia ABSOLUTE)
add_subdirectory(${ME1_SHARED_XENIA_VULKAN} ${CMAKE_BINARY_DIR}/xenia-vulkan)

# The pinned presenter checks the cached format but never records it, so every
# unrotated frame destroys and recompiles its final pipeline. Keep XDroid360
# read-only. Remove this overlay once the pinned presenter records the format.
function(me1_cache_presenter_format)
    set(source "${ME1_SHARED_XENIA_VULKAN}/src/xenia/ui/vulkan/vulkan_presenter.cc")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" presenter)
    if(presenter MATCHES "swapchain_effect_pipeline[.]swapchain_format[ \t\n]*=[^=]")
        return()
    endif()
    set(anchor "swapchain_effect, paint_context_.swapchain_render_pass);")
    string(FIND "${presenter}" "${anchor}" index)
    get_target_property(sources xenia-ui-vulkan SOURCES)
    if(index EQUAL -1 OR NOT source IN_LIST sources)
        message(FATAL_ERROR "Unexpected XDroid360 Vulkan presenter. Review the swapchain format fix.")
    endif()
    string(REPLACE "${anchor}" "${anchor}
          if (swapchain_effect_pipeline.swapchain_pipeline != VK_NULL_HANDLE) {
            swapchain_effect_pipeline.swapchain_format =
                paint_context_.swapchain_render_pass_format;
          }" presenter "${presenter}")
    set(overlay "${CMAKE_CURRENT_BINARY_DIR}/vulkan_presenter.cc")
    file(CONFIGURE OUTPUT "${overlay}" CONTENT "${presenter}" @ONLY)
    list(REMOVE_ITEM sources "${source}")
    set_property(TARGET xenia-ui-vulkan PROPERTY SOURCES ${sources} "${overlay}")
endfunction()
me1_cache_presenter_format()

# ---------------------------------------------------------------- the native renderer

# (SoD) XDroid360's EDRAM-free renderer from nfsmw-android (native-renderer/NOTICE.md), next to
# Xenia's GPU emulation, read-only from the XDroid360 checkout like xenia-vulkan; config.toml
# [xenia] dao_gpu_renderer picks one at startup (native_host.h).
set(XDROID360_SOURCE_ROOT ${XDROID360_ROOT})
set(XDROID360_DEPS_ROOT ${XDROID360_ROOT})
set(XDROID360_GEN_DIR ${CMAKE_BINARY_DIR}/xenia-vulkan/gen)
add_subdirectory(${XDROID360_ROOT}/native-renderer ${CMAKE_BINARY_DIR}/native-renderer)
add_dependencies(native-renderer xenia-spirv-shaders)

# The reduced scene resolves to the corner of the full guest front buffer.
# Sample in source texels for that crop. Keep the pinned renderer checkout read-only.
set(_native_targets "${XDROID360_ROOT}/native-renderer/src/nfsmw_nativo_destinos.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_native_targets}")
file(READ "${_native_targets}" _targets_source)
set(_output_uv [=[    struct {
      int32_t desplazamiento[2];
      float inverso[2];
    } bilineal = {{0, 0}, {1.0f / float(ancho), 1.0f / float(alto)}};]=])
string(FIND "${_targets_source}" "${_output_uv}" _output_uv_offset)
if (_output_uv_offset EQUAL -1)
    message(FATAL_ERROR "The native renderer's front-buffer sampling contract has changed.")
endif()
set(_cropped_output_uv [=[    const bool recortar = me1::gpu::LowSceneResolutionEnabled() && ancho < origen.ancho && alto < origen.alto;
    struct {
      int32_t desplazamiento[2];
      float inverso[2];
    } bilineal = {{0, 0}, {1.0f / float(recortar ? origen.ancho : ancho), 1.0f / float(recortar ? origen.alto : alto)}};]=])
string(REPLACE "${_output_uv}" "${_cropped_output_uv}" _targets_source "${_targets_source}")
set(_cropped_targets "${CMAKE_CURRENT_BINARY_DIR}/nfsmw_nativo_destinos.cpp")
file(GENERATE OUTPUT "${_cropped_targets}" CONTENT "#include \"gpu/scene_resolution.h\"\n${_targets_source}")
get_target_property(_native_sources native-renderer SOURCES)
list(REMOVE_ITEM _native_sources src/nfsmw_nativo_destinos.cpp)
set_property(TARGET native-renderer PROPERTY SOURCES ${_native_sources} "${_cropped_targets}")
target_include_directories(native-renderer PRIVATE "${ME1_SRC}")

# ---------------------------------------------------------------- XenonUtils (XEX loading)

add_library(XenonUtils STATIC
    ${XENON_ROOT}/XenonUtils/xex.cpp
    ${XENON_ROOT}/XenonUtils/image.cpp
    ${XENON_ROOT}/XenonUtils/xex_patcher.cpp
    ${XENON_ROOT}/XenonUtils/memory_mapped_file.cpp
    ${XENON_TP}/libmspack/libmspack/mspack/lzxd.c
    ${XENON_TP}/tiny-AES-c/aes.c)
target_include_directories(XenonUtils
    PUBLIC ${XENON_ROOT}/XenonUtils ${XENON_TP}/simde
    PRIVATE ${XENON_TP}/libmspack/libmspack/mspack ${XENON_TP}/tiny-AES-c ${XENON_TP}/TinySHA1)
target_compile_options(XenonUtils PRIVATE -w)

# ---------------------------------------------------------------- FFmpeg subset (XMA)

set(XE_TARGET_X86_64 FALSE)
set(XE_TARGET_AARCH64 TRUE)
# The NEON files (ffmpeg-xenia/config.h declares them external for aarch64), assembled by
# clang; xenia-canary's third_party CMake defines this helper, ffmpeg.cmake only calls it.
set(XE_HAS_GAS_ASM TRUE)
function(xe_add_gas_sources target)
    set_source_files_properties(${ARGN} PROPERTIES LANGUAGE ASM)
    target_sources(${target} PRIVATE ${ARGN})
endfunction()
include(${ME1_SHARED_XENIA}/ffmpeg.cmake)
target_sources(libavutil PRIVATE ${XE_TP}/FFmpeg/libavutil/lzo.c)

# ---------------------------------------------------------------- the runtime

# The build descriptor the runtime reads the image layout and function table from
# (ME1RecompLib/build_info.cpp, compiled per generated library as ME1Recomp does). In a
# profile build the phone compiles it (the recipe's build-info step).
if (NOT XDROID360_PROFILE_BUILD)
    add_library(daobuildinfo STATIC ${CMAKE_CURRENT_SOURCE_DIR}/build_info_android.cpp)
    target_include_directories(daobuildinfo PRIVATE ${ME1_PPC_DIR} ${RECOMP}/ME1RecompLib ${XENON_TP}/simde)
    target_compile_definitions(daobuildinfo PRIVATE ME1_BUILD_INFO=Me1BuildDisc ME1_BUILD_MAPPINGS=PPCFuncMappings)
endif()

# Everything both front ends share. Not here: input/input.cpp and apu/audio_output.cpp
# (SDL3: real in the app, a shim in the headless build), the UI overlays (ImGui over the
# game: keyboard, notices, photo mode, cheats; not ported yet, stubbed by each front end).
add_library(daodroid-runtime STATIC
    ${ME1_SRC}/kernel/game_build.cpp
    ${ME1_SRC}/kernel/import_stubs.cpp
    ${ME1_SRC}/kernel/memory.cpp
    ${ME1_SRC}/kernel/module.cpp
    ${ME1_SRC}/kernel/objects.cpp
    ${ME1_SRC}/kernel/thread.cpp
    ${ME1_SRC}/kernel/title_update.cpp
    ${ME1_SRC}/kernel/vfs.cpp
    ${ME1_SRC}/kernel/xam.cpp
    ${ME1_SRC}/kernel/xboxkrnl_io.cpp
    ${ME1_SRC}/kernel/xboxkrnl_memory.cpp
    ${ME1_SRC}/kernel/xboxkrnl_rtl.cpp
    ${ME1_SRC}/kernel/xboxkrnl_threading.cpp
    ${ME1_SRC}/kernel/xnet.cpp
    ${ME1_SRC}/kernel/xboxkrnl_dpc.cpp
    ${ME1_SRC}/kernel/game_log.cpp
    ${ME1_SRC}/kernel/text_db.cpp
    ${ME1_SRC}/apu/audio.cpp
    ${ME1_SRC}/apu/xma_decoder.cpp
    ${ME1_SRC}/apu/xma_trace.cpp
    ${ME1_SRC}/gpu/command_processor.cpp
    ${ME1_SRC}/gpu/video.cpp
    ${ME1_SRC}/gpu/scene_resolution.cpp
    ${ME1_SRC}/gpu/camera_fov.cpp
    ${ME1_SRC}/gpu/xenia_memory.cpp
    ${ME1_SRC}/content/installed.cpp
    ${ME1_SRC}/content/save_backups.cpp
    ${ME1_SRC}/ui/erf.cpp
    ${ME1_SRC}/ui/menu_movies.cpp
    ${ME1_SRC}/settings.cpp
    ${ME1_SRC}/files.cpp
    ${ME1_SRC}/log.cpp
    ${ME1_SRC}/hash.cpp
    ${ME1_SRC}/program.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/profiler.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/xenia_host_vulkan.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/native_host.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/pipeline_seed.cpp
    ${ME1_SRC}/gpu/native_hooks.cpp)
target_include_directories(daodroid-runtime PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${ME1_SRC}
    ${ME1_PPC_DIR}
    ${RECOMP}/ME1RecompLib
    ${ME1_SHARED_XENIA}/src
    ${XE_TP}/fmt/include
    ${XE_TP}/tomlplusplus/include
    ${XE_TP}/ffmpeg-xenia
    ${XE_TP}/FFmpeg
    ${XENON_TP}/TinySHA1)
target_compile_definitions(daodroid-runtime PUBLIC FMT_HEADER_ONLY=1)
# The runtime's own sources (ME1Recomp/) are built with these; the generated code and
# Xenia have their own.
set(ME1_RUNTIME_OPTIONS
    -fexceptions -frtti
    -fno-strict-aliasing
    -ffp-contract=off
    -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function)
target_compile_options(daodroid-runtime PRIVATE ${ME1_RUNTIME_OPTIONS})
if (XDROID360_PROFILE_BUILD)
    target_link_libraries(daodroid-runtime PUBLIC XenonUtils dao-xenia-vulkan native-renderer libavcodec libavutil log)
else()
    target_link_libraries(daodroid-runtime PUBLIC daobuildinfo daoppc XenonUtils dao-xenia-vulkan native-renderer libavcodec libavutil log)
endif()
# The native renderer is linked: the game's D3D hooks into it (gpu/native_hooks.cpp, under
# XDROID360_NATIVE_RENDERER) are compiled, and they and native_host.cpp see the renderer's
# headers (its compat layer first), as in DAO's runtime.
target_compile_definitions(daodroid-runtime PRIVATE XDROID360_NATIVE_RENDERER=1)
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/native_host.cpp ${ME1_SRC}/gpu/native_hooks.cpp
    PROPERTIES INCLUDE_DIRECTORIES "${XDROID360_ROOT}/native-renderer/compat;${XDROID360_ROOT}/native-renderer/src")
# The pipeline prewarm list recorded on a phone (pipeline_seed.cpp), built into the library. Without
# the file the runtime seeds nothing.
set(ME1_PIPELINE_SEED ${CMAKE_CURRENT_SOURCE_DIR}/pipeline_seed/me1_pipelines_seed.bin)
if (EXISTS ${ME1_PIPELINE_SEED})
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/pipeline_seed.cpp PROPERTIES
        COMPILE_DEFINITIONS "ME1_PIPELINE_SEED_FILE=\"${ME1_PIPELINE_SEED}\""
        OBJECT_DEPENDS ${ME1_PIPELINE_SEED})
endif()

# ---------------------------------------------------------------- headless front end

# (Not in a profile build: it would need the generated code.)
if (XDROID360_PROFILE_BUILD)
    return()
endif()

add_executable(daodroid_headless
    ${ME1_SRC}/input/input.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/main_headless.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs.cpp)
# shim/SDL3/SDL.h: no SDL in the headless build (input.cpp keeps ME1_INPUT_SCRIPT).
target_include_directories(daodroid_headless PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shim)
target_compile_definitions(daodroid_headless PRIVATE ME1_HEADLESS=1)
target_compile_options(daodroid_headless PRIVATE ${ME1_RUNTIME_OPTIONS})
target_link_libraries(daodroid_headless PRIVATE daodroid-runtime)
# The recompiled main thread runs on this thread's stack: as deep as the guest's.
target_link_options(daodroid_headless PRIVATE -Wl,-z,stack-size=16777216)
