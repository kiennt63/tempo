add_library(tempo STATIC tempo.c tempo.h)

target_include_directories(tempo PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# ---- Timer backend selection --------------------------------------------
if(OPT_TIMER_BACKEND STREQUAL "RISCV")
    target_compile_definitions(tempo PUBLIC TEMPO_TIMER_RISCV)
    # message(STATUS "tempo: timer backend = RISC-V rdcycle")
    print_title("tempo: timer backend = RISC-V")

elseif(OPT_TIMER_BACKEND STREQUAL "CLOCK")
    target_compile_definitions(tempo PUBLIC TEMPO_TIMER_CLOCK)
    # message(STATUS "tempo: timer backend = clock_gettime")
    print_title("tempo: timer backend = clock_gettime")

elseif(OPT_TIMER_BACKEND STREQUAL "GETTOD")
    target_compile_definitions(tempo PUBLIC TEMPO_TIMER_GETTOD)
    message(STATUS "tempo: timer backend = gettimeofday")

elseif(OPT_TIMER_BACKEND STREQUAL "CUSTOM")
    target_compile_definitions(tempo PUBLIC TEMPO_TIMER_CUSTOM)
    message(STATUS "tempo: timer backend = custom (provide tempo_custom_ticks)")

else() # AUTO
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "riscv")
        target_compile_definitions(tempo PUBLIC TEMPO_TIMER_RISCV)
        message(STATUS "tempo: timer backend = RISC-V rdcycle (auto)")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(tempo PUBLIC TEMPO_TIMER_CLOCK)
        message(STATUS "tempo: timer backend = clock_gettime (auto)")
    else()
        target_compile_definitions(tempo PUBLIC TEMPO_TIMER_GETTOD)
        message(STATUS "tempo: timer backend = gettimeofday (auto)")
    endif()
endif()

if(UNIX)
    target_link_libraries(tempo PUBLIC m)
endif()

target_compile_options(tempo PRIVATE
    $<$<C_COMPILER_ID:GNU,Clang>:-Wall -Wextra>
    $<$<C_COMPILER_ID:MSVC>:/W3>
)
