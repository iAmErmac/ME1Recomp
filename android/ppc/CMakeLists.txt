# Build the recompiled ME1 guest as an ARM64 static library with strict FP and MMIO hooks.
cmake_minimum_required(VERSION 3.22)

if (NOT EXISTS ${ME1_PPC_DIR}/ppc_func_mapping.cpp)
    message(FATAL_ERROR "No generated code in ${ME1_PPC_DIR}. Run scripts/recompile_game.py first.")
endif()

# The hash-pinned disc's Scaleform and scene allocation hooks are emitted in these units.
file(STRINGS "${ME1_PPC_DIR}/ppc_recomp.2.cpp" ME1_SCALEFORM_HOOK LIMIT_COUNT 1
    REGEX "ME1ScaleformViewportSize\\(ctx")
file(STRINGS "${ME1_PPC_DIR}/ppc_recomp.27.cpp" ME1_SCENE_HOOKS
    REGEX "ME1(KeepSceneTargets|SceneTargetWidth|SceneTargetHeight)\\(ctx")
if (NOT ME1_SCALEFORM_HOOK OR NOT ME1_SCENE_HOOKS MATCHES "ME1KeepSceneTargets"
    OR NOT ME1_SCENE_HOOKS MATCHES "ME1SceneTargetWidth"
    OR NOT ME1_SCENE_HOOKS MATCHES "ME1SceneTargetHeight")
    message(FATAL_ERROR "Generated code predates the scene resolution hooks. Regenerate it with scripts/recompile_game.py.")
endif()

set(ME1_PPC_FLAGS -fno-strict-aliasing -ffp-model=strict -ffp-contract=off
    -include ${RECOMP}/ME1RecompLib/mmio_hook.h
    -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable)

file(GLOB ME1_PPC_SOURCES CONFIGURE_DEPENDS
    ${ME1_PPC_DIR}/ppc_recomp.*.cpp
    ${ME1_PPC_DIR}/ppc_func_mapping.cpp)
list(LENGTH ME1_PPC_SOURCES _n)
message(STATUS "Generated units: ${_n}")

add_library(daoppc STATIC ${ME1_PPC_SOURCES})
target_include_directories(daoppc PRIVATE ${ME1_PPC_DIR} ${XENON_TP}/simde)
target_compile_options(daoppc PRIVATE ${ME1_PPC_FLAGS})
target_precompile_headers(daoppc PRIVATE ${ME1_PPC_DIR}/ppc_recomp_shared.h)
