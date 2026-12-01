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

void li_init(void)
{
    if (L.m)
        ev_free(&L.ix);
    free(L.ts);
    free(L.ty);
    L = (Live){0};
}

/* Times must not go down: a late one (threads racing) is moved up to the last
 * time so the array stays sorted. Types outside 0..31 are ignored.
 * cap is BUF * 2^k and rebuilds happen at multiples of BUF, so the array can
 * only fill up at a rebuild. It grows there, before ev_build, so the index
 * never points at freed memory. */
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

    if (L.n - L.m == BUF) {
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        if (L.m)
            ev_free(&L.ix);
        if (L.n == L.cap) {
            L.cap *= 2;
            L.ts = realloc(L.ts, L.cap * sizeof *L.ts);
            L.ty = realloc(L.ty, L.cap);
        }
        L.ix = ev_build(L.ts, L.ty, L.n, SIGMA, EPS);
        L.m = L.n;
        clock_gettime(CLOCK_MONOTONIC, &b);
        L.rebuild_ms = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
    }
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

uint64_t li_size(void) { return L.n; }
double li_last_rebuild_ms(void) { return L.rebuild_ms; }
