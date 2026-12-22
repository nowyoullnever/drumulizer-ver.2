cmake_minimum_required(VERSION 3.22)
project(DrumulizerV2 VERSION 2.0.0 LANGUAGES CXX)

enable_testing()

# Preserved read-only reference Lab (Fuzzy STN double baseline)
add_subdirectory(Drumulizer-DSP)

# Preserved product boundary contract test
add_executable(contract_tests examples/contract_tests.cpp)
target_link_libraries(contract_tests PRIVATE drum_lab)
target_compile_features(contract_tests PRIVATE cxx_std_20)
add_test(NAME product_contracts COMMAND contract_tests)

# Helper function for strict warnings and UTF-8 source handling
function(d2_configure_target target)
  target_compile_features(${target} PUBLIC cxx_std_20)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /fp:precise /utf-8)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endfunction()

# native/core: zero UI/device dependency
add_library(d2_core STATIC native/core/core.cpp native/core/sha256.cpp)
target_include_directories(d2_core PUBLIC native/core)
target_link_libraries(d2_core PUBLIC drum_lab)
d2_configure_target(d2_core)

# native/io: WAV streaming reader/writer & resampler
add_library(d2_io STATIC native/io/wav.cpp)
target_include_directories(d2_io PUBLIC native/io)
target_link_libraries(d2_io PUBLIC d2_core)
d2_configure_target(d2_io)

# native/rhythm: independent PD rhythm catalog, exact integer timing, MIDI export
add_library(d2_rhythm STATIC native/rhythm/rhythm.cpp)
target_include_directories(d2_rhythm PUBLIC native/rhythm)
target_link_libraries(d2_rhythm PUBLIC d2_core)
d2_configure_target(d2_rhythm)

# native/analysis: scan, deterministic IDs, flux, TargetAnalysis boundary
add_library(d2_analysis STATIC native/analysis/analysis.cpp)
target_include_directories(d2_analysis PUBLIC native/analysis)
target_link_libraries(d2_analysis PUBLIC d2_io)
d2_configure_target(d2_analysis)

# native/rendering: PreparedShot, A/B/C/D, Material XY, RESYNTH, KIT export
add_library(d2_rendering STATIC native/rendering/rendering.cpp native/rendering/shot_shape.cpp native/rendering/shot_imprint.cpp)
target_include_directories(d2_rendering PUBLIC native/rendering)
target_link_libraries(d2_rendering PUBLIC d2_analysis)
d2_configure_target(d2_rendering)

# native/session: serialized revisions, cancel tokens, LRU cache, Undo/Redo
add_library(d2_session STATIC native/session/session.cpp)
target_include_directories(d2_session PUBLIC native/session)
target_link_libraries(d2_session PUBLIC d2_rendering)
d2_configure_target(d2_session)

# native/application: shared DRUMULIZE loop, ActiveKit, session JSON, bundle export
add_library(d2_app STATIC native/application/app_service.cpp native/application/preparation.cpp)
target_include_directories(d2_app PUBLIC native/application)
target_link_libraries(d2_app PUBLIC d2_session d2_rhythm)
d2_configure_target(d2_app)

# native/device: header-only lock-free SPSC PlaybackBridge & LoopPlaybackEngine
add_library(d2_device INTERFACE)
target_include_directories(d2_device INTERFACE native/device)

# native/cli: drumulizer-lab CLI
add_executable(drumulizer-lab native/cli/main.cpp)
target_link_libraries(drumulizer-lab PRIVATE d2_app d2_device)
if(WIN32)
  target_link_libraries(drumulizer-lab PRIVATE psapi shell32)
