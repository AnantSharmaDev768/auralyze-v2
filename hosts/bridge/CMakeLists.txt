if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL" CACHE STRING "" FORCE)
endif()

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

add_executable(auralyze_bridge
    main.cpp
    wasapi_duplex.cpp
)

target_link_libraries(auralyze_bridge
    PRIVATE
        auralyze_ipc
        auralyze::c
)

if(WIN32)
    target_link_libraries(auralyze_bridge
        PRIVATE
            ole32
            uuid
            mmdevapi
            avrt
    )
endif()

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
