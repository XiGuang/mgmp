# mgmp -- Mewgenics multiplayer mod.
#
# Replaces the old build.ps1. Same outputs, same /MT-static-CRT requirement
# (the DLL is injected into the game process and must not depend on a VC
# redist being present there -- see "Write procedure" in CLAUDE.md), just
# driven by CMake instead of one hand-rolled script.
#
#   cmake -B build -A x64
#   cmake --build build --config Release
#
# -> build\Release\mgmp.dll, build\Release\mgmp_loader.exe (multi-config
# generators such as Visual Studio) or build\mgmp.dll directly (Ninja / NMake,
# single-config). tools\net_test.ps1 handles both layouts.
cmake_minimum_required(VERSION 3.21)
project(mgmp LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "mgmp targets Mewgenics.exe, a Windows x64 PE -- see CLAUDE.md")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static CRT everywhere, debug or release -- the payload runs inside the
# game's process, not its own, so it cannot assume a matching redist is
# loaded there.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(MGMP_BUILD_TESTS "build the pure-logic unit tests in tests/" ON)
option(MGMP_LIVE_INSPECT "Build the lab-only read-only local observer into mgmp.dll" OFF)
option(MGMP_LIVE_CONTROL "Build local lab commands into the diagnostic DLL" OFF)
option(MGMP_LOCAL_MENU_PROBE "Test two legacy clients at the main menu over loopback only" OFF)
option(MGMP_LOCAL_HOME_PROBE "Extend the legacy menu probe through one lab home load" OFF)
if(MGMP_LOCAL_HOME_PROBE AND NOT MGMP_LOCAL_MENU_PROBE)
    message(FATAL_ERROR "The local home probe requires MGMP_LOCAL_MENU_PROBE")
endif()
option(MGMP_LAB_PAIR "Build the opt-in Steam lab station bridge" OFF)
if(MGMP_LOCAL_MENU_PROBE AND (NOT MGMP_BUILD_TESTS OR NOT MGMP_LIVE_INSPECT OR MGMP_LAB_PAIR
    OR (MGMP_LIVE_CONTROL AND NOT MGMP_LOCAL_HOME_PROBE)))
    message(FATAL_ERROR "Local probes require tests and inspection, no Steam bridge. Control requires isolated homes.")
endif()
if(MGMP_LAB_PAIR AND NOT (MGMP_BUILD_TESTS AND MGMP_LIVE_INSPECT AND MGMP_LIVE_CONTROL))
    message(FATAL_ERROR "MGMP_LAB_PAIR requires tests, live inspect and live control")
endif()
if(MGMP_LIVE_CONTROL AND NOT MGMP_LIVE_INSPECT)
    message(FATAL_ERROR "MGMP_LIVE_CONTROL requires MGMP_LIVE_INSPECT")
endif()

# third_party/minhook ships its own CMakeLists.txt (BUILD_SHARED_LIBS is OFF
# by default there, which is what we want: a static lib folded into mgmp.dll,
# same as build.ps1 compiling its .c files directly into the DLL link).
add_subdirectory(third_party/minhook)

