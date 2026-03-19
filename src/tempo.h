/*
 * tempo.h — lightweight C profiler
 *
 * Single-header + single-source, no dynamic allocation, no dependencies.
 * Works on any system with a C compiler; first-class support for
 * RISC-V (rdcycle) and Linux (clock_gettime MONOTONIC_RAW).
 *
 * QUICK START
 * -----------
 *   #include "tempo.h"
 *
 *   tempo_init(4096);              // capacity: max events to record
 *
 *   TEMPO_BEGIN("parse");
 *     // ... code ...
 *   TEMPO_END();
 *
 *   void my_func(void) {
 *       TEMPO_FUNC();              // names the block after the function
 *       // ...
 *   }
 *
 *   tempo_save_json("out.json");   // Chrome trace format → chrome://tracing
 *   tempo_save_csv("out.csv");
 *   tempo_save_bin("out.tbin");
 *   tempo_print_summary(stderr);
 *   tempo_reset();
 *
 * COMPILE FLAGS
 * -------------
 *   -DTEMPO_DISABLE          strip all profiling (zero overhead)
 *   -DTEMPO_TIMER_RISCV      force RISC-V rdcycle backend
 *   -DTEMPO_TIMER_CLOCK      force clock_gettime backend (Linux/POSIX)
 *   -DTEMPO_TIMER_GETTOD     force gettimeofday backend
 *   -DTEMPO_TIMER_CUSTOM     provide tempo_custom_ticks() yourself
 *   -DTEMPO_MAX_DEPTH=N      max nested block depth (default 64)
 *   -DTEMPO_MAX_LABEL=N      max label string length (default 63)
 *   -DTEMPO_THREAD_SAFE      use atomic increment (requires <stdatomic.h>)
 */

#ifndef TEMPO_H
#define TEMPO_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* -------------------------------------------------------------------------
 * Configuration defaults
 * ---------------------------------------------------------------------- */

#ifndef TEMPO_MAX_DEPTH
#  define TEMPO_MAX_DEPTH 64
#endif

#ifndef TEMPO_MAX_LABEL
#  define TEMPO_MAX_LABEL 63
#endif

/* -------------------------------------------------------------------------
 * Timer backend selection
 * Auto-detect order: RISC-V → Linux clock_gettime → gettimeofday → custom
 * ---------------------------------------------------------------------- */

#if defined(TEMPO_TIMER_RISCV) || \
    (!defined(TEMPO_TIMER_CLOCK) && !defined(TEMPO_TIMER_GETTOD) && \
     !defined(TEMPO_TIMER_CUSTOM) && \
     (defined(__riscv) || defined(__riscv__)))
#  define TEMPO_BACKEND_RISCV
#elif defined(TEMPO_TIMER_CLOCK) || \
      (!defined(TEMPO_TIMER_GETTOD) && !defined(TEMPO_TIMER_CUSTOM) && \
       defined(__linux__))
#  define TEMPO_BACKEND_CLOCK
#elif defined(TEMPO_TIMER_CUSTOM)
#  define TEMPO_BACKEND_CUSTOM
#else
#  define TEMPO_BACKEND_GETTOD
#endif

/* -------------------------------------------------------------------------
 * Public types
 * ---------------------------------------------------------------------- */

typedef uint64_t tempo_ticks_t;

/* One profiling event (begin or end of a block). */
typedef struct {
    tempo_ticks_t ticks;                    /* raw timer value                */
    uint32_t      depth;                    /* nesting depth at this event    */
    uint32_t      flags;                    /* bit 0 = 1 → END, 0 → BEGIN    */
    char          label[TEMPO_MAX_LABEL+1]; /* null-terminated name           */
} tempo_event_t;

/* Summary entry (one per unique label, populated by tempo_compute_summary). */
typedef struct {
    char          label[TEMPO_MAX_LABEL+1];
    uint64_t      calls;
    tempo_ticks_t total_ticks;
    tempo_ticks_t min_ticks;
    tempo_ticks_t max_ticks;
} tempo_summary_t;

/* Global profiler state (treat as opaque; exposed so callers can embed it). */
typedef struct {
    tempo_event_t  *events;       /* pointer to ring buffer                  */
    uint32_t        capacity;     /* total slots in ring buffer              */
    uint32_t        head;         /* next write index (wraps)                */
    uint32_t        total;        /* total events ever recorded (no wrap)    */
    uint32_t        depth;        /* current nesting depth                   */
    uint32_t        stack[TEMPO_MAX_DEPTH]; /* index of matching BEGIN events */
    uint64_t        ticks_per_ns; /* 0 = unknown (used for CSV ns output)    */
} tempo_t;

