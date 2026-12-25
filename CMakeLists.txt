cmake_minimum_required(VERSION 3.24)

project(auralyze
    VERSION 2.1.2
    LANGUAGES CXX C
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(AURALYZE_BUILD_TESTS "Build Auralyze unit tests" ON)
option(AURALYZE_BUILD_CLI "Build Auralyze CLI host" ON)
option(AURALYZE_BUILD_PLUGIN_HOST "Build Auralyze CLAP/VST3/Standalone plugin host" ON)
option(AURALYZE_BUILD_STUDIO "Build Auralyze Dear ImGui desktop studio" ON)
option(AURALYZE_BUILD_C_SDK "Build Auralyze C11 shared SDK (auralyze_c)" ON)
option(AURALYZE_BUILD_BRIDGE "Build Auralyze system-wide WASAPI bridge and shared IPC" ON)

add_subdirectory(core)

if(AURALYZE_BUILD_CLI)
    add_subdirectory(hosts/cli)
endif()

if(AURALYZE_BUILD_PLUGIN_HOST)
    add_subdirectory(hosts/clap)
endif()

if(AURALYZE_BUILD_BRIDGE AND AURALYZE_BUILD_C_SDK)
    add_subdirectory(hosts/bridge)
endif()

if(AURALYZE_BUILD_STUDIO)
    add_subdirectory(hosts/studio)
endif()

if(AURALYZE_BUILD_TESTS)
    enable_testing()

    include(FetchContent)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)

    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.18.0
    )
    FetchContent_MakeAvailable(googletest)

    add_subdirectory(tests)
endif()
