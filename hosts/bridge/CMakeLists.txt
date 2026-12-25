include(FetchContent)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL" CACHE STRING "" FORCE)
endif()

FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG 0.11.26
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR cmake_skip
)
FetchContent_MakeAvailable(miniaudio)

add_library(auralyze_ipc STATIC
    shared_ipc.cpp
)

target_include_directories(auralyze_ipc
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(auralyze_ipc
    PUBLIC
        auralyze::c
)

target_compile_features(auralyze_ipc
    PUBLIC
        cxx_std_20
)

target_compile_options(auralyze_ipc
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
)

add_library(auralyze_bridge_miniaudio STATIC
    miniaudio_impl.cpp
)

target_include_directories(auralyze_bridge_miniaudio
    SYSTEM PUBLIC
        ${miniaudio_SOURCE_DIR}
)

if(UNIX AND NOT APPLE)
    target_link_libraries(auralyze_bridge_miniaudio PUBLIC dl pthread m)
elseif(WIN32)
    target_link_libraries(auralyze_bridge_miniaudio PUBLIC ole32)
endif()

add_executable(auralyze_bridge
    main.cpp
)

target_link_libraries(auralyze_bridge
    PRIVATE
        auralyze_ipc
        auralyze::c
        auralyze_bridge_miniaudio
)

target_compile_features(auralyze_bridge
    PRIVATE
        cxx_std_20
)

target_compile_options(auralyze_bridge
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
)

if(WIN32)
    add_custom_command(TARGET auralyze_bridge POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:auralyze_c>
            $<TARGET_FILE_DIR:auralyze_bridge>
        COMMENT "Copying auralyze_c.dll next to auralyze_bridge"
    )
endif()
