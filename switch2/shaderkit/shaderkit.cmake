# Switch 2 port (MGR_SD_SHADERS): mgr_shaderkit, the shader cache builder the NRO runs at the first start
# (switch2/shaderkit/shaderkit.h), and the switches that put sd_shaders.cpp in the generated cache's place.
# Included by app/cmake/mgr_renut_gpu.cmake after the renderer's target exists.
#
# glslang and SPIRV-Tools come prebuilt for the console: switch2/shaderkit/build.sh switch2 (glslang 15.1.0 and the
# SPIRV-Tools of its known_good.json, the versions validated on the console).

set(MGR_SHADERKIT_DIR "${CMAKE_SOURCE_DIR}/../switch2/shaderkit")
set(MGR_SHADERKIT_PREFIX "${CMAKE_SOURCE_DIR}/../out/shaderkit-switch2/prefix" CACHE PATH
    "glslang and SPIRV-Tools for the console (switch2/shaderkit/build.sh switch2)")
set(_sk_libs)
foreach(_sk_lib glslang glslang-default-resource-limits SPIRV-Tools-opt SPIRV-Tools)
    if(NOT EXISTS "${MGR_SHADERKIT_PREFIX}/lib/lib${_sk_lib}.a")
        message(FATAL_ERROR "MGR_SD_SHADERS: no ${MGR_SHADERKIT_PREFIX}/lib/lib${_sk_lib}.a (run switch2/shaderkit/build.sh switch2)")
    endif()
    list(APPEND _sk_libs "${MGR_SHADERKIT_PREFIX}/lib/lib${_sk_lib}.a")
endforeach()

set(_sk_xr "${CMAKE_SOURCE_DIR}/thirdparty/reblue-XenosRecomp")
set(_sk_gen "${CMAKE_BINARY_DIR}/shaderkit")
# XenosRecomp's translator for GCC (a copy: gcc_unions.py), and its shader_common.h built in.
add_custom_command(
    OUTPUT "${_sk_gen}/shader_recompiler.cpp"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_sk_gen}"
    COMMAND "${Python3_EXECUTABLE}" -I "${MGR_SHADERKIT_DIR}/gcc_unions.py"
            "${_sk_xr}/XenosRecomp/shader_recompiler.cpp" "${_sk_gen}/shader_recompiler.cpp"
    DEPENDS "${MGR_SHADERKIT_DIR}/gcc_unions.py" "${_sk_xr}/XenosRecomp/shader_recompiler.cpp"
    COMMENT "shaderkit: XenosRecomp for GCC")
add_custom_command(
    OUTPUT "${_sk_gen}/shaderkit_common.cpp"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_sk_gen}"
    COMMAND "${Python3_EXECUTABLE}" -I "${MGR_SHADERKIT_DIR}/embed_common.py"
            "${_sk_xr}/XenosRecomp/shader_common.h" "${_sk_gen}/shaderkit_common.cpp"
    DEPENDS "${MGR_SHADERKIT_DIR}/embed_common.py" "${_sk_xr}/XenosRecomp/shader_common.h"
    COMMENT "shaderkit: shader_common.h built in")
# The renderer's zstd has the decoder only (gpu.cmake renut_zstd); the encoder from the same copy.
file(GLOB _sk_zstd_compress "${_sk_xr}/thirdparty/zstd/lib/compress/*.c")

add_library(mgr_shaderkit STATIC
    "${MGR_SHADERKIT_DIR}/shaderkit.cpp"
    "${MGR_SHADERKIT_DIR}/glslang_os.cpp"
    "${_sk_gen}/shader_recompiler.cpp"
    "${_sk_gen}/shaderkit_common.cpp"
    ${_sk_zstd_compress})
