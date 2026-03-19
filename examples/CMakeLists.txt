add_executable(example example.c)

target_link_libraries(example PRIVATE tempo)

# Results directory — created at configure time, passed as a compile definition
# so the binary always knows where to write without needing a runtime argument.
set(RESULTS_DIR ${CMAKE_BINARY_DIR}/out/results)
file(MAKE_DIRECTORY ${RESULTS_DIR})

target_compile_definitions(example PRIVATE
    TEMPO_RESULTS_DIR="${RESULTS_DIR}"
)

target_compile_options(example PRIVATE
    $<$<C_COMPILER_ID:GNU,Clang>:-Wall -Wextra>
    $<$<C_COMPILER_ID:MSVC>:/W3>
)
