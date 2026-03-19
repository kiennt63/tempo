# tbin_dump is standalone — no dependency on libtempo
add_executable(tbin_dump tbin_dump.c)

target_compile_options(tbin_dump PRIVATE
    $<$<C_COMPILER_ID:GNU,Clang>:-Wall -Wextra>
    $<$<C_COMPILER_ID:MSVC>:/W3>
)
