cmake_minimum_required(VERSION 3.22.1)
project(emugunvr C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(native_app_glue STATIC
    ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
target_include_directories(native_app_glue PUBLIC
    ${ANDROID_NDK}/sources/android/native_app_glue)

find_package(OpenXR REQUIRED CONFIG)

add_library(emugunvr SHARED
    main.cpp
    xr_app.cpp
    gfx.cpp
    scene.cpp
    text.cpp
    retro_host.cpp
    audio.cpp
    panel.cpp
    library.cpp
    storage.cpp
    net.cpp
    upscale.cpp
    shader_preset.cpp
    settings.cpp)

target_include_directories(emugunvr PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

target_compile_definitions(emugunvr PRIVATE XR_USE_PLATFORM_ANDROID XR_USE_GRAPHICS_API_OPENGL_ES)
# The CI build number, shown in the menu title so it's clear which build is installed.
if(DEFINED ENV{GITHUB_RUN_NUMBER})
    target_compile_definitions(emugunvr PRIVATE EMUGUN_BUILD="$ENV{GITHUB_RUN_NUMBER}")
endif()
target_compile_options(emugunvr PRIVATE -O2 -Wall -Wno-unused-parameter -Wno-missing-field-initializers)

# Keep ANativeActivity_onCreate from being stripped.
set_target_properties(emugunvr PROPERTIES LINK_FLAGS "-u ANativeActivity_onCreate")

target_link_libraries(emugunvr
    native_app_glue
    OpenXR::openxr_loader
    android
    log
    EGL
    GLESv3
    aaudio
    dl)
