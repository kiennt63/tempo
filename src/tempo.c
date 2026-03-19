/*
 * tempo.c — implementation
 * Compile with: cc -O2 -o myapp myapp.c tempo.c
 */

/* Request POSIX APIs before any system headers */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "tempo.h"

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <sys/time.h>

/* =========================================================================
 * Timer backend implementations
 * ====================================================================== */

#if defined(TEMPO_BACKEND_RISCV)
/* ---- RISC-V: read cycle counter (rdcycle CSR) ------------------------- */
static inline tempo_ticks_t tempo_now(void) {
#  if __riscv_xlen == 64
    tempo_ticks_t v;
    __asm__ volatile ("rdcycle %0" : "=r"(v));
    return v;
#  else
    /* 32-bit RISC-V: read cycle and cycleh and stitch together */
    uint32_t lo, hi, hi2;
    do {
        __asm__ volatile ("rdcycleh %0" : "=r"(hi));
        __asm__ volatile ("rdcycle  %0" : "=r"(lo));
        __asm__ volatile ("rdcycleh %0" : "=r"(hi2));
    } while (hi != hi2);
    return ((tempo_ticks_t)hi << 32) | lo;
#  endif
}

#elif defined(TEMPO_BACKEND_CLOCK)
/* ---- Linux/POSIX: clock_gettime --------------------------------------- */
static inline tempo_ticks_t tempo_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (tempo_ticks_t)ts.tv_sec * 1000000000ULL + (tempo_ticks_t)ts.tv_nsec;
}

#elif defined(TEMPO_BACKEND_CUSTOM)
/* ---- Custom: user supplies this function ------------------------------ */
extern tempo_ticks_t tempo_custom_ticks(void);
static inline tempo_ticks_t tempo_now(void) {
    return tempo_custom_ticks();
}

#else
/* ---- Fallback: gettimeofday ------------------------------------------ */
#  include <sys/time.h>
static inline tempo_ticks_t tempo_now(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (tempo_ticks_t)tv.tv_sec * 1000000ULL + (tempo_ticks_t)tv.tv_usec;
}
#endif

/* =========================================================================
 * Global state
 * ====================================================================== */

static tempo_t  g_cp;
static int      g_owns_buf = 0; /* 1 if we malloc'd the buffer */

tempo_t *tempo_get(void) { return &g_cp; }

/* =========================================================================
 * Init / teardown
 * ====================================================================== */

int tempo_init(uint32_t capacity, void *buf) {
    memset(&g_cp, 0, sizeof(g_cp));
    if (buf) {
        g_cp.events  = (tempo_event_t *)buf;
        g_owns_buf   = 0;
    } else {
        g_cp.events  = (tempo_event_t *)malloc(capacity * sizeof(tempo_event_t));
        if (!g_cp.events) return -1;
        g_owns_buf   = 1;
    }
    g_cp.capacity = capacity;
    return 0;
}

void tempo_destroy(void) {
    if (g_owns_buf && g_cp.events) {
        free(g_cp.events);
        g_cp.events = NULL;
    }
}

void tempo_reset(void) {
    g_cp.head  = 0;
    g_cp.total = 0;
    g_cp.depth = 0;
}

/* =========================================================================
 * Calibration — busy-waits ~10 ms and measures tick delta
 * ====================================================================== */

void tempo_calibrate(void) {
    /* Try to sleep 10 ms via the best available method */
#if defined(TEMPO_BACKEND_CLOCK) || defined(__linux__)
    struct timespec req = { 0, 10000000L }; /* 10 ms */
    tempo_ticks_t t0 = tempo_now();
    nanosleep(&req, NULL);
    tempo_ticks_t t1 = tempo_now();
    /* On clock backend ticks are already ns */
#  if defined(TEMPO_BACKEND_CLOCK)
    g_cp.ticks_per_ns = 1;
    (void)t0; (void)t1;
#  else
    uint64_t elapsed_ticks = t1 - t0;
    g_cp.ticks_per_ns = elapsed_ticks ? (elapsed_ticks / 10000000ULL) : 0;
#  endif
#else
    /* gettimeofday / custom / RISC-V without OS: can't sleep portably */
    g_cp.ticks_per_ns = 0;
#endif
}

