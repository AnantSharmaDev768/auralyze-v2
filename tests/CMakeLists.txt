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
    test_personal_calibrator.cpp
    test_ipc_primitives.cpp
    test_soak_telemetry.cpp
)

target_include_directories(auralyze_tests
    PRIVATE
        ${CMAKE_SOURCE_DIR}/hosts/bridge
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

if(TARGET auralyze_cli)
    target_sources(auralyze_tests PRIVATE test_cli_e2e.cpp)
    target_compile_definitions(auralyze_tests PRIVATE
        AURALYZE_CLI_PATH="$<TARGET_FILE:auralyze_cli>"
    )
    add_test(
        NAME CliBenchSmokeTest
        COMMAND $<TARGET_FILE:auralyze_cli> bench --seconds 2
    )
endif()

if(TARGET auralyze_clap_impl)
    target_sources(auralyze_tests PRIVATE test_clap_host.cpp)
    target_link_libraries(auralyze_tests PRIVATE auralyze_clap_impl)
endif()

if(TARGET auralyze_studio_model)
    target_sources(auralyze_tests PRIVATE test_studio_model.cpp)
    target_link_libraries(auralyze_tests PRIVATE auralyze_studio_model)
endif()

if(AURALYZE_BUILD_C_SDK AND TARGET auralyze_c)
    add_executable(test_c_api test_c_api.c)

    target_link_libraries(test_c_api PRIVATE auralyze::c)

    target_compile_features(test_c_api PRIVATE c_std_11)
    set_target_properties(test_c_api PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
    )

    target_compile_options(test_c_api
        PRIVATE
            $<$<C_COMPILER_ID:MSVC>:/W4 /WX>
            $<$<NOT:$<C_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
    )

    if(WIN32)
        add_custom_command(TARGET test_c_api POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:auralyze_c>
                $<TARGET_FILE_DIR:test_c_api>
            COMMENT "Copying auralyze_c.dll next to test_c_api"
        )
    elseif(UNIX AND NOT APPLE)
        target_link_libraries(test_c_api PRIVATE m)
    endif()

    add_test(NAME CApiPureC11Test COMMAND test_c_api)
endif()

add_executable(auralyze_rt_alloc_test test_rt_zero_alloc.cpp)
target_link_libraries(auralyze_rt_alloc_test PRIVATE auralyze::core)
target_compile_features(auralyze_rt_alloc_test PRIVATE cxx_std_20)
target_compile_options(auralyze_rt_alloc_test
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
)
add_test(NAME RtZeroAllocTest COMMAND auralyze_rt_alloc_test)

if(AURALYZE_BUILD_BRIDGE AND TARGET auralyze_ipc AND TARGET auralyze_bridge)
    target_sources(auralyze_tests PRIVATE test_ipc_bridge.cpp)
    target_link_libraries(auralyze_tests PRIVATE auralyze_ipc)

    if(WIN32 AND TARGET auralyze_c)
        add_custom_command(TARGET auralyze_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:auralyze_c>
                $<TARGET_FILE_DIR:auralyze_tests>
            COMMENT "Copying auralyze_c.dll next to auralyze_tests"
        )
    endif()

    add_test(NAME BridgeSelfTest COMMAND auralyze_bridge --self-test)
    add_test(NAME BridgeFaultInjectionTest COMMAND auralyze_bridge --self-test-faults)
endif()
