/* test_live.c - checks li_count against brute force while records stream in.
 *   ./test_live        correctness: many streams, many rebuilds, many queries
 *   ./test_live N      timing: append N records, print the last rebuild time */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

void li_init(void);
void li_append(uint64_t t_ms, int type);
uint64_t li_count(int x, int y, uint64_t A, uint64_t B);
uint64_t li_count_brute(int x, int y, uint64_t A, uint64_t B);
uint64_t li_size(void);
double li_last_rebuild_ms(void);
void li_preload(uint64_t n, uint64_t span_ms, uint64_t seed);
uint64_t li_count_ns(int x, int y, uint64_t A, uint64_t B, uint64_t *ns);
uint64_t li_count_brute_ns(int x, int y, uint64_t A, uint64_t B, uint64_t *ns);

static uint64_t rng = 88172645463325252ULL;
static uint64_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static long checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; if (fails < 20) printf(__VA_ARGS__); } } while (0)

int main(int argc, char **argv)
{
    if (argc > 1) {
        size_t n = strtoull(argv[1], NULL, 10);
        li_init();
        for (size_t i = 0; i < n; i++)
            li_append(i / 3 + rnd() % 2, (int)(rnd() % 32));
        printf("%zu records: last rebuild over %zu records took %.2f ms\n",
               n, n / 4096 * 4096, li_last_rebuild_ms());
        return 0;
    }

    /* stream shapes: gap between times is 0..maxgap-1 (0 = duplicate time) */
    const size_t sizes[] = {1, 4095, 4096, 4097, 20000, 40000};
    const uint64_t maxgap[] = {1, 2, 5, 1000};
    const int types[] = {1, 4, 32};
    static uint64_t t[40000];
    static uint8_t ty[40000];
    long rebuilds = 0;

    for (int si = 0; si < 6; si++)
        for (int gi = 0; gi < 4; gi++)
            for (int ki = 0; ki < 3; ki++) {
                size_t n = sizes[si];
                li_init();
                for (size_t i = 0; i < n; i++) {
                    t[i] = (i ? t[i - 1] : rnd() % 1000) + rnd() % maxgap[gi];
                    ty[i] = (uint8_t)(rnd() % types[ki]);
                    li_append(t[i], ty[i]);
                    if (i % 4 == 0)
                        li_append(t[i] + 5, 99);   /* bad type: must be ignored */

                    /* query often near the end, where index and buffer meet */
                    if (i % (n > 5000 ? 997 : 97) && i + 1 != n && (i + 1) % 4096 > 2)
                        continue;
                    size_t m = i + 1;
                    CHECK(li_size() == m, "size %llu != %zu\n", (unsigned long long)li_size(), m);
                    for (int q = 0; q < 30; q++) {
                        size_t a = rnd() % m, b = rnd() % m;
                        if (q % 3 == 0)   /* A in the indexed part, B in the buffer */
                            a = rnd() % (m / 2 + 1), b = m - 1 - rnd() % (m - a);
                        uint64_t A = t[a] - (q % 5 == 1), B = t[b] + (q % 5 == 2);
                        if (q == 7) A = 0, B = UINT64_MAX;
                        if (q == 8) B = UINT64_MAX;
                        int x = (int)(rnd() % 34) - 1, y = (int)(rnd() % 34) - 1;
                        if (q % 4 == 0) y = x;
                        uint64_t want = 0;
                        for (size_t j = 0; j < m; j++)
                            want += t[j] >= A && t[j] <= B && ty[j] >= x && ty[j] <= y;
                        uint64_t got = li_count(x, y, A, B), brute = li_count_brute(x, y, A, B);
                        CHECK(got == want && brute == want,
                              "n=%zu x=%d y=%d A=%llu B=%llu: index %llu brute %llu want %llu\n",
                              m, x, y, (unsigned long long)A, (unsigned long long)B,
                              (unsigned long long)got, (unsigned long long)brute,
                              (unsigned long long)want);
                    }
                }
                rebuilds += n / 4096;
                CHECK(n < 4096 || li_last_rebuild_ms() > 0, "no rebuild time recorded\n");
            }

    /* preloaded history, then live appends after it, crossing rebuilds.
     * Live records have times >= span, after all history, so a query with
     * A >= span is also checked against the test's own copy of the live part. */
    const uint64_t pre_n[] = {1, 4095, 4096, 50000, 300000};
    const uint64_t pre_span[] = {0, 1000, 604800000, 604800000, 3600000};
    for (int c = 0; c < 5; c++) {
        uint64_t n = pre_n[c], span = pre_span[c], ns;
        li_init();
        if (c == 4)
            li_append(0, 3);    /* preload after an existing record */
        uint64_t before = li_size();
        li_preload(n, span, c + 1);
        rebuilds++;
        CHECK(li_size() == before + n, "preload size\n");
        CHECK(li_count(0, 31, 0, UINT64_MAX) == before + n, "preload total\n");
        CHECK(span == 0 || li_count(0, 31, span, UINT64_MAX) == 0, "history not before span\n");
        uint64_t err = li_count(16, 31, 0, UINT64_MAX);
        CHECK(n < 50000 || (err * 100 > n * 3 && err * 100 < n * 7), "error share %llu of %llu\n",
              (unsigned long long)err, (unsigned long long)n);
        CHECK(li_count(15, 15, 0, UINT64_MAX) == 0 && li_count(30, 30, 0, UINT64_MAX) == 0,
              "zero-weight types appeared\n");
        size_t live = 10000;
        for (size_t i = 0; i < live; i++) {
            t[i] = (i ? t[i - 1] : span) + rnd() % 3;
            ty[i] = (uint8_t)(rnd() % 32);
            li_append(t[i], ty[i]);
            if (i % 499 && i + 1 != live && (li_size() - before - n) % 4096 > 2)
                continue;
            size_t m = i + 1;
            for (int q = 0; q < 30; q++) {
                uint64_t A = q % 3 ? rnd() % (t[i] + 2) : 0, B = A + rnd() % (t[i] + 2);
                if (q % 3 == 2)   /* live part only: compare with our own copy */
                    A = t[rnd() % m], B = A + rnd() % 50;
                if (q == 5) A = span, B = UINT64_MAX;
                int x = (int)(rnd() % 32), y = q % 4 ? (int)(rnd() % 32) : x;
                uint64_t got = li_count_ns(x, y, A, B, &ns), brute = li_count_brute_ns(x, y, A, B, &ns);
                CHECK(got == brute && got == li_count(x, y, A, B) && brute == li_count_brute(x, y, A, B),
                      "preload %llu live %zu x=%d y=%d A=%llu B=%llu: index %llu brute %llu\n",
                      (unsigned long long)n, m, x, y, (unsigned long long)A, (unsigned long long)B,
                      (unsigned long long)got, (unsigned long long)brute);
                if (A >= span && span) {
                    uint64_t want = 0;
                    for (size_t j = 0; j < m; j++)
                        want += t[j] >= A && t[j] <= B && ty[j] >= x && ty[j] <= y;
                    CHECK(got == want, "live part: index %llu want %llu\n",
                          (unsigned long long)got, (unsigned long long)want);
                }
            }
        }
        rebuilds += live / 4096;
    }

    /* out-of-order time is moved up to the last time */
    li_init();
    li_append(100, 1);
    li_append(50, 2);
    CHECK(li_count(2, 2, 100, 100) == 1 && li_count(0, 31, 0, 99) == 0, "late time not clamped\n");
    li_init();
    CHECK(li_size() == 0 && li_count(0, 31, 0, UINT64_MAX) == 0, "init does not reset\n");

    printf("%ld rebuilds, %ld checks, %ld failures\n", rebuilds, checks, fails);
    return fails != 0;
}