/* =========================================================================
 * Core record functions
 * ====================================================================== */

static void tempo_label_copy(char *dst, const char *src) {
    if (!src) { dst[0] = '\0'; return; }
    size_t i;
    for (i = 0; i < TEMPO_MAX_LABEL && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

void tempo_record_begin(const char *label) {
    if (!g_cp.events) return;

    uint32_t idx = g_cp.head % g_cp.capacity;
    tempo_event_t *ev = &g_cp.events[idx];

    ev->ticks = tempo_now();
    ev->depth = g_cp.depth;
    ev->flags = 0; /* BEGIN */
    tempo_label_copy(ev->label, label);

    /* Push index onto depth stack so END can find the matching label */
    if (g_cp.depth < TEMPO_MAX_DEPTH) {
        g_cp.stack[g_cp.depth] = idx;
    }
    g_cp.depth++;
    g_cp.head++;
    g_cp.total++;
}

void tempo_record_end(const char *label) {
    if (!g_cp.events) return;
    if (g_cp.depth == 0) return; /* unmatched END — silently ignore */

    g_cp.depth--;
    uint32_t idx = g_cp.head % g_cp.capacity;
    tempo_event_t *ev = &g_cp.events[idx];

    ev->ticks = tempo_now();
    ev->depth = g_cp.depth;
    ev->flags = 1; /* END */

    /* Inherit label from matching BEGIN if none given */
    if (label && label[0]) {
        tempo_label_copy(ev->label, label);
    } else if (g_cp.depth < TEMPO_MAX_DEPTH) {
        uint32_t begin_idx = g_cp.stack[g_cp.depth];
        /* begin_idx is a raw head value, convert to ring slot */
        uint32_t begin_slot = begin_idx % g_cp.capacity;
        tempo_label_copy(ev->label, g_cp.events[begin_slot].label);
    } else {
        ev->label[0] = '\0';
    }

    g_cp.head++;
    g_cp.total++;
}

/* =========================================================================
 * Helpers: iterate valid events in recording order
 * ====================================================================== */

/* Returns number of valid events (may be < capacity if not yet wrapped). */
static uint32_t tempo_event_count(void) {
    uint32_t n = g_cp.total < g_cp.capacity ? g_cp.total : g_cp.capacity;
    return n;
}

/*
 * tempo_event_at — access events in chronological order.
 * When the ring has wrapped, oldest event is at (head % capacity).
 */
static const tempo_event_t *tempo_event_at(uint32_t i) {
    uint32_t n   = tempo_event_count();
    uint32_t off;
    if (g_cp.total < g_cp.capacity) {
        off = i;
    } else {
        off = (g_cp.head + i) % g_cp.capacity;
    }
    (void)n;
    return &g_cp.events[off % g_cp.capacity];
}

/* =========================================================================
 * JSON (Chrome Trace Event Format)
 * Open in chrome://tracing  or  https://ui.perfetto.dev
 * ====================================================================== */

int tempo_save_json(const char *path) {
    FILE *fp = fopen(path, "w");
    if (!fp) return -1;

    uint32_t n = tempo_event_count();

    fprintf(fp, "[\n");

    int first = 1;
    for (uint32_t i = 0; i < n; i++) {
        const tempo_event_t *ev = tempo_event_at(i);

        /* Convert ticks to microseconds for the trace viewer.
         * If ticks are already ns (CLOCK backend), divide by 1000.
         * If ticks are µs (gettimeofday), use as-is.
         * If RISC-V cycles: use raw ticks (viewers accept arbitrary units). */
        double ts_us;
#if defined(TEMPO_BACKEND_CLOCK)
        ts_us = (double)ev->ticks / 1000.0;
#elif defined(TEMPO_BACKEND_GETTOD)
        ts_us = (double)ev->ticks;
#else
        /* RISC-V or custom: emit raw cycles, caller can set ticks_per_ns */
        if (g_cp.ticks_per_ns && g_cp.ticks_per_ns != 1)
            ts_us = (double)ev->ticks / ((double)g_cp.ticks_per_ns * 1000.0);
        else
            ts_us = (double)ev->ticks;
#endif

        /* Escape label for JSON (basic escaping) */
        char safe[TEMPO_MAX_LABEL * 2 + 4];
        {
            size_t si = 0;
            for (size_t li = 0; ev->label[li] && si < sizeof(safe)-2; li++) {
                char c = ev->label[li];
                if (c == '"' || c == '\\') safe[si++] = '\\';
                safe[si++] = c;
            }
            safe[si] = '\0';
        }

        const char *ph = (ev->flags & 1) ? "E" : "B";

        if (!first) fprintf(fp, ",\n");
        first = 0;

        fprintf(fp,
            "  {\"ph\":\"%s\",\"name\":\"%s\",\"cat\":\"tempo\","
            "\"pid\":1,\"tid\":1,\"ts\":%.3f}",
            ph, safe, ts_us);
    }

    fprintf(fp, "\n]\n");
    fclose(fp);
    return 0;
}

/* =========================================================================
 * CSV
 * Columns: label, depth, begin_ticks, end_ticks, duration_ticks[, ns]
 * ====================================================================== */

int tempo_save_csv(const char *path) {
    FILE *fp = fopen(path, "w");
    if (!fp) return -1;

    uint32_t n = tempo_event_count();

    int has_ns = (g_cp.ticks_per_ns > 0);
#if defined(TEMPO_BACKEND_CLOCK)
    has_ns = 1;
#elif defined(TEMPO_BACKEND_GETTOD)
    has_ns = 0; /* µs only */
#endif

    if (has_ns)
        fprintf(fp, "label,depth,begin_ticks,end_ticks,duration_ticks,duration_ns\n");
    else
        fprintf(fp, "label,depth,begin_ticks,end_ticks,duration_ticks\n");

    /* Pair BEGIN → END events */
    for (uint32_t i = 0; i + 1 < n; i++) {
        const tempo_event_t *ev = tempo_event_at(i);
        if (ev->flags & 1) continue; /* skip END events in outer loop */

        /* Find matching END */
        for (uint32_t j = i + 1; j < n; j++) {
            const tempo_event_t *end = tempo_event_at(j);
            if ((end->flags & 1) && end->depth == ev->depth &&
                strcmp(end->label, ev->label) == 0)
            {
                tempo_ticks_t dur = end->ticks - ev->ticks;
                /* Escape commas in label */
                int has_comma = (strchr(ev->label, ',') != NULL);
                if (has_comma)
                    fprintf(fp, "\"%s\"", ev->label);
                else
                    fprintf(fp, "%s", ev->label);

                fprintf(fp, ",%u,%llu,%llu,%llu",
                    ev->depth,
                    (unsigned long long)ev->ticks,
                    (unsigned long long)end->ticks,
                    (unsigned long long)dur);

                if (has_ns) {
#if defined(TEMPO_BACKEND_CLOCK)
                    fprintf(fp, ",%llu", (unsigned long long)dur);
#else
                    uint64_t ns = g_cp.ticks_per_ns
                                    ? dur / g_cp.ticks_per_ns
                                    : dur * 1000ULL; /* µs → ns */
                    fprintf(fp, ",%llu", (unsigned long long)ns);
#endif
                }
                fprintf(fp, "\n");
                break;
            }
        }
    }

    fclose(fp);
    return 0;
}

/* =========================================================================
 * Binary format (.tbin)
 *
 * Offset  Size  Description
 * ------  ----  -----------------------------------------------------------
 *      0     8  Magic: "TEMPOBIN"
 *      8     4  Version: 1  (uint32_t LE)
 *     12     4  ticks_per_ns (uint32_t LE)
 *     16     4  event_count  (uint32_t LE)
 *     20     N  event_count × tempo_event_t (packed)
 * ====================================================================== */

static void write_u32_le(FILE *fp, uint32_t v) {
    uint8_t b[4] = {
        (uint8_t)(v),
        (uint8_t)(v >> 8),
        (uint8_t)(v >> 16),
        (uint8_t)(v >> 24)
    };
    fwrite(b, 1, 4, fp);
}

static void write_u64_le(FILE *fp, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (i * 8));
    fwrite(b, 1, 8, fp);
}

int tempo_save_bin(const char *path) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;

    uint32_t n = tempo_event_count();

    fwrite("TEMPOBIN", 1, 8, fp);
    write_u32_le(fp, 1);                         /* version */
    write_u32_le(fp, (uint32_t)g_cp.ticks_per_ns);
    write_u32_le(fp, n);

    for (uint32_t i = 0; i < n; i++) {
        const tempo_event_t *ev = tempo_event_at(i);
        write_u64_le(fp, ev->ticks);
        write_u32_le(fp, ev->depth);
        write_u32_le(fp, ev->flags);
        fwrite(ev->label, 1, TEMPO_MAX_LABEL + 1, fp);
    }

    fclose(fp);
    return 0;
}

