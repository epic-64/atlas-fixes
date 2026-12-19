cmake_minimum_required(VERSION 3.24)
project(atlas_fixes VERSION 0.1.0 LANGUAGES C CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "atlas-fixes must be built with MSVC for x64 (the game is a 64-bit MSVC binary).")
endif()

# 23 maps to /std:c++latest on MSVC 19.29, which is where VS 2019 enables <format>.
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: the DLL must not depend on a redistributable being installed.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Folder containing AtlasGame.exe; the `deploy` target copies the DLL there.
set(ATLAS_GAME_BIN "E:/SteamBlitz/steamapps/common/ATLAS/ShooterGame/Binaries/Win64"
    CACHE PATH "Folder containing AtlasGame.exe")

include(FetchContent)
# SOURCE_SUBDIR points nowhere so only the sources are fetched; we build them ourselves.
FetchContent_Declare(minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG v1.3.3
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR _none)
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.0
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR _none)
# Lucide icon font (ISC license), embedded into the DLL as a resource.
FetchContent_Declare(lucide
    URL https://registry.npmjs.org/lucide-static/-/lucide-static-1.89.0.tgz
    URL_HASH SHA256=48d3567cd108d28ce6ac71d088d68e5e9aa672eb46443d66c62d736db620b606
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _none)
FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _none)
FetchContent_MakeAvailable(minhook imgui lucide json)

set(LUCIDE_TTF "${lucide_SOURCE_DIR}/font/lucide.ttf")
configure_file(src/resources.rc.in "${CMAKE_CURRENT_BINARY_DIR}/resources.rc" @ONLY)
configure_file(src/version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/version.rc" @ONLY)

add_library(minhook STATIC
    ${minhook_SOURCE_DIR}/src/buffer.c
    ${minhook_SOURCE_DIR}/src/hook.c
    ${minhook_SOURCE_DIR}/src/trampoline.c
    ${minhook_SOURCE_DIR}/src/hde/hde64.c)
target_include_directories(minhook PUBLIC ${minhook_SOURCE_DIR}/include)

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)

add_library(atlas_fixes SHARED
    src/dllmain.cpp
    src/proxy/version_proxy.cpp
    src/proxy/version.def
    src/core/config.cpp
    src/core/log.cpp
    src/core/pdb.cpp
    src/core/save_backup.cpp
    src/core/hooks.cpp
    src/core/http.cpp
    src/core/secrets.cpp
    src/talk/audio.cpp
    src/talk/services.cpp
    src/talk/talk.cpp
    src/game/crew.cpp
    src/game/climb.cpp
    src/game/footpath.cpp
    src/game/party.cpp
    src/game/creature_tag.cpp
    src/game/costs.cpp
    src/game/survival.cpp
    src/game/safe_read.cpp
    src/game/ue.cpp
    src/game/state.cpp
    src/game/grass.cpp
    src/game/knockout.cpp
    src/game/ladders.cpp
    src/game/vanilla_hud.cpp
    src/game/hub.cpp
    src/game/host.cpp
    src/game/options.cpp
    src/game/widgets.cpp
    src/game/option_list.cpp
    src/game/rules.cpp
    src/game/skills.cpp
    src/game/atlas.cpp
    src/game/world_map.cpp
    src/game/inventory.cpp
    src/game/ship.cpp
    src/game/canvas_text.cpp
    src/game/wild_levels.cpp
    src/game/free_camera.cpp
    src/game/ship_sway.cpp
    src/game/helm.cpp
    src/game/preload.cpp
    src/game/rigging.cpp
    src/game/ship_spots.cpp
    src/game/pirates.cpp
    src/game/camps.cpp
    src/game/skeleton_camps.cpp
    src/game/shipyards.cpp
    src/game/save_guard.cpp
    src/core/crash_log.cpp
    src/game/weapon_harvest.cpp
    src/game/meals.cpp
    src/game/field_repair.cpp
    src/game/hotkeys.cpp
    src/game/knockback.cpp
    src/render/fonts.cpp
    src/render/game_textures.cpp
    src/render/hud.cpp
    src/render/hub_bar.cpp
    src/render/inventory_screen.cpp
    src/render/map_tiles.cpp
    src/render/atlas_screen.cpp
    src/render/screen_kit.cpp
    src/render/skill_chart.cpp
    src/render/skill_tree.cpp
    src/render/skills_screen.cpp
    src/render/controls.cpp
    src/render/options_screen.cpp
    src/render/start_screen.cpp
    src/render/overlay.cpp
    src/render/panels.cpp
    src/render/talk_view.cpp
    src/render/world_text.cpp
    src/render/creature_tag_view.cpp
    src/render/ui_kit.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/resources.rc"
    "${CMAKE_CURRENT_BINARY_DIR}/version.rc")
