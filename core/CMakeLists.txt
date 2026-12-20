add_library(auralyze_core STATIC
    src/version.cpp
    src/tpt_svf.cpp
    src/parametric_eq.cpp
    src/autoeq_parser.cpp
    src/crossfeed.cpp
    src/limiter.cpp
    src/engine.cpp
    src/personal_calibrator.cpp
)

add_library(auralyze::core ALIAS auralyze_core)

set_target_properties(auralyze_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

target_include_directories(auralyze_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(auralyze_core
    PUBLIC
        cxx_std_20
)

target_compile_options(auralyze_core
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
)

if(AURALYZE_BUILD_C_SDK)
    add_library(auralyze_c SHARED
        src/auralyze_c_api.cpp
    )

    add_library(auralyze::c ALIAS auralyze_c)

    target_include_directories(auralyze_c
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    target_link_libraries(auralyze_c
        PRIVATE
            auralyze_core
    )

    target_compile_definitions(auralyze_c
        PRIVATE
            AURALYZE_C_BUILD_SHARED
        INTERFACE
            AURALYZE_C_USE_SHARED
    )

    target_compile_features(auralyze_c
        PRIVATE
            cxx_std_20
    )

    target_compile_options(auralyze_c
        PRIVATE
            $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
            $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
    )
endif()