set_target_properties(mgr_shaderkit PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_include_directories(mgr_shaderkit PRIVATE
    "${MGR_SHADERKIT_DIR}"
    "${MGR_SHADERKIT_DIR}/stub"  # dxcapi.h: XenosRecomp's pch.h includes it, nothing here uses DXC
    "${_sk_xr}/XenosRecomp"
    "${_sk_xr}/thirdparty/smol-v/source"
    "${_sk_xr}/thirdparty/xxHash"
    "${_sk_xr}/thirdparty/zstd/lib"
    "${_sk_xr}/thirdparty/zstd/lib/common"
    "${CMAKE_SOURCE_DIR}/src/renut_engine"
    "${MGR_SHADERKIT_PREFIX}/include")
target_compile_definitions(mgr_shaderkit PRIVATE RENUT_RECOMP ZSTD_DISABLE_ASM)
target_compile_options(mgr_shaderkit PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fms-extensions> -fno-strict-aliasing -O2)
set_source_files_properties("${MGR_SHADERKIT_DIR}/shaderkit.cpp" "${_sk_gen}/shader_recompiler.cpp" PROPERTIES
    COMPILE_OPTIONS "-include;${_sk_xr}/XenosRecomp/pch.h")
set_source_files_properties("${_sk_gen}/shader_recompiler.cpp" PROPERTIES GENERATED TRUE COMPILE_FLAGS "-w")
set_source_files_properties("${_sk_gen}/shaderkit_common.cpp" PROPERTIES GENERATED TRUE)
if(TARGET fmt::fmt)
    set(_sk_fmt fmt::fmt)
else()
    set(_sk_fmt fmt)
endif()
target_link_libraries(mgr_shaderkit PRIVATE ${_sk_fmt} ${_sk_libs} renut_zstd renut_smolv renut_xxhash)

if(MGR_DRAKO3D)
    # The drako3d build: each shader's GLSL for uam2rt too (deko3d_glsl.h), through SPIRV-Cross's GLSL back end, the
    # commit tools/deko3d_shaders.py's spirv-cross is built from (switch2/shaderkit/build.sh fetch).
    set(MGR_SPIRV_CROSS_SRC "${CMAKE_SOURCE_DIR}/../out/deko3d_tools/spirv-cross-src" CACHE PATH
        "SPIRV-Cross's sources (switch2/shaderkit/build.sh fetch)")
    set(_sk_sx)
    foreach(_sk_file spirv_cross spirv_parser spirv_cross_parsed_ir spirv_cfg spirv_glsl)
        if(NOT EXISTS "${MGR_SPIRV_CROSS_SRC}/${_sk_file}.cpp")
            message(FATAL_ERROR "MGR_SD_SHADERS: no ${MGR_SPIRV_CROSS_SRC}/${_sk_file}.cpp (run switch2/shaderkit/build.sh fetch)")
        endif()
        list(APPEND _sk_sx "${MGR_SPIRV_CROSS_SRC}/${_sk_file}.cpp")
    endforeach()
    target_sources(mgr_shaderkit PRIVATE
        "${MGR_SHADERKIT_DIR}/deko3d_glsl.cpp"
        "${MGR_SHADERKIT_DIR}/deko3d_spirv.cpp"
        ${_sk_sx})
    target_include_directories(mgr_shaderkit PRIVATE "${MGR_SPIRV_CROSS_SRC}")
    target_compile_definitions(mgr_shaderkit PRIVATE SHADERKIT_DEKO3D=1)
    set_source_files_properties(${_sk_sx} PROPERTIES COMPILE_FLAGS "-w")
endif()

# The renderer and the app: the table from the SD card (shader_cache.h, sd_shaders.cpp), the build at the first start
# (mgr_main.cpp).
target_compile_definitions(mgr_renut_gpu PRIVATE MGR_SD_SHADERS=1)
target_include_directories(mgr_renut_gpu PRIVATE "${MGR_SHADERKIT_DIR}")
target_link_libraries(mgr_renut_gpu PRIVATE mgr_shaderkit)
target_compile_definitions(sa2 PRIVATE MGR_SD_SHADERS=1)
target_include_directories(sa2 PRIVATE "${MGR_SHADERKIT_DIR}")
target_link_libraries(sa2 PRIVATE mgr_shaderkit)
if(MGR_DRAKO3D)
    target_compile_definitions(mgr_renut_gpu PRIVATE MGR_SD_DEKO3D=1)
    target_compile_definitions(sa2 PRIVATE MGR_SD_DEKO3D=1)
endif()
message(STATUS "mgr: MGR_SD_SHADERS: no game shader in the NRO; built from data000.cpk at the first start")
