cmake_minimum_required(VERSION 3.22)
# Minimum macOS version. MUST be set before project() so it propagates to compiler detection + every
# FetchContent subproject (SDL3 included). Without it, a binary built on a newer CI runner inherits
# that runner's floor and won't launch on older macOS ("requires a newer version"). Ignored off Apple.
# 11.0 is the real floor: the CI arch is arm64 (which didn't exist before macOS 11), AND C++17
# std::filesystem is weak-linked / unavailable below 10.15 (recorder.hpp's path() needs it). SDL_GPU's
# Metal backend is fine well below both, so it's not the binding constraint despite the name.
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")

# Version single-specification point: the git release tag. CI derives it from the tag and passes
# -DLSL_VIEWER_VERSION=X.Y.Z; a plain dev build stays 0.0.0. It flows to the exe VERSIONINFO (.rc), the
# macOS bundle plist, and the Windows installer (all configured from ${PROJECT_VERSION}), so the
# three never disagree.
set(LSL_VIEWER_VERSION "0.0.0" CACHE STRING "Release version (CI passes the git tag)")
project(lsl_viewer VERSION ${LSL_VIEWER_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optimized-with-symbols by default (single-config generators) so perf is meaningful;
# override with -DCMAKE_BUILD_TYPE=Debug when debugging.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(LSL_VIEWER_TRACY "Enable the Tracy frame profiler" OFF)
option(LSL_VIEWER_TESTS "Build with the Dear ImGui Test Engine and UI tests" OFF)
option(LSL_VIEWER_STATIC "Static-link SDL3 + liblsl (+ static MSVC CRT) into one self-contained binary" OFF)
# CLI-only skips every GUI dependency (SDL3/ImGui/ImPlot/KissFFT) and builds just the headless
# xdf_record and xdf_replay. Combined with LSL_VIEWER_STATIC + -static it yields a fully-static recorder (no glibc/GPU
# deps) — e.g. under musl/Alpine — that runs on any Linux. The viewer needs the GPU/display stack
# and can't be fully static, so it's excluded here.
option(LSL_CLI_ONLY "Build only the headless xdf_record and xdf_replay CLIs (no GUI deps)" OFF)

# Static linking: fold SDL3 and liblsl into the executable so distribution is a
# single file (no SDL3.dll/lsl.dll alongside; on Windows also no VC++ redist).
# SDL aliases SDL3::SDL3 -> the static target when only static is built, and
# liblsl's `lsl` target keeps its name + propagates LIBLSL_STATIC (PUBLIC), so the
# link/compile lines below are unchanged. Mostly a Windows convenience; on Linux
# the GPU driver / glibc stay dynamic regardless, so prefer AppImage for shipping.
if(LSL_VIEWER_STATIC)
  set(SDL_STATIC       ON  CACHE BOOL "" FORCE)
  set(SDL_SHARED       OFF CACHE BOOL "" FORCE)
  set(LSL_BUILD_STATIC ON  CACHE BOOL "" FORCE)
  if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  endif()
endif()

# Version single-sourcing for packaging: the macOS bundle plist gets ${PROJECT_VERSION}
# substituted, and version.txt lets the Windows installer step (CI) read the same value
# without duplicating it. Keeps the exe, .app, and installer versions in step.
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/packaging/Info.plist.in
               ${CMAKE_CURRENT_BINARY_DIR}/Info.plist @ONLY)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/version.txt "${PROJECT_VERSION}")

include(FetchContent)

