include(FetchContent)

FetchContent_Declare(
    dr_libs
    GIT_REPOSITORY https://github.com/mackron/dr_libs.git
    GIT_TAG dfbebc36e7a17a0f9511798c1bd77d96f0e74413
)
FetchContent_MakeAvailable(dr_libs)

add_executable(auralyze_cli
    main.cpp
    dr_wav_impl.cpp
)

target_link_libraries(auralyze_cli
    PRIVATE
        auralyze::core
)

target_include_directories(auralyze_cli
    SYSTEM PRIVATE
        ${dr_libs_SOURCE_DIR}
)

target_compile_features(auralyze_cli
    PRIVATE
        cxx_std_20
)

target_compile_options(auralyze_cli
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic -Werror>
)