add_library(mgmp_expedition STATIC
    src/session/mgmp_expedition_cat.cpp
    src/session/mgmp_expedition_store.cpp
    src/session/mgmp_expedition_progress.cpp
    src/session/mgmp_expedition_disk.cpp
    src/session/mgmp_journal.cpp
    src/session/mgmp_resume_wire.cpp
    src/session/mgmp_expedition_model.cpp
    src/session/mgmp_box.cpp
)
target_compile_definitions(mgmp_expedition PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(mgmp_expedition PUBLIC src/net src/session)
target_link_libraries(mgmp_expedition PUBLIC winsqlite3 bcrypt)

add_library(mgmp SHARED
    res/mgmp_dll.rc
    src/core/dllmain.cpp
    src/core/mgmp_hooks.cpp
    src/core/mgmp_log.cpp
    src/core/mgmp_mem.cpp
    src/core/mgmp_rtti.cpp
    src/core/mgmp_config.cpp
    src/core/mgmp_crash.cpp
    src/core/mgmp_gpak.cpp
    src/core/mgmp_sigscan.cpp
    src/core/mgmp_resolve.cpp
    src/determinism/mgmp_turnaction.cpp
    src/determinism/mgmp_ability.cpp
    src/determinism/mgmp_rng.cpp
    src/net/mgmp_net.cpp
    src/net/mgmp_steam.cpp
    src/session/mgmp_lockstep.cpp
    src/session/mgmp_session.cpp
    src/session/mgmp_expedition.cpp
    src/session/mgmp_continuity.cpp
    src/session/mgmp_continue.cpp
    src/session/mgmp_checkpoint.cpp
    src/session/mgmp_follow.cpp
    src/session/mgmp_draft.cpp
    src/session/mgmp_savefile.cpp
    src/session/mgmp_leave.cpp
    src/session/mgmp_catsync.cpp
    src/session/mgmp_invsync.cpp
    src/session/mgmp_runhist.cpp
    src/session/mgmp_aim.cpp
    src/session/mgmp_nodehash.cpp
    src/session/mgmp_choice.cpp
    src/session/mgmp_combatlock.cpp
    src/session/mgmp_cursor.cpp
    src/session/mgmp_overlay.cpp
    src/session/mgmp_house.cpp
    src/session/mgmp_house_physics.cpp
    src/session/mgmp_interstitials.cpp
    src/session/mgmp_prep.cpp
    src/session/mgmp_native_box.cpp
    src/session/mgmp_reload.cpp
    src/ui/mgmp_ui.cpp
    src/ui/mgmp_menu.cpp
    src/ui/mgmp_menu_skin.cpp
    src/ui/mgmp_menu_lobby.cpp
    src/ui/mgmp_menu_party.cpp
    src/ui/mgmp_menu_inspect.cpp
    src/ui/mgmp_menu_rewards.cpp
    src/ui/mgmp_partner_render.cpp
    src/ui/mgmp_gameui.cpp
    # Dear ImGui, compiled straight into mgmp.dll -- same rule as minhook and
    # stb_image: the payload runs inside the game's process and cannot pull in
    # a second DLL that would have to be shipped and found beside it.
    #
    # The backends are win32 + opengl3, NOT sdl3. Every SDL symbol here is a
    # thunk through the SDL_DYNAPI table whose static target is the stub that
    # gets replaced at init, so the SDL3 backend's forty-odd direct SDL_* calls
    # would each need a slot RVA decoded by hand -- see the header note in
    # src/ui/mgmp_ui.h. imgui_impl_opengl3 carries its own GL loader
    # (imgui_impl_opengl3_loader.h, LoadLibraryA("opengl32.dll") +
    # wglGetProcAddress), so it needs no GL import library either, and both
    # backends declare gdi32/dwmapi themselves via #pragma comment(lib).
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_win32.cpp
    third_party/imgui/backends/imgui_impl_opengl3.cpp
)
set_target_properties(mgmp PROPERTIES OUTPUT_NAME "mgmp" PREFIX "")
target_compile_definitions(mgmp PRIVATE
    WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS NOMINMAX
)
target_compile_options(mgmp PRIVATE /W3)
set_source_files_properties(src/ui/mgmp_ui.cpp src/ui/mgmp_menu.cpp src/ui/mgmp_menu_skin.cpp src/ui/mgmp_partner_render.cpp
    src/ui/mgmp_menu_lobby.cpp src/ui/mgmp_menu_party.cpp src/ui/mgmp_menu_inspect.cpp src/ui/mgmp_menu_rewards.cpp
    PROPERTIES COMPILE_OPTIONS "/utf-8")
# Flat quoted includes (#include "mgmp_hooks.h") resolve across folders via
# these four dirs, so moving a file between layers never touches an #include.
target_include_directories(mgmp PRIVATE
    src/core src/determinism src/net src/session src/ui
    # stb_image.h, header-only; the implementation is compiled into
    # mgmp_overlay.cpp, which is the only translation unit that decodes a PNG.
    third_party
    # imgui.h and "backends/imgui_impl_*.h" -- the backends are included with
    # their directory prefix so this one entry covers both.
    third_party/imgui
)
target_link_libraries(mgmp PRIVATE minhook kernel32 user32 shell32 mgmp_expedition)
if(MGMP_LIVE_INSPECT)
    target_include_directories(mgmp PRIVATE lab)
    target_include_directories(mgmp_expedition PRIVATE lab)
    target_compile_definitions(mgmp_expedition PUBLIC MGMP_GEAR_EVIDENCE)
    target_sources(mgmp PRIVATE lab/mgmp_inspect.cpp lab/mgmp_inspect_battle.cpp
        lab/mgmp_inspect_bar.cpp
        lab/mgmp_inspect_level.cpp
        lab/mgmp_inspect_targets.cpp
        lab/mgmp_inspect_map.cpp
        lab/mgmp_inspect_prep.cpp)
    target_compile_definitions(mgmp PRIVATE MGMP_LIVE_INSPECT)
    target_link_libraries(mgmp PRIVATE advapi32)
endif()
if(MGMP_LIVE_CONTROL)
    target_sources(mgmp PRIVATE lab/mgmp_control.cpp lab/mgmp_control_box.cpp
        lab/mgmp_control_prep.cpp lab/mgmp_control_battle.cpp
        lab/mgmp_control_targets.cpp)
    target_compile_definitions(mgmp PRIVATE MGMP_LIVE_CONTROL)
endif()

if(MGMP_LAB_PAIR)
    target_sources(mgmp PRIVATE lab/mgmp_pair.cpp)
    target_compile_definitions(mgmp PRIVATE MGMP_LAB_PAIR)
endif()

add_library(mgmp_update STATIC loader/mgmp_update.cpp)
target_include_directories(mgmp_update PRIVATE src/core third_party PUBLIC loader)
target_compile_options(mgmp_update PRIVATE /utf-8 /W3)
target_compile_definitions(mgmp_update PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(mgmp_update PUBLIC winhttp bcrypt user32 shell32 version)
add_executable(mgmp_loader loader/mgmp_loader.cpp res/mgmp_loader.rc)
target_compile_definitions(mgmp_loader PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(mgmp_loader PRIVATE /W3)
# third_party for json.hpp: the loader parses mgmp.json for the game path,
# which is the one setting it needs and the DLL cannot supply.
target_include_directories(mgmp_loader PRIVATE src/core third_party)
target_link_libraries(mgmp_loader PRIVATE kernel32 user32 advapi32 shell32 mgmp_update)
if(MGMP_LOCAL_MENU_PROBE)
    target_compile_definitions(mgmp PRIVATE MGMP_LOCAL_MENU_PROBE)
    target_compile_definitions(mgmp_loader PRIVATE MGMP_LOCAL_MENU_PROBE)
    if(MGMP_LOCAL_HOME_PROBE)
        target_compile_definitions(mgmp PRIVATE MGMP_LOCAL_HOME_PROBE)
        if(MGMP_LIVE_CONTROL)
            target_sources(mgmp PRIVATE lab/mgmp_local_pause.cpp lab/mgmp_local_event.cpp lab/mgmp_local_resume.cpp)
            target_link_libraries(mgmp PRIVATE iphlpapi ws2_32)
        endif()
    endif()
endif()

# Ship a default config next to mgmp_loader.exe, but never clobber one the user
# has since edited (game, net.role, net.control) -- same rule build.ps1 followed.
add_custom_command(TARGET mgmp_loader POST_BUILD
    COMMAND ${CMAKE_COMMAND}
            "-DSRC=${CMAKE_SOURCE_DIR}/mgmp.json.template"
            "-DDST=$<TARGET_FILE_DIR:mgmp_loader>/mgmp.json"
            -P "${CMAKE_SOURCE_DIR}/cmake/copy_if_missing.cmake"
)

add_executable(mgmp_recover tools/mgmp_recover.cpp)
target_compile_definitions(mgmp_recover PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(mgmp_recover PRIVATE /utf-8 /W3)
target_include_directories(mgmp_recover PRIVATE third_party)
target_link_libraries(mgmp_recover PRIVATE mgmp_expedition bcrypt advapi32 user32 shell32)

if(MGMP_BUILD_TESTS)
    add_executable(mgmp_preflight WIN32 tools/mgmp_preflight.cpp res/mgmp_preflight.rc)
    target_compile_definitions(mgmp_preflight PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_include_directories(mgmp_preflight PRIVATE third_party)
    target_link_libraries(mgmp_preflight PRIVATE mgmp_expedition bcrypt advapi32 user32 shell32)
    if(NOT MGMP_LOCAL_MENU_PROBE AND MGMP_LIVE_INSPECT AND (NOT MGMP_LIVE_CONTROL OR MGMP_LAB_PAIR))
        add_executable(mgmp_station WIN32 tools/mgmp_preflight.cpp tools/mgmp_ctl_live.cpp)
        target_compile_definitions(mgmp_station PRIVATE MGMP_LAB_STATION UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_compile_options(mgmp_station PRIVATE /utf-8 /W3)
        target_include_directories(mgmp_station PRIVATE third_party src/session src/core lab)
        target_link_libraries(mgmp_station PRIVATE mgmp_expedition bcrypt advapi32 user32 shell32)
        add_library(mgmp_station_update STATIC tools/mgmp_station_update.cpp tools/mgmp_station_download.cpp)
        target_include_directories(mgmp_station_update PUBLIC tools PRIVATE third_party src/core)
        target_link_libraries(mgmp_station_update PUBLIC mgmp_update)
        target_link_libraries(mgmp_station PRIVATE mgmp_station_update)
        if(MGMP_LAB_PAIR)
            target_sources(mgmp_station PRIVATE tools/mgmp_lab_rpc.cpp tools/mgmp_pair_client.cpp
                tools/mgmp_ctl_control.cpp)
            target_compile_definitions(mgmp_station PRIVATE MGMP_LAB_PAIR)
        endif()
        add_executable(mgmp_test WIN32 tools/mgmp_test.cpp)
        target_include_directories(mgmp_test PRIVATE src/core)
        target_link_libraries(mgmp_test PRIVATE mgmp_station_update)
        foreach(t mgmp_station_update mgmp_test)
            target_compile_definitions(${t} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
            target_compile_options(${t} PRIVATE /utf-8 /W3)
        endforeach()
    endif()
    enable_testing()
    if(TARGET mgmp_station)
        add_test(NAME test_station_guard COMMAND mgmp_station --self-test)
    endif()
    add_subdirectory(tests)
endif()