# --- SDL3 -------------------------------------------------------------------
# Pin GIT_TAG to a tagged SDL3 stable release (3.4.x line).
FetchContent_Declare(SDL3
  GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
  GIT_TAG        release-3.4.18     # pinned stable 3.4.x
  GIT_SHALLOW    TRUE
)
# Trim SDL to the subsystems the viewer actually uses: video + SDL_GPU (Vulkan/D3D12)
# for the window, events/timer (always built), and the file dialog (the recorder's
# folder picker, SDL_ShowOpenFolderDialog). Everything else is dead weight; disabling
# it shrinks the build and the binary. SDL_RENDER is the 2D SDL_Renderer API, which we
# never touch (Dear ImGui drives SDL_GPU directly) so it goes too.
set(SDL_AUDIO    OFF CACHE BOOL "" FORCE)
set(SDL_RENDER   OFF CACHE BOOL "" FORCE)
set(SDL_CAMERA   OFF CACHE BOOL "" FORCE)
set(SDL_JOYSTICK OFF CACHE BOOL "" FORCE)
set(SDL_HAPTIC   OFF CACHE BOOL "" FORCE)
set(SDL_HIDAPI   OFF CACHE BOOL "" FORCE)
set(SDL_SENSOR   OFF CACHE BOOL "" FORCE)
set(SDL_POWER    OFF CACHE BOOL "" FORCE)
# The viewer warps the cursor only *within* its own window (the UI-scale steppers, via
# SDL_WarpMouseInWindow) and never synthesizes input or warps globally, so it doesn't need the X11
# XTest extension: SDL's X11_WarpMouse falls back to core XWarpPointer when XTest is compiled out.
# Turning it off drops the libXtst build dependency on Linux. (Other X11 extensions SDL checks are
# kept; they cover normal windowing.)
set(SDL_X11_XTEST OFF CACHE BOOL "" FORCE)

# --- liblsl -----------------------------------------------------------------
# Provides the `lsl` target. Pin to a current release tag.
FetchContent_Declare(liblsl
  GIT_REPOSITORY https://github.com/sccn/liblsl.git
  GIT_TAG        v1.17.7            # latest release
  GIT_SHALLOW    TRUE
)

# --- Dear ImGui (docking branch) --------------------------------------------
# imgui ships no CMakeLists by design; we build the sources we need below.
# Pinned to a docking release tag. imgui, implot and the test engine are pinned as a set: the
# test engine tracks imgui internals, so a floating branch on any of them can break the build
# without a change here (2026-09-14: test engine main added ImMin(int, unsigned) calls that
# GCC/Clang reject). Bump the three together.
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG        v1.93.0-docking
  GIT_SHALLOW    TRUE
  # Force the SDL_GPU backend to use MSL source instead of its macOS-14-only .metallib, so the
  # viewer renders on macOS 11–13. See cmake/patch_imgui_msl.cmake for the full why.
  PATCH_COMMAND  ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patch_imgui_msl.cmake
)

# --- ImPlot -----------------------------------------------------------------
FetchContent_Declare(implot
  GIT_REPOSITORY https://github.com/epezent/implot.git
  GIT_TAG        v1.1   # 2026-10-25, supports imgui v1.93.0
  GIT_SHALLOW    TRUE
)

# --- spdlog (logging) -------------------------------------------------------
set(SPDLOG_BUILD_PIC ON CACHE BOOL "" FORCE)
FetchContent_Declare(spdlog
  GIT_REPOSITORY https://github.com/gabime/spdlog.git
  GIT_TAG        v1.17.0            # latest release; bundles {fmt} 12.1.0
  GIT_SHALLOW    TRUE
)

# --- KissFFT (real FFT for the Spectrum/Spectrogram PSD) --------------------
# BSD-3-Clause (permissive, like the rest); float datatype, static, no tools/tests.
set(KISSFFT_DATATYPE float        CACHE STRING "" FORCE)
set(KISSFFT_STATIC    ON          CACHE BOOL   "" FORCE)
set(KISSFFT_TEST      OFF         CACHE BOOL   "" FORCE)
set(KISSFFT_TOOLS     OFF         CACHE BOOL   "" FORCE)
set(KISSFFT_PKGCONFIG OFF         CACHE BOOL   "" FORCE)
FetchContent_Declare(kissfft
  GIT_REPOSITORY https://github.com/mborgerding/kissfft.git
  GIT_TAG        131.2.0            # latest release
  GIT_SHALLOW    TRUE
)