/* -------------------------------------------------------------------------
 * Library API
 * ---------------------------------------------------------------------- */

/*
 * tempo_init  — must be called once before recording.
 *   capacity  : number of events the ring buffer can hold.
 *               Use a power of 2.  Older events are overwritten when full.
 *   buf       : optional pre-allocated buffer of (capacity * sizeof(tempo_event_t))
 *               bytes. Pass NULL to use malloc.
 * Returns 0 on success, -1 on allocation failure.
 */
int  tempo_init(uint32_t capacity, void *buf);

/* Release resources (no-op if static buf was supplied). */
void tempo_destroy(void);

/* Erase all recorded events; keep the buffer. */
void tempo_reset(void);

/*
 * tempo_calibrate — measure ticks_per_ns using a busy-spin.
 * Call once after init if you want nanosecond output in CSV.
 * Requires a working sleep (nanosleep / usleep / _sleep).
 */
void tempo_calibrate(void);

/* Low-level record functions — prefer macros below. */
void tempo_record_begin(const char *label);
void tempo_record_end(const char *label);

/* ---- Serialisation ---------------------------------------------------- */

/* Chrome Trace Event Format — open with chrome://tracing or Perfetto UI. */
int  tempo_save_json(const char *path);

/* Flat CSV: label, depth, begin_ticks, end_ticks, duration_ticks[, ns]. */
int  tempo_save_csv(const char *path);

/*
 * Compact binary format (.tbin):
 *   [8-byte magic "TEMPOBIN"] [4-byte version=1] [4-byte ticks_per_ns]
 *   [4-byte event_count] [event_count × tempo_event_t]
 */
int  tempo_save_bin(const char *path);

/* ---- Analysis --------------------------------------------------------- */

/*
 * tempo_compute_summary — aggregate recorded events into per-label stats.
 *   out      : caller-allocated array of tempo_summary_t
 *   out_cap  : capacity of out[]
 * Returns number of unique labels written (≤ out_cap).
 */
uint32_t tempo_compute_summary(tempo_summary_t *out, uint32_t out_cap);

/* Print a formatted summary table to fp. */
void tempo_print_summary(FILE *fp);

/* ---- Access to raw state --------------------------------------------- */
tempo_t *tempo_get(void);

/* -------------------------------------------------------------------------
 * Macros — the primary user-facing API
 * ---------------------------------------------------------------------- */

#ifndef TEMPO_DISABLE

#  define TEMPO_BEGIN(label)    tempo_record_begin(label)
#  define TEMPO_END()           tempo_record_end(NULL)

/*
 * TEMPO_FUNC() — record a block covering the rest of the current scope.
 * Uses a cleanup-attribute destructor so END fires automatically on return.
 * Falls back gracefully to manual begin-only if the compiler lacks __cleanup__.
 */
#  if defined(__GNUC__) || defined(__clang__)
static inline void _tempo_scope_end(const char **lp) {
    tempo_record_end(*lp);
}
#    define TEMPO_FUNC() \
         const char *_tempo_lbl_##__LINE__ \
             __attribute__((__cleanup__(_tempo_scope_end))) = __func__; \
         tempo_record_begin(__func__)
#    define TEMPO_BLOCK(label) \
         const char *_tempo_lbl_##__LINE__ \
             __attribute__((__cleanup__(_tempo_scope_end))) = (label); \
         tempo_record_begin(label)
#  else
   /* No cleanup: user must call TEMPO_END() manually. */
#    define TEMPO_FUNC()        tempo_record_begin(__func__)
#    define TEMPO_BLOCK(label)  tempo_record_begin(label)
#  endif

#else /* TEMPO_DISABLE */

#  define TEMPO_BEGIN(label)   ((void)0)
#  define TEMPO_END()          ((void)0)
#  define TEMPO_FUNC()         ((void)0)
#  define TEMPO_BLOCK(label)   ((void)0)

#  define tempo_init(c,b)      (0)
#  define tempo_destroy()      ((void)0)
#  define tempo_reset()        ((void)0)
#  define tempo_calibrate()    ((void)0)
#  define tempo_save_json(p)   (0)
#  define tempo_save_csv(p)    (0)
#  define tempo_save_bin(p)    (0)
#  define tempo_print_summary(fp) ((void)0)

#endif /* TEMPO_DISABLE */

#ifdef __cplusplus
}
#endif
#endif /* TEMPO_H */
