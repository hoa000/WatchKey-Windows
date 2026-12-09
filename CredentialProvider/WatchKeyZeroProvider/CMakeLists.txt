cmake_minimum_required(VERSION 3.20)
project(WatchKeyZeroProvider LANGUAGES CXX)

if (NOT WIN32)
    message(FATAL_ERROR "WatchKeyZeroProvider can only be built on Windows x64.")
endif()

add_library(WatchKeyZeroProvider SHARED
    WatchKeyZeroProvider.cpp
    WatchKeyZeroProvider.def
    WatchKeyProviderGuid.h
    WatchKeyPipeProtocol.h
)

target_compile_features(WatchKeyZeroProvider PRIVATE cxx_std_17)
target_compile_definitions(WatchKeyZeroProvider PRIVATE UNICODE _UNICODE)

if (MSVC)
    target_compile_options(WatchKeyZeroProvider PRIVATE /W4 /WX /Guard:cf)
    target_link_options(WatchKeyZeroProvider PRIVATE /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA)
endif()

target_link_libraries(WatchKeyZeroProvider PRIVATE
    ole32
    uuid
    advapi32
)
