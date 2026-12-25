cmake_minimum_required(VERSION 3.21)

project(cairn_xbox VERSION 0.1.0 LANGUAGES CXX)

add_library(cairn_core STATIC
    src/guest_memory.cpp
    src/reader.cpp
    src/xbe.cpp
    src/xiso.cpp
    src/vfs.cpp
    src/inspect.cpp
    src/loader.cpp
    src/x86.cpp
    src/block_cache.cpp
    src/kernel_hle.cpp
    src/runtime.cpp
    src/savestate.cpp
    src/audio.cpp
    src/input.cpp
    src/display.cpp
    src/nv2a.cpp
    src/nv2a_pgraph.cpp
    src/nv2a_combiner.cpp
    src/nv2a_gpu_drawlist.cpp
    src/mcpx_apu.cpp
    src/video_settings.cpp
)

target_include_directories(cairn_core PUBLIC include)
target_compile_features(cairn_core PUBLIC cxx_std_20)
set_target_properties(cairn_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(ANDROID)
    add_library(cairn_android SHARED src/android_jni.cpp)
    target_link_libraries(cairn_android PRIVATE cairn_core android log)
    # Phase 16: the Android debug variant compiled the native code with the
    # CMake Debug flags (-O0, no optimisation) while every host benchmark runs
    # at -O2. The Phase-15 APK's arm64 library showed the unoptimised call
    # pattern (e.g. a per-pixel memcpy call inside the triangle loop). Force
    # -O2 for the ARM libraries so the Galaxy A15 runs optimised code.
    target_compile_options(cairn_core PRIVATE -O2)
    target_compile_options(cairn_android PRIVATE -O2)
else()
    add_executable(cairn src/main.cpp)
    target_link_libraries(cairn PRIVATE cairn_core)

    enable_testing()
    add_executable(cairn_tests tests/cairn_tests.cpp)
    target_link_libraries(cairn_tests PRIVATE cairn_core)
    # Absolute path to the self-authored synthetic fixtures (tests/fixtures/*.xbe)
    # so the test binary finds them no matter which directory it runs from.
    target_compile_definitions(cairn_tests PRIVATE
        CAIRN_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_test(NAME cairn_tests COMMAND cairn_tests)

    # Run the tests whenever the test binary is built so regressions surface
    # during the normal desktop build even when ctest is not invoked separately.
    add_custom_command(TARGET cairn_tests POST_BUILD
        COMMAND $<TARGET_FILE:cairn_tests>
        COMMENT "Running cairn_tests"
    )
endif()
