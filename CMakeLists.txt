cmake_minimum_required(VERSION 3.20)
project(DrumulizerV2 VERSION 0.1.0 LANGUAGES CXX)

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

# native/io: WAV reader/writer & resampler
add_library(d2_io STATIC native/io/wav.cpp)
target_include_directories(d2_io PUBLIC native/io)
target_link_libraries(d2_io PUBLIC d2_core)
d2_configure_target(d2_io)

# native/analysis: scan, deterministic IDs, flux, TargetAnalysis boundary
add_library(d2_analysis STATIC native/analysis/analysis.cpp)
target_include_directories(d2_analysis PUBLIC native/analysis)
target_link_libraries(d2_analysis PUBLIC d2_io)
d2_configure_target(d2_analysis)

# native/rendering: A/B/C/D, audition match, Material XY, RESYNTH, KIT export
add_library(d2_rendering STATIC native/rendering/rendering.cpp)
target_include_directories(d2_rendering PUBLIC native/rendering)
target_link_libraries(d2_rendering PUBLIC d2_analysis)
d2_configure_target(d2_rendering)

# native/session: serialized revisions, cancel tokens, LRU cache, Undo/Redo
add_library(d2_session STATIC native/session/session.cpp)
target_include_directories(d2_session PUBLIC native/session)
target_link_libraries(d2_session PUBLIC d2_rendering)
d2_configure_target(d2_session)

# native/device: header-only lock-free SPSC PlaybackBridge
add_library(d2_device INTERFACE)
target_include_directories(d2_device INTERFACE native/device)

# native/cli: drumulizer-lab CLI
add_executable(drumulizer-lab native/cli/main.cpp)
target_link_libraries(drumulizer-lab PRIVATE d2_session d2_device)
if(WIN32)
  target_link_libraries(drumulizer-lab PRIVATE psapi shell32)
endif()
d2_configure_target(drumulizer-lab)

# native/tests: comprehensive P1-P4 + device suite
add_executable(v2_tests native/tests/v2_tests.cpp)
target_link_libraries(v2_tests PRIVATE d2_session d2_device)
d2_configure_target(v2_tests)
add_test(NAME v2_engine_tests COMMAND v2_tests)