# --- Tracy (optional frame profiler) ----------------------------------------
if(LSL_VIEWER_TRACY)
  # On-demand: collect only while a profiler server is connected, so an
  # unattended run doesn't pile profiling data into memory indefinitely.
  set(TRACY_ON_DEMAND ON CACHE BOOL "" FORCE)
  FetchContent_Declare(tracy
    GIT_REPOSITORY https://github.com/wolfpld/tracy.git
    GIT_TAG        v0.13.1
    GIT_SHALLOW    TRUE
  )
endif()

# --- Dear ImGui Test Engine (optional UI testing + capture) -----------------
if(LSL_VIEWER_TESTS)
  FetchContent_Declare(imgui_test_engine
    GIT_REPOSITORY https://github.com/ocornut/imgui_test_engine.git
    GIT_TAG        7c808483d6f0a69b9d0843d5f4a141f0a9f74a58   # main @ 2026-10-29, matches v1.93.0
    # No GIT_SHALLOW: a depth-1 clone only has the branch tip, so a commit-hash pin fails to
    # check out once upstream moves on. (Tags are fine shallow; hashes are not.)
  )
endif()

if(LSL_CLI_ONLY)
  FetchContent_MakeAvailable(liblsl spdlog)              # the CLIs only need these
else()
  FetchContent_MakeAvailable(SDL3 liblsl imgui implot spdlog kissfft)
endif()
if(LSL_VIEWER_TRACY)
  FetchContent_MakeAvailable(tracy)
endif()
if(LSL_VIEWER_TESTS)
  FetchContent_MakeAvailable(imgui_test_engine)
endif()

if(NOT LSL_CLI_ONLY)
# Build imgui core + SDL3/SDL_GPU backends + implot as one static lib.
add_library(ui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  # imgui_demo.cpp deliberately omitted: nothing calls ShowDemoWindow/ShowStyleEditor/etc.
  # (the Debug > Metrics window is ShowMetricsWindow, which lives in imgui.cpp). This doesn't
  # change the binary (the linker already drops the unreferenced object from the static archive,
  # and LTO eliminates it in shipping builds) — it just removes a ~5k-line TU from every build.
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlgpu3.cpp
  ${implot_SOURCE_DIR}/implot.cpp
  ${implot_SOURCE_DIR}/implot_items.cpp
)
target_include_directories(ui PUBLIC
  ${imgui_SOURCE_DIR}
  ${imgui_SOURCE_DIR}/backends
  ${implot_SOURCE_DIR}
)
target_link_libraries(ui PUBLIC SDL3::SDL3)
# Compile out the obsolete ImGui/ImPlot API, so a call that only works through an upstream
# redirect fails at the bump that obsoletes it, not at the later one that deletes the redirect.
# PUBLIC: the define changes struct layouts (ImGuiStyle, ImGuiIO), so every consumer must see it.
target_compile_definitions(ui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMPLOT_DISABLE_OBSOLETE_FUNCTIONS)

# Test Engine hooks must be compiled INTO imgui (and seen by every consumer, or
# the ImGuiContext layout diverges) — so the define is PUBLIC on `ui`.
if(LSL_VIEWER_TESTS)
  target_compile_definitions(ui PUBLIC IMGUI_ENABLE_TEST_ENGINE)
  set(TE_DIR ${imgui_test_engine_SOURCE_DIR}/imgui_test_engine)
  add_library(imgui_te STATIC
    ${TE_DIR}/imgui_te_context.cpp
    ${TE_DIR}/imgui_te_coroutine.cpp
    ${TE_DIR}/imgui_te_engine.cpp
    ${TE_DIR}/imgui_te_exporters.cpp
    ${TE_DIR}/imgui_te_perftool.cpp
    ${TE_DIR}/imgui_te_ui.cpp
    ${TE_DIR}/imgui_te_utils.cpp
    ${TE_DIR}/imgui_capture_tool.cpp
  )
  target_include_directories(imgui_te PUBLIC
    ${imgui_test_engine_SOURCE_DIR}
    ${TE_DIR}/thirdparty/Str
  )
  target_link_libraries(imgui_te PUBLIC ui)
  # imgui_te_imconfig.h (which would default these) is not auto-included, so set
  # them explicitly: std::thread coroutine backend (else IO.CoroutineFuncs is
  # null -> crash in ImGuiTestEngine_Start) and screen capture (else captures are
  # skipped at runtime). stb_image_write is bundled in imgui_capture_tool.cpp.
  target_compile_definitions(imgui_te PUBLIC
    IMGUI_TEST_ENGINE_ENABLE_COROUTINE_STDTHREAD_IMPL=1
    IMGUI_TEST_ENGINE_ENABLE_CAPTURE=1)
  target_compile_options(imgui_te PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/Z7,-g>)  # debug symbols (MSVC: /Z7 not -g)
