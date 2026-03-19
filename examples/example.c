/*
 * example.c — demonstrates all tempo usage patterns
 *
 * Build:
 *   cc -O2 -o example example.c tempo.c
 *
 * On Linux with explicit backend:
 *   cc -O2 -DTEMPO_TIMER_CLOCK -o example example.c tempo.c
 *
 * To strip all profiling (zero overhead):
 *   cc -O2 -DTEMPO_DISABLE -o example example.c tempo.c
 */

#include "../src/tempo.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Simulated workloads ---------------------------------------------- */

static void work_inner(int n) {
    /* Use TEMPO_FUNC() for automatic scope — no matching END needed */
    TEMPO_FUNC();

    volatile long x = 0;
    for (int i = 0; i < n * 1000; i++) x += i;
    (void)x;
}

static void work_string(const char *msg) {
    TEMPO_FUNC();
    volatile size_t len = strlen(msg);
    for (volatile size_t i = 0; i < len * 50000; i++);
}

static void nested_example(void) {
    TEMPO_FUNC();                   /* outer: "nested_example" */

    TEMPO_BEGIN("phase-A");
        work_inner(10);
        work_inner(5);
    TEMPO_END();

    TEMPO_BEGIN("phase-B");
        TEMPO_BEGIN("phase-B-inner");
            work_string("hello profiler");
        TEMPO_END();
        work_inner(20);
    TEMPO_END();
}

/* ---- TEMPO_BLOCK scoped alternative (GCC/Clang only) ------------------ */
static void scoped_block_demo(void) {
    /* TEMPO_BLOCK auto-ends when the { } scope exits */
    {
        TEMPO_BLOCK("alloc-phase");
        int *arr = (int *)malloc(1024 * sizeof(int));
        for (int i = 0; i < 1024; i++) arr[i] = i;
        free(arr);
    }

    {
        TEMPO_BLOCK("sort-phase");
        volatile int x = 0;
        for (int i = 0; i < 500000; i++) x ^= i;
        (void)x;
    }
}

/* ---- Main ------------------------------------------------------------ */

int main(int argc, char **argv) {
    /* Output directory for profile results.
     * Set at compile time via TEMPO_RESULTS_DIR (CMake injects the build path).
     * Can still be overridden at runtime by passing a directory as argv[1]. */
#ifndef TEMPO_RESULTS_DIR
#  define TEMPO_RESULTS_DIR "out/results"
#endif
    const char *outdir = (argc >= 2) ? argv[1] : TEMPO_RESULTS_DIR;

    /* 1. Initialise — 4096-event ring buffer, malloc-backed */
    if (tempo_init(4096, NULL) != 0) {
        fprintf(stderr, "tempo_init failed\n");
        return 1;
    }

    /*
     * 2. (Optional) Calibrate to get ns output in CSV.
     * Skip on bare-metal targets that have no sleep.
     */
    tempo_calibrate();

    /* 3. Profile some work */
    for (int run = 0; run < 5; run++) {
        TEMPO_BEGIN("top-level-run");
            nested_example();
            scoped_block_demo();
        TEMPO_END();
    }

    /* Single function timing */
    TEMPO_BEGIN("standalone-work");
    work_inner(50);
    TEMPO_END();

    /* 4. Print human-readable summary */
    printf("=== tempo summary ===");
    tempo_print_summary(stdout);

    /* 5. Save trace */
    char path[512];
    snprintf(path, sizeof(path), "%s/timing.json", outdir);
    if (tempo_save_json(path) == 0)
        printf("Saved %s\n", path);

    tempo_destroy();
    return 0;
}
