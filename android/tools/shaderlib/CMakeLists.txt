cmake_minimum_required(VERSION 3.22)
project(Me1HostShaderLibrary LANGUAGES C CXX)

if(NOT WIN32 OR ANDROID OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "The host shader builder requires Windows clang-cl.")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/XDroid360Root.cmake")
set(ME1_DXC_ROOT "" CACHE PATH "Extracted Windows x64 DirectX Shader Compiler release")
set(NR_DIR "${XDROID360_ROOT}/native-renderer")
set(DXC_LIB "${ME1_DXC_ROOT}/lib/x64/dxcompiler.lib")
set(DXC_SRC "${CMAKE_CURRENT_BINARY_DIR}/dxc")
configure_file("${ME1_DXC_ROOT}/inc/dxcapi.h" "${DXC_SRC}/include/dxc/dxcapi.h" COPYONLY)

set(XENON_DEPS "${CMAKE_CURRENT_LIST_DIR}/../../../XenonRecomp/thirdparty")
set(FMT_DIR "${XENON_DEPS}/fmt")
set(XXH_DIR "${XENON_DEPS}/xxHash")
set(MSPACK_DIR "${XENON_DEPS}/libmspack/libmspack/mspack")
add_subdirectory("${XDROID360_ROOT}/toolchain/shaderlib" shaderlib)

# Use the host linker and clang-cl's forced-include syntax.
set_target_properties(xdroid360_shaderlib PROPERTIES LINK_OPTIONS "")
target_compile_definitions(xdroid360_shaderlib PRIVATE NOMINMAX)
target_compile_options(xdroid360_shaderlib PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/EHsc>")
set(XENOS "${NR_DIR}/shaders/XenosRecomp")
set_source_files_properties("${XENOS}/shader_recompiler.cpp"
    TARGET_DIRECTORY xdroid360_shaderlib
    PROPERTIES COMPILE_OPTIONS "/FI${XENOS}/pch_min.h")
add_custom_target(host_shaderlib ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${ME1_DXC_ROOT}/bin/x64/dxcompiler.dll"
        "$<TARGET_FILE_DIR:xdroid360_shaderlib>"
    DEPENDS xdroid360_shaderlib)
