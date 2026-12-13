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
