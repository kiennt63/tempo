/*
 * tools/tbin_dump.c — read a .tbin file and print a report
 *
 * Build:
 *   cc -O2 -o tbin_dump tools/tbin_dump.c
 *   (no dependency on tempo.c — standalone reader)
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#ifndef TEMPO_MAX_LABEL
#  define TEMPO_MAX_LABEL 63
#endif

typedef struct {
    uint64_t ticks;
    uint32_t depth;
    uint32_t flags;
    char     label[TEMPO_MAX_LABEL + 1];
} event_t;

static uint32_t read_u32_le(FILE *fp) {
    uint8_t b[4];
    fread(b, 1, 4, fp);
    return (uint32_t)b[0] | ((uint32_t)b[1]<<8) |
           ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
}

static uint64_t read_u64_le(FILE *fp) {
    uint8_t b[8];
    fread(b, 1, 8, fp);
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= ((uint64_t)b[i] << (i*8));
    return v;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: tbin_dump <file.tbin> [--events]\n");
        return 1;
    }

    int dump_events = (argc >= 3 && strcmp(argv[2], "--events") == 0);

    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror(argv[1]); return 1; }

    char magic[9] = {0};
    fread(magic, 1, 8, fp);
    if (strcmp(magic, "TEMPOBIN") != 0) {
        fprintf(stderr, "Not a .tbin file\n");
        fclose(fp); return 1;
    }

    uint32_t version     = read_u32_le(fp);
    uint32_t tpns        = read_u32_le(fp);
    uint32_t event_count = read_u32_le(fp);

    printf("Version        : %u\n", version);
    printf("ticks_per_ns   : %u%s\n", tpns,
           tpns == 0 ? " (unknown/gettimeofday)" :
           tpns == 1 ? " (clock_gettime — ticks are ns)" : "");
    printf("Events recorded: %u\n\n", event_count);

    event_t *events = (event_t *)malloc(event_count * sizeof(event_t));
    if (!events) { fprintf(stderr, "OOM\n"); fclose(fp); return 1; }

    for (uint32_t i = 0; i < event_count; i++) {
        events[i].ticks = read_u64_le(fp);
        events[i].depth = read_u32_le(fp);
        events[i].flags = read_u32_le(fp);
        fread(events[i].label, 1, TEMPO_MAX_LABEL + 1, fp);
        events[i].label[TEMPO_MAX_LABEL] = '\0';
    }
    fclose(fp);

    /* Print raw events if requested */
    if (dump_events) {
        printf("%-4s %-3s %-40s %20s\n", "seq", "d", "label", "ticks");
        for (uint32_t i = 0; i < event_count; i++) {
            printf("%-4u %-3u %c%-39s %20llu\n",
                i, events[i].depth,
                (events[i].flags & 1) ? '<' : '>',
                events[i].label,
                (unsigned long long)events[i].ticks);
        }
        printf("\n");
    }

    /* Build summary: pair BEGIN → matching END */
    typedef struct { char label[TEMPO_MAX_LABEL+1]; uint64_t calls, total, min, max; } sum_t;
    sum_t *sums  = (sum_t *)calloc(256, sizeof(sum_t));
    uint32_t ns  = 0;

    for (uint32_t i = 0; i < event_count; i++) {
        if (events[i].flags & 1) continue;
        /* find matching end */
        for (uint32_t j = i + 1; j < event_count; j++) {
            event_t *end = &events[j];
            if ((end->flags & 1) && end->depth == events[i].depth &&
                strcmp(end->label, events[i].label) == 0)
            {
                uint64_t dur = end->ticks - events[i].ticks;
                /* find or insert */
                uint32_t k;
                for (k = 0; k < ns; k++)
                    if (strcmp(sums[k].label, events[i].label) == 0) break;
                if (k == ns && ns < 256) {
                    strncpy(sums[k].label, events[i].label, TEMPO_MAX_LABEL);
                    sums[k].min = (uint64_t)-1;
                    ns++;
                }
                if (k < 256) {
                    sums[k].calls++;
                    sums[k].total += dur;
                    if (dur < sums[k].min) sums[k].min = dur;
                    if (dur > sums[k].max) sums[k].max = dur;
                }
                break;
            }
        }
    }

    const char *unit = tpns == 1 ? "ns" : "ticks";
    printf("%-32s %8s %16s %16s %16s %16s\n",
        "label", "calls",
        "total", "avg",
        "min", "max");
    printf("%.32s %.8s %.16s %.16s %.16s %.16s\n",
        "--------------------------------",
        "--------",
        "----------------", "----------------",
        "----------------", "----------------");
    for (uint32_t k = 0; k < ns; k++) {
        uint64_t avg = sums[k].calls ? sums[k].total / sums[k].calls : 0;
        printf("%-32s %8llu %14llu%-2s %14llu%-2s %14llu%-2s %14llu%-2s\n",
            sums[k].label,
            (unsigned long long)sums[k].calls,
            (unsigned long long)sums[k].total, unit,
            (unsigned long long)avg, unit,
            (unsigned long long)sums[k].min, unit,
            (unsigned long long)sums[k].max, unit);
    }

    free(sums);
    free(events);
    return 0;
}