endif()
d2_configure_target(drumulizer-lab)
add_custom_command(TARGET drumulizer-lab POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:drumulizer-lab>/resources")

# native/tests: comprehensive P1-P4 + device suite
add_executable(v2_tests native/tests/v2_tests.cpp)
target_link_libraries(v2_tests PRIVATE d2_app d2_device)
d2_configure_target(v2_tests)
add_test(NAME v2_engine_tests COMMAND v2_tests)

# native/tests: v2 product contract & regression suite (FIX-01..08, M1..M3)
add_executable(product_tests native/tests/product_tests.cpp)
target_link_libraries(product_tests PRIVATE d2_app d2_device)
d2_configure_target(product_tests)
add_custom_command(TARGET product_tests POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:product_tests>/resources")
add_test(NAME v2_product_tests COMMAND product_tests
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

# native/tests: UI policy, localization, drop routing & ink constants (non-GUI)
add_executable(ui_policy_tests native/tests/UiTests.cpp)
target_include_directories(ui_policy_tests PRIVATE native/ui)
target_link_libraries(ui_policy_tests PRIVATE d2_core)
d2_configure_target(ui_policy_tests)
add_test(NAME v2_ui_policy COMMAND ui_policy_tests)

# native/tests: stability regression suite (EOF, queues, crossfade, 96kHz, policies, LRU, range)
add_executable(stability_tests native/tests/stability_tests.cpp)
target_include_directories(stability_tests PRIVATE native/ui)
target_link_libraries(stability_tests PRIVATE d2_app d2_device)
d2_configure_target(stability_tests)
add_test(NAME v2_stability_tests COMMAND stability_tests)

add_executable(sound_p0_tests native/tests/sound_p0_tests.cpp)
target_link_libraries(sound_p0_tests PRIVATE d2_app)
d2_configure_target(sound_p0_tests)
add_test(NAME v2_sound_p0 COMMAND sound_p0_tests)

add_executable(sound_p1_tests native/tests/sound_p1_tests.cpp)
target_link_libraries(sound_p1_tests PRIVATE d2_app)
d2_configure_target(sound_p1_tests)
add_test(NAME v2_sound_p1 COMMAND sound_p1_tests)

add_executable(sound_p2_smoke native/tests/sound_p2_smoke.cpp)
target_link_libraries(sound_p2_smoke PRIVATE d2_app)
d2_configure_target(sound_p2_smoke)
add_test(NAME v2_sound_p2_smoke COMMAND sound_p2_smoke)

add_executable(sound_p3_smoke native/tests/sound_p3_smoke.cpp)
target_link_libraries(sound_p3_smoke PRIVATE d2_app)
d2_configure_target(sound_p3_smoke)
add_test(NAME v2_sound_p3_smoke COMMAND sound_p3_smoke)

add_executable(sound_p4_smoke native/tests/sound_p4_smoke.cpp)
target_link_libraries(sound_p4_smoke PRIVATE d2_app)
d2_configure_target(sound_p4_smoke)
add_test(NAME v2_sound_p4_smoke COMMAND sound_p4_smoke)

add_executable(sound_p5_smoke native/tests/sound_p5_smoke.cpp)
target_link_libraries(sound_p5_smoke PRIVATE d2_app)
d2_configure_target(sound_p5_smoke)
add_test(NAME v2_sound_p5_smoke COMMAND sound_p5_smoke)

add_executable(sound_p5_5_smoke native/tests/sound_p5_5_smoke.cpp)
target_link_libraries(sound_p5_5_smoke PRIVATE d2_app)
d2_configure_target(sound_p5_5_smoke)
add_test(NAME v2_sound_p5_5_smoke COMMAND sound_p5_5_smoke)

# Optional JUCE 8 Standalone Windows GUI Application (Drumulizer.exe)
set(DRUMULIZER_JUCE_DIR "" CACHE PATH "Path to local JUCE 8 source checkout")
if(DRUMULIZER_JUCE_DIR AND EXISTS "${DRUMULIZER_JUCE_DIR}/CMakeLists.txt")
  add_subdirectory("${DRUMULIZER_JUCE_DIR}" "${CMAKE_BINARY_DIR}/juce" EXCLUDE_FROM_ALL)

  juce_add_gui_app(Drumulizer
    PRODUCT_NAME "Drumulizer"
    COMPANY_NAME "Drumulizer"
    BUNDLE_ID "local.drumulizer.v2"
    VERSION "2.0.0")

  juce_add_binary_data(DrumAssets
    HEADER_NAME DrumAssets.h
    NAMESPACE DrumAssets
    SOURCES design/fonts/DenkiChip.otf)
  target_compile_features(DrumAssets PRIVATE cxx_std_20)

  option(DRUMULIZER_SOUND_P0_GUI_PROBE "Enable the opt-in SOUND-P0 slider latency measurement" OFF)
  if(DRUMULIZER_SOUND_P0_GUI_PROBE)
    set_source_files_properties(native/ui/Main.cpp PROPERTIES COMPILE_DEFINITIONS "D2_SOUND_P0_GUI_PROBE=1")
  endif()

  target_sources(Drumulizer PRIVATE
    native/ui/Main.cpp
    native/ui/MainComponent.cpp
    native/ui/MainComponent.hpp
    native/ui/AudioLoader.cpp
    native/ui/AudioLoader.hpp
    native/ui/PrintLook.hpp
    native/ui/Widgets.hpp
    native/ui/Copy.hpp
    native/ui/ErrorText.hpp
    native/ui/Ink.hpp
    native/ui/StabilityPolicy.hpp
    native/ui/UiPolicy.hpp)

  target_include_directories(Drumulizer PRIVATE native/ui)

  target_compile_definitions(Drumulizer PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:Drumulizer,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:Drumulizer,JUCE_VERSION>"
    JUCE_USE_MP3AUDIOFORMAT=1
    JUCE_USE_FLAC=1
    JUCE_WASAPI=1
    JUCE_DIRECTSOUND=1
    JUCE_STRICT_REFCOUNTEDPOINTER=1)

  target_link_libraries(Drumulizer PRIVATE
    DrumAssets
    d2_app
    d2_device
    juce::juce_gui_basics
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_recommended_config_flags)

  if(MSVC)
    target_compile_options(Drumulizer PRIVATE /utf-8 /fp:precise)
    # Use global CMAKE_MSVC_RUNTIME_LIBRARY (static /MT in release packaging)
  endif()

  add_custom_command(TARGET Drumulizer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
      "${CMAKE_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:Drumulizer>/resources"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Drumulizer>/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CMAKE_SOURCE_DIR}/design/fonts/OFL.txt"
      "$<TARGET_FILE_DIR:Drumulizer>/licenses/Denki-OFL.txt")
endif()
