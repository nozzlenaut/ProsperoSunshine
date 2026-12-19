
cmake_minimum_required(VERSION 3.2)

set(CMAKE_CXX_STANDARD 17)

add_library(chiaki-jni SHARED
        src/main/cpp/chiaki-jni.c
        src/main/cpp/log.h
        src/main/cpp/log.c
        src/main/cpp/video-decoder.h
        src/main/cpp/video-decoder.c
        src/main/cpp/audio-decoder.h
        src/main/cpp/audio-decoder.c
        src/main/cpp/audio-output.h
        src/main/cpp/audio-output.cpp
        src/main/cpp/circular-fifo.hpp)
target_link_libraries(chiaki-jni chiaki-lib)

find_library(ANDROID_LIB_LOG log)
find_library(ANDROID_LIB_MEDIANDK mediandk)
find_library(ANDROID_LIB_ANDROID android)
# API 30 frame-rate hints are exported by libnativewindow, not libandroid.
find_library(ANDROID_LIB_NATIVEWINDOW nativewindow)
target_link_libraries(chiaki-jni "${ANDROID_LIB_LOG}" "${ANDROID_LIB_MEDIANDK}" "${ANDROID_LIB_ANDROID}" "${ANDROID_LIB_NATIVEWINDOW}")

add_subdirectory(src/main/cpp/oboe)
# The pinned Oboe version predates NDK r29's Clang. Replace deprecated -Ofast
# with its equivalent flags and keep warnings visible (but not fatal) in Oboe.
# Warnings in our own JNI and protocol code are unaffected.
get_target_property(OBOE_OPTIONS oboe COMPILE_OPTIONS)
if(OBOE_OPTIONS)
    list(FIND OBOE_OPTIONS "-Ofast" OBOE_OFAST_INDEX)
    if(NOT OBOE_OFAST_INDEX EQUAL -1)
        list(REMOVE_ITEM OBOE_OPTIONS "-Ofast")
        list(APPEND OBOE_OPTIONS "-O3" "-ffast-math")
    endif()
    list(REMOVE_ITEM OBOE_OPTIONS "-Werror")
    set_target_properties(oboe PROPERTIES COMPILE_OPTIONS "${OBOE_OPTIONS}")
endif()
target_link_libraries(chiaki-jni oboe)