endif()

add_executable(lsl_viewer src/main.cpp)
target_include_directories(lsl_viewer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# App > About: the version and license texts are compiled in, so they stay correct for a single-file
# or moved exe with nothing beside it. Hex arrays, not string literals: MSVC caps a literal at 16 KB.
# file(CONFIGURE) rewrites only on change, so a re-configure doesn't force a rebuild of main.cpp.
function(lsl_embed_text name path out_var)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${path})
  file(READ ${path} _hex HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _hex "${_hex}")
  # Bytes from 0x80 (UTF-8, e.g. the copyright sign) do not fit a signed char, which plain char is
  # on x86 and Apple arm64; in a braced initializer GCC and Clang reject that narrowing. An explicit
  # cast is not narrowing. (MSVC only warns, so a Windows build does not show it.)
  string(REGEX REPLACE "0x([89a-f][0-9a-f])," "(char)0x\\1," _hex "${_hex}")
  set(${out_var} "${${out_var}}inline constexpr char ${name}[] = {${_hex}0x00};\n" PARENT_SCOPE)
endfunction()
set(_about "")
lsl_embed_text(kLicenseText          ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE                _about)
lsl_embed_text(kThirdPartyLicenses   ${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_LICENSES   _about)
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/about_text.hpp CONTENT
  "#pragma once\n// Generated by CMakeLists.txt; do not edit.\ninline constexpr char kAppVersion[] = \"${PROJECT_VERSION}\";\n${_about}" @ONLY)
