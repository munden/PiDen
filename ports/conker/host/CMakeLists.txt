cmake_minimum_required(VERSION 3.20)

# PiDen build of CBFD-Recompiled: no RT64, no RecompFrontend, no RmlUi. Our own OpenGL ES 2.0 renderer
# (src/ -> gles2/), SDL2 window/audio, the PiDen bridge for input. Driven by ports/conker/build.sh, which
# passes CBFD_ROOT (the patched upstream checkout with RecompiledFuncs/ already generated).
#
# -DCONKER_GLES2=OFF builds upstream's headless host (null renderer) with the same flags: used for bring-up.

project(ConkerPi C CXX)

set(CBFD_ROOT "" CACHE PATH "CBFD-Recompiled checkout (patched, recompiled)")
set(PIDEN_HOME "" CACHE PATH "PiDen checkout (for bridge/piden_bridge.c)")
option(CONKER_GLES2 "Our OpenGL ES 2.0 renderer, SDL2 window, audio and PiDen bridge" ON)
if (NOT CBFD_ROOT)
    message(FATAL_ERROR "pass -DCBFD_ROOT=...")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED True)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

# The game's floating point must behave like the console's: never fuse a multiply and an add (Cortex-A53 has
# FMA, upstream only needs this for netplay determinism, but the recompiled maths is written for two roundings).
if (NOT MSVC)
    add_compile_options(-ffp-contract=off)
endif()

set(REPO_ROOT "${CBFD_ROOT}")
set(RT_DIR "${REPO_ROOT}/tools/N64ModernRuntime")
add_subdirectory("${RT_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/N64ModernRuntime")

# ---- recompiled game code (same staleness check as upstream) ----
set(RECOMP_INPUTS conker.toml recomp/conker.us.syms.toml recomp/code_rewrites.txt recomp/n64recomp.patch recomp/unpack_rom.py recomp/emit_tlb_pages.py recomp/audio_ucode.toml)
set(RECOMP_STAMP "${REPO_ROOT}/RecompiledFuncs/inputs.sha256")
if (NOT EXISTS "${RECOMP_STAMP}")
    message(FATAL_ERROR "RecompiledFuncs/ is missing: run recomp/recompile.py first")
endif()
file(READ "${RECOMP_STAMP}" RECOMP_STAMP_TEXT)
set(RECOMP_EXPECTED "")
foreach(input ${RECOMP_INPUTS})
    file(READ "${REPO_ROOT}/${input}" input_text)
    string(REPLACE "\r" "" input_text "${input_text}")
    string(SHA256 input_hash "${input_text}")
    string(APPEND RECOMP_EXPECTED "${input_hash} ${input}\n")
endforeach()
if (NOT RECOMP_STAMP_TEXT STREQUAL RECOMP_EXPECTED)
    message(FATAL_ERROR "RecompiledFuncs/ is out of date")
endif()
file(GLOB RECOMPILED_FUNCS CONFIGURE_DEPENDS "${REPO_ROOT}/RecompiledFuncs/funcs_*.c")
add_library(RecompiledFuncs STATIC ${RECOMPILED_FUNCS} "${REPO_ROOT}/RecompiledFuncs/tlb_pages.c")
target_include_directories(RecompiledFuncs PRIVATE
    "${RT_DIR}/N64Recomp/include"
    "${REPO_ROOT}/RecompiledFuncs")
target_compile_options(RecompiledFuncs PRIVATE
    -include setjmp.h
    -Wno-implicit-function-declaration -Wno-unused-label -Wno-unused-variable
    -Wno-unused-but-set-variable -fno-strict-aliasing -w)

# ---- host ----
set(HS "${REPO_ROOT}/host/src")
set(CONKER_HOST_SOURCES
    ${HS}/log_file.cpp ${HS}/overlays.cpp ${HS}/ultra_extras.cpp ${HS}/host_state.cpp ${HS}/audio_clock.cpp
    ${HS}/mod_api.cpp ${HS}/rom_versions.cpp ${HS}/widescreen.cpp ${HS}/cutscene_aspect.cpp ${HS}/grey_frame.cpp
    ${HS}/field_of_view.cpp ${HS}/interpolation.cpp ${HS}/model_detail.cpp ${HS}/shadow_smoothing.cpp
    ${HS}/render_fixes.cpp ${HS}/more_bots.cpp ${HS}/look_aim.cpp ${HS}/mouse_camera.cpp
    ${HS}/sound_volumes.cpp ${HS}/cheat_codes.cpp
    "${REPO_ROOT}/RecompiledFuncs/rsp/audio_ucode.cpp")

if (CONKER_GLES2)
    set(CONKER_MAIN_SOURCES src/piden_main.cpp src/piden_host.cpp src/gles2_renderer.cpp
        src/f3d_interp.cpp src/gles2_backend.cpp)
else()
    set(CONKER_MAIN_SOURCES ${HS}/main.cpp ${HS}/null_renderer.cpp)
endif()
list(APPEND CONKER_MAIN_SOURCES src/piden_config.cpp)

add_compile_definitions(CONKER_PIDEN)
add_executable(conker ${CONKER_HOST_SOURCES} ${CONKER_MAIN_SOURCES})
target_include_directories(conker PRIVATE
    "${RT_DIR}/N64Recomp/include" "${REPO_ROOT}/RecompiledFuncs" "${CMAKE_CURRENT_SOURCE_DIR}/shim" "${HS}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(conker PRIVATE RecompiledFuncs librecomp ultramodern)
if (NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    target_compile_options(conker PRIVATE -msse4.1)
endif()
target_link_options(conker PRIVATE -rdynamic)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)
target_include_directories(conker PRIVATE ${SDL2_INCLUDE_DIRS})
target_link_libraries(conker PRIVATE ${SDL2_LIBRARIES} ${CMAKE_DL_LIBS})

if (CONKER_GLES2)
    target_compile_definitions(conker PRIVATE CONKER_GLES2)
    if (PIDEN_HOME AND EXISTS "${PIDEN_HOME}/bridge/piden_bridge.c")
        target_sources(conker PRIVATE "${PIDEN_HOME}/bridge/piden_bridge.c")
        target_include_directories(conker PRIVATE "${PIDEN_HOME}/bridge")
        target_compile_definitions(conker PRIVATE CONKER_HAVE_BRIDGE)
        set_source_files_properties("${PIDEN_HOME}/bridge/piden_bridge.c" PROPERTIES COMPILE_FLAGS "-w")
    endif()
endif()