target_include_directories(atlas_fixes PRIVATE src ${json_SOURCE_DIR}/include)
target_compile_definitions(atlas_fixes PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
set_source_files_properties(src/dllmain.cpp PROPERTIES COMPILE_DEFINITIONS "ATLAS_FIXES_VERSION=\"${PROJECT_VERSION}\"")
target_compile_options(atlas_fixes PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(atlas_fixes PRIVATE minhook imgui d3d11 dxgi dbghelp windowscodecs ole32 winhttp winmm)
set_target_properties(atlas_fixes PROPERTIES OUTPUT_NAME version)

# Offscreen HUD preview: renders src/render/hud.cpp over a screenshot into a PNG.
add_executable(hud_preview
    tools/hud_preview/main.cpp
    src/core/config.cpp
    src/core/log.cpp
    src/game/option_list.cpp
    src/game/rules.cpp
    src/game/world_map.cpp
    src/render/fonts.cpp
    src/render/hud.cpp
    src/render/hub_bar.cpp
    src/render/inventory_screen.cpp
    src/render/map_tiles.cpp
    src/render/atlas_screen.cpp
    src/render/screen_kit.cpp
    src/render/skill_chart.cpp
    src/render/skill_tree.cpp
    src/render/skills_screen.cpp
    src/render/controls.cpp
    src/render/options_screen.cpp
    src/render/start_screen.cpp
    src/render/talk_view.cpp
    src/render/world_text.cpp
    src/render/creature_tag_view.cpp
    src/render/ui_kit.cpp
    tools/hud_preview/canvas_text_stub.cpp
    tools/hud_preview/game_textures_stub.cpp
    tools/hud_preview/inventory_stub.cpp
    tools/hud_preview/hub_stub.cpp
    tools/hud_preview/skills_sample.cpp
    tools/hud_preview/skills_stub.cpp
    tools/hud_preview/atlas_sample.cpp
    tools/hud_preview/options_sample.cpp
    tools/hud_preview/start_sample.cpp
    tools/hud_preview/storage_sample.cpp
    tools/hud_preview/crew_mock.cpp
    tools/hud_preview/talk_stub.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/resources.rc")
target_include_directories(hud_preview PRIVATE src)
target_compile_definitions(hud_preview PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(hud_preview PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(hud_preview PRIVATE imgui d3d11 windowscodecs ole32)

# Talks to a made-up crew from the command line, to try voices and answers without the game.
add_executable(talk_test
    tools/talk_test/main.cpp
    src/core/config.cpp
    src/core/http.cpp
    src/core/log.cpp
    src/core/secrets.cpp
    src/talk/audio.cpp
    src/talk/services.cpp
    src/talk/talk.cpp)
target_include_directories(talk_test PRIVATE src ${json_SOURCE_DIR}/include)
target_compile_definitions(talk_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(talk_test PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(talk_test PRIVATE winhttp winmm)

add_custom_target(deploy
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:atlas_fixes> "${ATLAS_GAME_BIN}/version.dll"
    DEPENDS atlas_fixes
    COMMENT "Copying version.dll into ${ATLAS_GAME_BIN}")

# The zip for a GitHub release, in build/release: the DLL, how to install it, and the licences.
set(RELEASE_NAME "atlas-fixes-${PROJECT_VERSION}")
add_custom_target(release_zip
    COMMAND ${CMAKE_COMMAND}
        "-DDLL=$<TARGET_FILE:atlas_fixes>"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/release"
        "-DNAME=${RELEASE_NAME}"
        "-DVERSION=${PROJECT_VERSION}"
        "-DMINHOOK=${minhook_SOURCE_DIR}/LICENSE.txt"
        "-DIMGUI=${imgui_SOURCE_DIR}/LICENSE.txt"
        "-DLUCIDE=${lucide_SOURCE_DIR}/LICENSE"
        "-DJSON=${json_SOURCE_DIR}/LICENSE.MIT"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/release/make_zip.cmake"
    DEPENDS atlas_fixes
    COMMENT "Building ${RELEASE_NAME}.zip"
    VERBATIM)
