include(FetchContent)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL" CACHE STRING "" FORCE)
endif()

set(CLAP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    clap
    GIT_REPOSITORY https://github.com/free-audio/clap.git
    GIT_TAG 1.2.10
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(clap)

set(CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES ON CACHE BOOL "" FORCE)
set(CLAP_WRAPPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CLAP_WRAPPER_BUILD_AUV2 OFF CACHE BOOL "" FORCE)
set(CLAP_WRAPPER_BUILD_AUV3 OFF CACHE BOOL "" FORCE)
set(CLAP_WRAPPER_BUILD_AAX OFF CACHE BOOL "" FORCE)
set(CLAP_WRAPPER_COPY_AFTER_BUILD FALSE CACHE BOOL "" FORCE)

FetchContent_Declare(
    clap_wrapper
    GIT_REPOSITORY https://github.com/free-audio/clap-wrapper.git
    GIT_TAG v0.18.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(clap_wrapper)

add_library(auralyze_clap_impl STATIC
    plugin_entry.cpp
)

set_target_properties(auralyze_clap_impl PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

target_link_libraries(auralyze_clap_impl
    PUBLIC
        auralyze::core
        clap
        clap-wrapper-extensions
)

target_include_directories(auralyze_clap_impl
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_include_directories(auralyze_clap_impl
    SYSTEM PUBLIC
        $<TARGET_PROPERTY:clap,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:clap-wrapper-extensions,INTERFACE_INCLUDE_DIRECTORIES>
)

target_compile_features(auralyze_clap_impl
    PUBLIC
        cxx_std_20
)

target_compile_options(auralyze_clap_impl
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
)

set(_clap_entry_export "${CMAKE_CURRENT_BINARY_DIR}/clap_entry_export.cpp")
file(WRITE "${_clap_entry_export}.tmp"
"#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <clap/clap.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace auralyze::clap_host
{
bool CLAP_ABI clap_entry_init(const char* plugin_path);
void CLAP_ABI clap_entry_deinit();
const void* CLAP_ABI clap_entry_get_factory(const char* factory_id);
}

extern \"C\"
{
const CLAP_EXPORT struct clap_plugin_entry clap_entry = {
    CLAP_VERSION_INIT,
    auralyze::clap_host::clap_entry_init,
    auralyze::clap_host::clap_entry_deinit,
    auralyze::clap_host::clap_entry_get_factory,
};
}
")
configure_file("${_clap_entry_export}.tmp" "${_clap_entry_export}" COPYONLY)

make_clapfirst_plugins(
    TARGET_NAME auralyze_plugin
    IMPL_TARGET auralyze_clap_impl
    OUTPUT_NAME "Auralyze DSP"
    ENTRY_SOURCE "${_clap_entry_export}"
    BUNDLE_IDENTIFIER "io.auralyze.dsp.engine"
    BUNDLE_VERSION "${PROJECT_VERSION}"
    COPY_AFTER_BUILD FALSE
    PLUGIN_FORMATS CLAP VST3
    STANDALONE_CONFIGURATIONS
        standalone "Auralyze DSP" "io.auralyze.dsp.engine"
)
