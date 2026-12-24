cmake_minimum_required(VERSION 3.21)

project(cairn_xbox VERSION 0.1.0 LANGUAGES CXX)

add_library(cairn_core STATIC
    src/guest_memory.cpp
)

target_include_directories(cairn_core PUBLIC include)
target_compile_features(cairn_core PUBLIC cxx_std_20)
set_target_properties(cairn_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(ANDROID)
    add_library(cairn_android SHARED src/android_jni.cpp)
    target_link_libraries(cairn_android PRIVATE cairn_core android log)
else()
    add_executable(cairn src/main.cpp)
    target_link_libraries(cairn PRIVATE cairn_core)
endif()
