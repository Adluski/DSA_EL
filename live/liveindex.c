/* liveindex.c - live event index for the shop website, loaded from Python.
 * Records arrive in time order. ts[0..m) are indexed (PGM-index on time +
 * wavelet tree on type); ts[m..n) is a small buffer scanned directly.
 * When the buffer reaches BUF records the index is rebuilt over all n.
 * Not thread-safe: the caller holds one lock around every call. */
#define _POSIX_C_SOURCE 199309L
#include "../index/query.h"
#include <time.h>

#define BUF 4096
#define SIGMA 32
#define EPS 64

typedef struct {
    uint64_t *ts;
    uint8_t *ty;
    size_t n, m, cap;   /* n records, first m indexed, room for cap */
    EventIndex ix;      /* valid when m > 0 */
    double rebuild_ms;
} Live;

static Live L;

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

void li_init(void)
{
    if (L.m)
        ev_free(&L.ix);
    free(L.ts);
    free(L.ty);
    L = (Live){0};
}

/* Index all n records. Afterwards there is room for a full buffer
 * (cap >= n + BUF), so appends never realloc while the index points at ts. */
static void rebuild(void)
{
    uint64_t a = now_ns();
    if (L.m)
        ev_free(&L.ix);
    if (L.cap < L.n + BUF) {
        L.cap = L.cap * 2 > L.n + BUF ? L.cap * 2 : L.n + BUF;
        L.ts = realloc(L.ts, L.cap * sizeof *L.ts);
        L.ty = realloc(L.ty, L.cap);
    }
    L.ix = ev_build(L.ts, L.ty, L.n, SIGMA, EPS);
    L.m = L.n;
    L.rebuild_ms = (now_ns() - a) / 1e6;
}

/* Times must not go down: a late one (threads racing) is moved up to the last
 * time so the array stays sorted. Types outside 0..31 are ignored. */
void li_append(uint64_t t_ms, int type)
{
    if (type < 0 || type >= SIGMA)
        return;
    if (!L.cap) {
        L.cap = BUF;
        L.ts = malloc(L.cap * sizeof *L.ts);
        L.ty = malloc(L.cap);
    }
    if (L.n && t_ms < L.ts[L.n - 1])
        t_ms = L.ts[L.n - 1];
    L.ts[L.n] = t_ms;
    L.ty[L.n++] = (uint8_t)type;
    if (L.n - L.m == BUF)
        rebuild();
}

/* Append n simulated past records with times in [t0, t0 + span_ms), where t0
 * is the last time so far (0 on an empty index), then rebuild once.
 * The caller starts its live clock at t0 + span_ms so everything stays sorted.
 * Times are bursty: busy stretches with small gaps, quiet ones with large gaps.
 * Types follow a shop mix: weights per 1000, types 16..31 (errors) are 5%. */
void li_preload(uint64_t n, uint64_t span_ms, uint64_t seed)
{
    static const int w[SIGMA] = {
        120, 100, 140, 60, 80, 20, 60, 30, 40, 20, 5, 40, 30, 30, 175, 0,   /* normal: 950 */
        6, 12, 3, 3, 4, 6, 2, 4, 1, 2, 2, 2, 1, 1, 0, 1};                   /* errors: 50 */
    uint64_t r = seed * 0x9E3779B97F4A7C15ULL | 1, raw = 0, t0 = L.n ? L.ts[L.n - 1] : 0;
    int busy = 1;
    if (L.cap < L.n + n) {
        L.cap = L.n + n;
        L.ts = realloc(L.ts, L.cap * sizeof *L.ts);
        L.ty = realloc(L.ty, L.cap);
    }
    /* first pass: raw times as running sums of gaps, and the types */
    for (uint64_t i = 0; i < n; i++) {
        r ^= r << 13, r ^= r >> 7, r ^= r << 17;
        if (r % 2000 == 0)
            busy = !busy;
        raw += i ? (r >> 20) % (busy ? 3 : 60) : 0;
        int k = (int)((r >> 40) % 1000), type = 0;
        while (k >= w[type])
            k -= w[type++];
        L.ts[L.n + i] = raw;
        L.ty[L.n + i] = (uint8_t)type;
    }
    /* second pass: scale raw times into [t0, t0 + span_ms) */
    for (uint64_t i = 0; i < n; i++)
        L.ts[L.n + i] = t0 + (raw && span_ms ? (uint64_t)((double)L.ts[L.n + i] / raw * (span_ms - 1)) : 0);
    L.n += n;
    if (L.n)
        rebuild();
}

/* Records with type in x..y and A <= time <= B: index part + buffer scan. */
uint64_t li_count(int x, int y, uint64_t A, uint64_t B)
{
    if (x > y || A > B)
        return 0;
    uint64_t c = L.m ? count_types_in_time(&L.ix, x, y, A, B) : 0;
    for (size_t i = L.m; i < L.n; i++)
        c += L.ts[i] >= A && L.ts[i] <= B && L.ty[i] >= x && L.ty[i] <= y;
    return c;
}

uint64_t li_count_brute(int x, int y, uint64_t A, uint64_t B)
{
    uint64_t c = 0;
    for (size_t i = 0; i < L.n; i++)
        c += L.ts[i] >= A && L.ts[i] <= B && L.ty[i] >= x && L.ty[i] <= y;
    return c;
}

/* Same answers, plus the time taken in nanoseconds, measured here in C. */
uint64_t li_count_ns(int x, int y, uint64_t A, uint64_t B, uint64_t *ns)
{
    uint64_t a = now_ns(), c = li_count(x, y, A, B);
    *ns = now_ns() - a;
    return c;
}

uint64_t li_count_brute_ns(int x, int y, uint64_t A, uint64_t B, uint64_t *ns)
{
    uint64_t a = now_ns(), c = li_count_brute(x, y, A, B);
    *ns = now_ns() - a;
    return c;
}

uint64_t li_size(void) { return L.n; }
double li_last_rebuild_ms(void) { return L.rebuild_ms; }
