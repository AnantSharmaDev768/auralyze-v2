include(FetchContent)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL" CACHE STRING "" FORCE)
endif()

set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG 3.4
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(glfw)

FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG 34e18a4b854a19f7fe8bb4e1185d3e332ab0950f
)
FetchContent_MakeAvailable(imgui)

FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG 0.11.26
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR cmake_skip
)
FetchContent_MakeAvailable(miniaudio)

if(NOT WIN32)
    find_package(OpenGL REQUIRED)
endif()

add_library(auralyze_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
)

target_include_directories(auralyze_imgui
    SYSTEM PUBLIC
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
        $<TARGET_PROPERTY:glfw,INTERFACE_INCLUDE_DIRECTORIES>
)

target_link_libraries(auralyze_imgui
    PUBLIC
        glfw
        $<$<BOOL:${WIN32}>:opengl32>
        $<$<NOT:$<BOOL:${WIN32}>>:OpenGL::GL>
)

target_compile_features(auralyze_imgui
    PUBLIC
        cxx_std_20
)

add_library(auralyze_miniaudio STATIC
    miniaudio_impl.cpp
)

target_include_directories(auralyze_miniaudio
    SYSTEM PUBLIC
        ${miniaudio_SOURCE_DIR}
)

if(UNIX AND NOT APPLE)
    target_link_libraries(auralyze_miniaudio PUBLIC dl pthread m)
elseif(WIN32)
    target_link_libraries(auralyze_miniaudio PUBLIC ole32)
endif()

add_library(auralyze_studio_model STATIC
    studio_model.cpp
    audio_player.cpp
    file_dialog.cpp
    spectrum_analyzer.cpp
)

target_include_directories(auralyze_studio_model
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(auralyze_studio_model
    PUBLIC
        auralyze::core
    PRIVATE
        auralyze_miniaudio
        $<$<BOOL:${WIN32}>:comdlg32>
)

target_compile_features(auralyze_studio_model
    PUBLIC
        cxx_std_20
)

target_compile_options(auralyze_studio_model
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
)

if(AURALYZE_BUILD_BRIDGE AND TARGET auralyze_ipc)
    target_link_libraries(auralyze_studio_model
        PUBLIC
            auralyze_ipc
    )
    target_compile_definitions(auralyze_studio_model
        PUBLIC
            AURALYZE_HAS_IPC=1
    )
endif()

add_executable(auralyze_studio
    main.cpp
)

target_link_libraries(auralyze_studio
    PRIVATE
        auralyze_studio_model
        auralyze_imgui
)

target_compile_features(auralyze_studio
    PRIVATE
        cxx_std_20
)

target_compile_options(auralyze_studio
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
)

if(WIN32 AND MSVC)
    target_link_options(auralyze_studio
        PRIVATE
            /SUBSYSTEM:WINDOWS
            /ENTRY:mainCRTStartup
    )
endif()

if(WIN32 AND AURALYZE_BUILD_BRIDGE AND TARGET auralyze_c)
    add_custom_command(TARGET auralyze_studio POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:auralyze_c>
            $<TARGET_FILE_DIR:auralyze_studio>
        COMMENT "Copying auralyze_c.dll next to auralyze_studio"
    )
endif()