/* =========================================================================
 * Summary analysis
 * ====================================================================== */

uint32_t tempo_compute_summary(tempo_summary_t *out, uint32_t out_cap) {
    uint32_t n       = tempo_event_count();
    uint32_t n_found = 0;

    for (uint32_t i = 0; i + 1 < n; i++) {
        const tempo_event_t *ev = tempo_event_at(i);
        if (ev->flags & 1) continue;

        /* Find matching END */
        for (uint32_t j = i + 1; j < n; j++) {
            const tempo_event_t *end = tempo_event_at(j);
            if ((end->flags & 1) && end->depth == ev->depth &&
                strcmp(end->label, ev->label) == 0)
            {
                tempo_ticks_t dur = end->ticks - ev->ticks;

                /* Find or create summary entry */
                uint32_t k;
                for (k = 0; k < n_found; k++) {
                    if (strcmp(out[k].label, ev->label) == 0) break;
                }
                if (k == n_found) {
                    if (n_found >= out_cap) break;
                    memset(&out[k], 0, sizeof(out[k]));
                    tempo_label_copy(out[k].label, ev->label);
                    out[k].min_ticks = (tempo_ticks_t)-1;
                    n_found++;
                }

                out[k].calls++;
                out[k].total_ticks += dur;
                if (dur < out[k].min_ticks) out[k].min_ticks = dur;
                if (dur > out[k].max_ticks) out[k].max_ticks = dur;
                break;
            }
        }
    }

    return n_found;
}

void tempo_print_summary(FILE *fp) {
    tempo_summary_t buf[256];
    uint32_t n = tempo_compute_summary(buf, 256);

    fprintf(fp, "\n%-32s %8s %14s %14s %14s %14s\n",
        "label", "calls", "total_ticks", "avg_ticks", "min_ticks", "max_ticks");
    fprintf(fp, "%-32s %8s %14s %14s %14s %14s\n",
        "--------------------------------",
        "--------",
        "--------------",
        "--------------",
        "--------------",
        "--------------");

    for (uint32_t i = 0; i < n; i++) {
        tempo_summary_t *s = &buf[i];
        uint64_t avg = s->calls ? s->total_ticks / s->calls : 0;
        fprintf(fp, "%-32s %8llu %14llu %14llu %14llu %14llu\n",
            s->label,
            (unsigned long long)s->calls,
            (unsigned long long)s->total_ticks,
            (unsigned long long)avg,
            (unsigned long long)s->min_ticks,
            (unsigned long long)s->max_ticks);
    }
    fprintf(fp, "\n");
}
