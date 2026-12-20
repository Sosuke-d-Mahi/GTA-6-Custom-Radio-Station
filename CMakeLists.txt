cmake_minimum_required(VERSION 3.24)
project(Gta6CustomRadio LANGUAGES C CXX RC)

# VISE SDK: installed package (CMAKE_PREFIX_PATH) or a VISE checkout (VISE_ROOT).
set(VISE_ROOT "" CACHE PATH "Path to a VISE repository checkout")
find_package(VISE 0.1 CONFIG QUIET)
if(NOT TARGET vise::sdk_cpp)
    if(NOT EXISTS "${VISE_ROOT}/sdk/include/vise_game.hpp")
        message(FATAL_ERROR "VISE SDK not found. Pass -DCMAKE_PREFIX_PATH=<sdk-install> or -DVISE_ROOT=<VISE checkout>.")
    endif()
    add_library(vise_sdk_local INTERFACE)
    target_include_directories(vise_sdk_local INTERFACE "${VISE_ROOT}/sdk/include")
    target_compile_features(vise_sdk_local INTERFACE cxx_std_20)
    add_library(vise::sdk_cpp ALIAS vise_sdk_local)
endif()

# Rust static library: only the native pause sidebar and Settings widgets.
# Keep its CRT and target identical to the x64 VISE plugin.
find_program(CARGO_EXE cargo REQUIRED)
set(native_ui "${CMAKE_CURRENT_SOURCE_DIR}/third_party/radio-native")
set(native_target "${CMAKE_CURRENT_BINARY_DIR}/radio-native")
set(native_lib "${native_target}/x86_64-pc-windows-msvc/release/radio_native.lib")
add_custom_command(OUTPUT "${native_lib}"
    COMMAND "${CMAKE_COMMAND}" -E env "RUSTFLAGS=-C target-feature=+crt-static"
        "${CARGO_EXE}" build --manifest-path "${native_ui}/Cargo.toml" --locked --release
        --target-dir "${native_target}" --target x86_64-pc-windows-msvc
    DEPENDS "${native_ui}/Cargo.toml" "${native_ui}/Cargo.lock" "${native_ui}/src/lib.rs"
        "${native_ui}/src/native_screen.rs" "${native_ui}/src/pause_entries.rs" "${native_ui}/src/host.rs"
    VERBATIM)
add_custom_target(radio_native_build DEPENDS "${native_lib}")
add_library(radio_native STATIC IMPORTED)
set_target_properties(radio_native PROPERTIES IMPORTED_LOCATION "${native_lib}")
add_dependencies(radio_native radio_native_build)
target_link_libraries(radio_native INTERFACE ws2_32 userenv bcrypt ntdll advapi32 synchronization)

# MinHook v1.3.4, pinned x64 sources (license in third_party/minhook).
add_library(radio_pause_reader STATIC third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c third_party/minhook/src/trampoline.c third_party/minhook/src/hde/hde64.c)
target_include_directories(radio_pause_reader PUBLIC third_party/minhook/include)
set_target_properties(radio_pause_reader PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")

# The repo's own decoders (dr_mp3 / dr_flac / dr_wav / stb_vorbis), compiled as C.
add_library(gta6fm_decoders STATIC src/decoders_impl.c src/vorbis_impl.c)
if(MSVC)
    target_compile_options(gta6fm_decoders PRIVATE /W0)
    target_compile_definitions(gta6fm_decoders PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_library(gta6-custom-radio MODULE src/menu_ui.cpp src/menu_settings.cpp src/plugin.cpp src/menu_pause_row.cpp src/custom_logo.cpp src/logo_off.cpp src/radio_engine.cpp src/tags.cpp src/wheel_probe.cpp src/wheel_inject.cpp src/text_hook.cpp src/meta_hook.cpp src/song_hook.cpp src/overlay.cpp src/radio_volume_hook.cpp src/radio_objects.cpp src/game_audio.cpp src/ds_pad.cpp src/spotify_capture.cpp src/youtube.cpp src/phone_bridge.cpp src/plex.cpp src/server_music.cpp src/subsonic.cpp src/spotify.cpp src/apple_music.cpp src/apple_uia.cpp src/world_mix.cpp src/loudness.cpp src/level.cpp src/mf_audio.cpp src/shell_tags.cpp src/lyrics.cpp src/cover_art.cpp)
# Ship the station artwork inside the ASI, never over a user's logo.png.
configure_file(src/custom_logo.rc.in custom_logo.rc @ONLY)
target_sources(gta6-custom-radio PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/custom_logo.rc")
target_link_libraries(gta6-custom-radio PRIVATE vise::sdk_cpp radio_native radio_pause_reader gta6fm_decoders winmm winhttp ws2_32 bcrypt normaliz ole32 gdi32 user32 windowsapp windowscodecs oleaut32 d3d11 dxgi mfplat mfreadwrite mfuuid propsys shell32)
target_compile_features(gta6-custom-radio PRIVATE cxx_std_20)
target_compile_definitions(gta6-custom-radio PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
set_target_properties(gta6-custom-radio PROPERTIES
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    PREFIX ""
    SUFFIX ".asi"
    MSVC_RUNTIME_LIBRARY "MultiThreaded"   # static CRT: no VC++ redist needed
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules")
set_target_properties(gta6fm_decoders PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
# The native Settings pane runs inside the plugin. No desktop menu executable is needed.
if(MSVC)
    target_compile_options(gta6-custom-radio PRIVATE /W3 /permissive- /utf-8)
endif()

# Test the packaged binary against the stable runner ABI, independently of game startup.
add_executable(gta6cr_vise_abi EXCLUDE_FROM_ALL tests/vise_abi_test.cpp)
target_link_libraries(gta6cr_vise_abi PRIVATE vise::sdk_cpp)

# Optional offline integration harness. Does not load the game or run YouTube tools.
get_target_property(menu_test_sources gta6-custom-radio SOURCES)
list(REMOVE_ITEM menu_test_sources src/plugin.cpp)
add_executable(gta6cr_menu_integration EXCLUDE_FROM_ALL tests/menu_integration_test.cpp ${menu_test_sources})
get_target_property(menu_test_libs gta6-custom-radio LINK_LIBRARIES)
# The worker test supplies a timed silent output and a local stand-in for a cached remote song.
list(REMOVE_ITEM menu_test_sources src/radio_engine.cpp)
add_executable(gta6cr_playback_tests EXCLUDE_FROM_ALL tests/playback_test.cpp ${menu_test_sources})
foreach(t gta6cr_menu_integration gta6cr_playback_tests)
    target_link_libraries(${t} PRIVATE ${menu_test_libs})
    target_compile_features(${t} PRIVATE cxx_std_20)
    target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    set_target_properties(${t} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
    if(MSVC)
        target_compile_options(${t} PRIVATE /utf-8)
    endif()
endforeach()
