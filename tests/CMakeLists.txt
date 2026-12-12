add_executable(auralyze_tests
    test_primitives.cpp
    test_spsc_queue.cpp
    test_parameter_smoother.cpp
    test_tpt_svf.cpp
    test_parametric_eq.cpp
    test_autoeq_parser.cpp
    test_crossfeed.cpp
    test_limiter.cpp
    test_engine.cpp
)

target_link_libraries(auralyze_tests
    PRIVATE
        auralyze::core
        GTest::gtest_main
)

target_compile_options(auralyze_tests
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
)

include(GoogleTest)
gtest_discover_tests(auralyze_tests)