target_include_directories(lsl_viewer PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(lsl_viewer PRIVATE ui SDL3::SDL3 lsl spdlog::spdlog kissfft::kissfft)
if(WIN32)
  # Application icon + version: CMake configures the .rc (ICON path + VERSIONINFO from
  # ${PROJECT_VERSION}), compiles it (rc.exe / windres) and links it in, so the exe carries
  # its icon and reports a version in Explorer / "Apps & features".
  set(LSL_VIEWER_ICON "${CMAKE_CURRENT_SOURCE_DIR}/packaging/lsl-viewer.ico")  # forward slashes: rc accepts them
  configure_file(${CMAKE_CURRENT_SOURCE_DIR}/packaging/lsl-viewer.rc.in
                 ${CMAKE_CURRENT_BINARY_DIR}/lsl-viewer.rc @ONLY)
  target_sources(lsl_viewer PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/lsl-viewer.rc)
  # VirtualAlloc2 / MapViewOfFile3 (magic_ring_buffer.hpp) live in onecore.lib;
  # ws2_32 = Winsock for the remote-control TCP server (remote_control.hpp).
  target_link_libraries(lsl_viewer PRIVATE onecore ws2_32)
  # SDL3.dll / lsl.dll are built in _deps subdirs; copy them next to the exe.
  # (No-op when LSL_VIEWER_STATIC: there are no runtime DLLs to copy.)
  if(NOT LSL_VIEWER_STATIC)
    add_custom_command(TARGET lsl_viewer POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              $<TARGET_RUNTIME_DLLS:lsl_viewer> $<TARGET_FILE_DIR:lsl_viewer>
      COMMAND_EXPAND_LISTS)
  endif()
endif()
endif()  # NOT LSL_CLI_ONLY

# Headless XDF recorder CLI (no GUI deps) — same Recorder/xdf_writer as the viewer. Always built;
# one of the two targets of an LSL_CLI_ONLY configure (with xdf_replay).
add_executable(xdf_record tools/xdf_record.cpp)
target_include_directories(xdf_record PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(xdf_record PRIVATE lsl spdlog::spdlog)
if(WIN32 AND NOT LSL_VIEWER_STATIC)
  add_custom_command(TARGET xdf_record POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:xdf_record> $<TARGET_FILE_DIR:xdf_record>
    COMMAND_EXPAND_LISTS)
endif()

# XDF replay CLI (port of tools/xdf_replay.py). The engine is header-only (src/xdf_reader.hpp,
# src/xdf_player.hpp) so the viewer can use it too; the CLI needs only liblsl, so it is built in an
# LSL_CLI_ONLY configure as well.
find_package(Threads REQUIRED)
add_executable(xdf_replay tools/xdf_replay.cpp)
target_include_directories(xdf_replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(xdf_replay PRIVATE lsl Threads::Threads)
if(WIN32 AND NOT LSL_VIEWER_STATIC)
  add_custom_command(TARGET xdf_replay POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:xdf_replay> $<TARGET_FILE_DIR:xdf_replay>
    COMMAND_EXPAND_LISTS)
endif()
if(LSL_VIEWER_TRACY)
  target_compile_definitions(xdf_replay PRIVATE LSL_VIEWER_TRACY)
  target_link_libraries(xdf_replay PRIVATE Tracy::TracyClient)
endif()

if(LSL_VIEWER_TRACY AND NOT LSL_CLI_ONLY)
  target_compile_definitions(lsl_viewer PRIVATE LSL_VIEWER_TRACY)
  target_link_libraries(lsl_viewer PRIVATE Tracy::TracyClient)
endif()

if(LSL_VIEWER_TESTS AND NOT LSL_CLI_ONLY)
  target_sources(lsl_viewer PRIVATE tests/ui_tests.cpp)
  target_compile_definitions(lsl_viewer PRIVATE LSL_VIEWER_TESTS)
  target_link_libraries(lsl_viewer PRIVATE imgui_te)
  target_compile_options(lsl_viewer PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/Z7,-g>)
endif()

# Headless tests of the drift map (src/drift_map.hpp) on synthetic timestamps: no LSL and no GPU,
# so unlike the UI suite they run anywhere (`ctest`, or the exe; `--bench` for the microbenchmark).
if(LSL_VIEWER_TESTS)
  enable_testing()
  add_executable(drift_map_test tests/drift_map_test.cpp)
  target_include_directories(drift_map_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  add_test(NAME drift_map COMMAND drift_map_test)
  add_executable(lane_scale_test tests/lane_scale_test.cpp)
  target_include_directories(lane_scale_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  add_test(NAME lane_scale COMMAND lane_scale_test)
endif()

# Link-time optimization for shipping builds — trims unreferenced library code
# (measured ~45% smaller binary, mostly LTO dropping unused ImGui/ImPlot; imgui_demo
# is already omitted from the build above). Negligible runtime gain (the app is GPU-bound and the hot CPU code
# is already header-only/single-TU). Enabled for Release, but NOT for the test
# build (LSL_VIEWER_TESTS = the iteration loop) nor the default RelWithDebInfo dev build,
# so iterative links stay fast.
if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT LSL_VIEWER_TESTS AND NOT LSL_CLI_ONLY)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT _ipo_ok OUTPUT _ipo_msg LANGUAGES CXX)  # project is CXX-only
  if(_ipo_ok)
    set_property(TARGET lsl_viewer ui PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  else()
    message(STATUS "IPO/LTO not supported: ${_ipo_msg}")
  endif()
endif()
