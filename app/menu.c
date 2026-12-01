/* menu.c - interactive text console over the combined event index.
 * PGM-index maps times to positions; a wavelet tree counts event types.
 * ANSI escape codes only, no external libraries. Bad input is never trusted. */
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../index/query.h"
#include "../common/gen.h"

#define SIGMA 32
#define EPS 16
#define MAXN 10000000u
#define PAGE 12
#define MATCHES 8

#define OFF   "\033[0m"
#define BOLD  "\033[1m"
#define DIM   "\033[2m"
#define CYAN  "\033[1;36m"
#define BLUE  "\033[1;34m"
#define GREEN "\033[1;32m"
#define AMBER "\033[1;33m"
#define RED   "\033[1;31m"
#define IRIS  "\033[1;35m"

typedef struct { uint64_t t; uint8_t ty; } Rec;

/* ts sorted, ty[i] = type of record i, n = 0 when nothing is loaded.
 * The cached stats make the dashboard instant even for millions of records. */
typedef struct {
    uint64_t *ts;
    uint8_t *ty;
    size_t n;
    EventIndex ix;
    uint64_t tmin, tmax;
    size_t type_count[SIGMA];
    size_t distinct, busiest;
    char last[128];
    int has_last;
} Data;

static int by_time(const void *a, const void *b)
{
    uint64_t x = ((const Rec *)a)->t, y = ((const Rec *)b)->t;
    return (x > y) - (x < y);
}

/* One line without its newline (a too-long line is read to its end). 0 at EOF. */
static int read_line(FILE *in, char *buf, size_t size)
{
    if (!fgets(buf, (int)size, in))
        return 0;
    size_t len = strcspn(buf, "\r\n");
    if (buf[len])
        buf[len] = '\0';
    else
        for (int c; (c = getc(in)) != '\n' && c != EOF;)
            ;
    return 1;
}

/* Parse one unsigned number at *s and move *s past it. No sign allowed. */
static int parse_u64(const char **s, uint64_t *v)
{
    char *end;
    while (isspace((unsigned char)**s))
        (*s)++;
    if (!isdigit((unsigned char)**s))
        return 0;
    errno = 0;
    *v = strtoull(*s, &end, 10);
    *s = end;
    return errno == 0;
}

/* Seconds as a UTC date for real timestamps, otherwise hh:mm:ss.
 * Four rotating buffers let one printf show several times at once. */
static const char *time_str(uint64_t t)
{
    static char buf[4][40];
    static int k;
    char *b = buf[k++ & 3];
    time_t tt = (time_t)t;
    struct tm *g = t >= 100000000 ? gmtime(&tt) : NULL;
    if (g) {
        strftime(b, sizeof buf[0], "%Y-%m-%d %H:%M:%S", g);
    } else {
        uint64_t day = t / 86400, r = t % 86400;
        if (day)
            snprintf(b, sizeof buf[0], "day %" PRIu64 " %02" PRIu64 ":%02" PRIu64 ":%02" PRIu64,
                     day + 1, r / 3600, r / 60 % 60, r % 60);
        else
            snprintf(b, sizeof buf[0], "%02" PRIu64 ":%02" PRIu64 ":%02" PRIu64,
                     r / 3600, r / 60 % 60, r % 60);
    }
    return b;
}

static void refresh_stats(Data *d)
{
    memset(d->type_count, 0, sizeof d->type_count);
    d->distinct = d->busiest = 0;
    d->tmin = d->tmax = 0;
    if (!d->n)
        return;
    d->tmin = d->tmax = d->ts[0];
    for (size_t i = 0; i < d->n; i++) {
        if (d->ts[i] < d->tmin) d->tmin = d->ts[i];
        if (d->ts[i] > d->tmax) d->tmax = d->ts[i];
        d->type_count[d->ty[i]]++;
    }
    for (int ty = 0; ty < SIGMA; ty++) {
        if (d->type_count[ty]) d->distinct++;
        if (d->type_count[ty] > d->type_count[d->busiest]) d->busiest = (size_t)ty;
    }
}

static void note(Data *d, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d->last, sizeof d->last, fmt, ap);
    va_end(ap);
    d->has_last = 1;
}

/* Drop the old records and index; make room for n new ones (n >= 1).
 * Allocate before freeing so a failed allocation keeps the old data. */
static int reset(Data *d, size_t n)
{
    uint64_t *ts = malloc(n * sizeof *ts);
    uint8_t *ty = malloc(n);
    if (!ts || !ty) {
        free(ts);
        free(ty);
        printf(RED "  Out of memory; old data kept.\n" OFF);
        return 0;
    }
    if (d->n)
        ev_free(&d->ix);
    free(d->ts);
    free(d->ty);
    *d = (Data){.ts = ts, .ty = ty, .n = n};
    return 1;
}

static void build_index(Data *d)
{
    if (d->n && !d->ix.wt) {
        d->ix = ev_build(d->ts, d->ty, d->n, SIGMA, EPS);
        note(d, "%zu events indexed (PGM eps=%d + wavelet tree)", d->n, EPS);
    }
}

/* Read "time type" lines until EOF (or an empty line when typing).
 * Blank lines and # comments are skipped; records are sorted by time. */
static void read_records(Data *d, FILE *in, int typing)
{
    char buf[256];
    Rec *r = NULL;
    size_t n = 0, cap = 0, bad = 0;
    while (n < MAXN && (!typing || printf("  " CYAN ">" OFF " ")) && read_line(in, buf, sizeof buf)) {
        const char *s = buf + strspn(buf, " \t");
        uint64_t t, ty;
        if (!*s && typing)
            break;
        if (!*s || *s == '#')
            continue;
        if (!parse_u64(&s, &t) || !parse_u64(&s, &ty) || ty >= SIGMA ||
            strspn(s, " \t") != strlen(s)) {
            if (typing)
                printf(RED "  Skip: need 'time type', type 0..31.\n" OFF);
            bad++;
            continue;
        }
        if (n == cap) {
            Rec *g = realloc(r, (cap = cap ? 2 * cap : 256) * sizeof *r);
            if (!g)
                break;
            r = g;
        }
        r[n++] = (Rec){t, (uint8_t)ty};
    }
    if (bad && !typing)
        printf(AMBER "  Skipped %zu bad lines.\n" OFF, bad);
    if (!n) {
        printf(RED "  No records read; old data kept.\n" OFF);
    } else if (reset(d, n)) {
        qsort(r, n, sizeof *r, by_time);
        for (size_t i = 0; i < n; i++)
            d->ts[i] = r[i].t, d->ty[i] = r[i].ty;
        refresh_stats(d);
    }
    free(r);
}

/* ---------- screen helpers ---------- */

static void clear(void)
{
    printf("\033[2J\033[H");
}

static void rule(const char *label)
{
    int width = 66 - (int)strlen(label);
    printf(CYAN "  ┌─ %s ", label);
    for (int i = 0; i < width; i++)
        fputs("─", stdout);
    printf("┐\n" OFF);
}

static void header(const Data *d)
{
    clear();
    printf(BOLD CYAN
           "  ╔══════════════════════════════════════════════════════════════════╗\n"
           "  ║  EVENT LOG QUERIES   ·   PGM-index + wavelet tree               ║\n"
           "  ╚══════════════════════════════════════════════════════════════════╝\n" OFF);
    printf(DIM "  %s" GREEN "%zu" OFF DIM " events" OFF
           "   " DIM "│" OFF "   " CYAN "%zu" OFF DIM " types" OFF
           "   " DIM "│" OFF "   span " IRIS "%s" OFF DIM " → " IRIS "%s\n" OFF,
           d->n ? "" : "no data: ", d->n, d->distinct,
           d->n ? time_str(d->tmin) : "—", d->n ? time_str(d->tmax) : "—");
    if (d->has_last)
        printf(DIM "  last: " OFF "%s\n", d->last);
    putchar('\n');
}

static void type_mix(const Data *d)
{
    int top[8];
    for (int k = 0; k < 8; k++)
        top[k] = -1;
    for (int ty = 0; ty < SIGMA && d->n; ty++)
        for (int k = 0; k < 8; k++)
            if (top[k] < 0 || d->type_count[ty] > d->type_count[top[k]]) {
                for (int j = 7; j > k; j--)
                    top[j] = top[j - 1];
                top[k] = ty;
                break;
            }

    rule("TYPE MIX");
    if (!d->n) {
        printf(DIM "  Load events to see which types dominate the log.\n\n" OFF);
        return;
    }
    size_t max = d->type_count[top[0]] ? d->type_count[top[0]] : 1;
    for (int k = 0; k < 8 && top[k] >= 0 && d->type_count[top[k]]; k++) {
        int ty = top[k];
        char bar[64] = "";
        int filled = (int)(18 * d->type_count[ty] / max);
        for (int i = 0; i < 18; i++)
            strcat(bar, i < filled ? "█" : "░");
        printf("   " CYAN "%2d" OFF " %s%s%s %8zu\n",
               ty, IRIS, bar, OFF, d->type_count[ty]);
    }
    printf(DIM "  busiest type: %d   ·   %zu distinct types in this log\n\n" OFF,
           (int)d->busiest, d->distinct);
}

static void menu(void)
{
    rule("ACTIONS");
    printf("   " CYAN "[1]" OFF " type events        " CYAN "[2]" OFF " generate random\n"
           "   " CYAN "[3]" OFF " browse records     " CYAN "[4]" OFF " count in a window\n"
           "   " CYAN "[5]" OFF " first event        " CYAN "[6]" OFF " load a file\n"
           "   " RED   "[0]" OFF " quit               " DIM "[?] shortcuts\n\n" OFF);
}

/* Ask for a number with a default, so repeated queries take one Enter. */
static int ask_default(const char *what, uint64_t lo, uint64_t hi,
                       uint64_t def, uint64_t *v)
{
    char hint[96], buf[128];
    if (def >= lo && def <= hi)
        snprintf(hint, sizeof hint, "[%" PRIu64 "..%" PRIu64 ", Enter=%" PRIu64 "]", lo, hi, def);
    else
        snprintf(hint, sizeof hint, "[%" PRIu64 "..%" PRIu64 "]", lo, hi);
    for (;;) {
        printf("  %s " DIM "%s" OFF ": ", what, hint);
        if (!read_line(stdin, buf, sizeof buf))
            return 0;
        const char *s = buf + strspn(buf, " \t");
        if (!*s && def >= lo && def <= hi) {
            *v = def;
            return 1;
        }
        if (parse_u64(&s, v) && strspn(s, " \t") == strlen(s) && *v >= lo && *v <= hi)
            return 1;
        printf(RED "  Not a number in range; try again.\n" OFF);
    }
}

static int ask_choice(uint64_t *c)
{
    char buf[64];
    for (;;) {
        printf(BOLD CYAN "  choice" OFF DIM " [1-6, t/g/v/c/f/l, 0=quit]" OFF ": ");
        if (!read_line(stdin, buf, sizeof buf))
            return 0;
        const char *s = buf + strspn(buf, " \t");
        if (!*s)
            continue;
        uint64_t n;
        if (isdigit((unsigned char)*s) && parse_u64(&s, &n) &&
            strspn(s, " \t") == strlen(s) && n <= 6) {
            *c = n;
            return 1;
        }
        switch (tolower((unsigned char)*s)) {
        case 't': *c = 1; return 1;
        case 'g': *c = 2; return 1;
        case 'v': case 's': *c = 3; return 1;
        case 'c': *c = 4; return 1;
        case 'f': *c = 5; return 1;
        case 'l': *c = 6; return 1;
        case 'q': case 'x': *c = 0; return 1;
        case '?':
            printf(DIM "  t=type  g=generate  v=view  c=count  f=first  l=load  q=quit\n" OFF);
            continue;
        default:
            printf(RED "  Unknown choice; press ? for shortcuts.\n" OFF);
            continue;
        }
    }
}

static int pause_screen(void)
{
    printf(DIM "\n  Press Enter to continue..." OFF);
    char buf[16];
    return read_line(stdin, buf, sizeof buf);
}

/* ---------- actions ---------- */

static void show_records(Data *d)
{
    size_t pages = (d->n + PAGE - 1) / PAGE, page = 0;
    char buf[32];
    for (;;) {
        header(d);
        rule("RECORDS");
        printf("  page %zu/%zu   " DIM "n" OFF " next  " DIM "p" OFF " prev  "
               DIM "f/l" OFF " first/last  " DIM "Enter" OFF " back\n\n", page + 1, pages);
        printf("     " CYAN "%6s" OFF "   " CYAN "%21s" OFF "   " CYAN "%5s\n" OFF,
               "#", "time", "type");
        size_t from = page * PAGE, to = from + PAGE < d->n ? from + PAGE : d->n;
        for (size_t i = from; i < to; i++)
            printf("   %6zu   %21s   %5d\n", i, time_str(d->ts[i]), d->ty[i]);
        printf(DIM "\n  %zu records total\n" OFF, d->n);
        printf("  " DIM "page" OFF " [n/p/f/l/Enter]: ");
        if (!read_line(stdin, buf, sizeof buf))
            return;
        const char *s = buf + strspn(buf, " \t");
        char key = (char)tolower((unsigned char)*s);
        if (!*s || key == 'q' || key == '0')
            return;
        if (key == 'n' || *s == '>')
            page = (page + 1) % pages;
        else if (key == 'p' || *s == '<')
            page = (page + pages - 1) % pages;
        else if (key == 'f')
            page = 0;
        else if (key == 'l')
            page = pages - 1;
    }
}

static void count_query(Data *d)
{
    uint64_t x, y, a, b;
    uint64_t dx = d->busiest, dy = SIGMA - 1;
    if (!ask_default("type X (from)", 0, SIGMA - 1, dx, &x) ||
        !ask_default("type Y (to)", x, SIGMA - 1, dy, &y) ||
        !ask_default("time A (from)", 0, UINT64_MAX, d->n ? d->tmin : 0, &a) ||
        !ask_default("time B (to)", a, UINT64_MAX, d->n ? d->tmax : UINT64_MAX, &b))
        return;
    build_index(d);

    size_t l, r, brute = 0, shown[MATCHES];
    size_t nshown = 0;
    ev_range(&d->ix, a, b, &l, &r);
    size_t wt = wt_range_count(d->ix.wt, (int)x, (int)y, l, r);
    for (size_t i = 0; i < d->n; i++)
        if (d->ts[i] >= a && d->ts[i] <= b && d->ty[i] >= x && d->ty[i] <= y) {
            if (nshown < MATCHES)
                shown[nshown++] = i;
            brute++;
        }

    putchar('\n');
    rule("RESULT");
    printf("  " GREEN "%zu" OFF " events of type " CYAN "%" PRIu64 "..%" PRIu64 OFF
           " in [%s, %s]\n", wt, x, y, time_str(a), time_str(b));
    printf("  PGM window: positions " IRIS "%zu..%zu" OFF DIM " (%zu records)" OFF "\n",
           l, r ? r - 1 : 0, r - l);
    printf("  indexed " GREEN "%zu" OFF "   scan check %s%zu%s  %s\n",
           wt, wt == brute ? GREEN : RED, brute, OFF,
           wt == brute ? GREEN "✓ match" OFF : RED "✗ MISMATCH" OFF);
    if (nshown) {
        printf(DIM "\n  first %zu matching events:\n" OFF, nshown);
        for (size_t k = 0; k < nshown; k++)
            printf("     %6zu   %21s   type %d\n",
                   shown[k], time_str(d->ts[shown[k]]), d->ty[shown[k]]);
        if (brute > nshown)
            printf(DIM "     ... %zu more\n" OFF, brute - nshown);
    } else {
        printf(DIM "\n  no matching events in this window\n" OFF);
    }
    note(d, "%zu events · type %" PRIu64 "..%" PRIu64 " · %s",
         wt, x, y, time_str(a));
}

static void first_query(Data *d)
{
    uint64_t x, a, v;
    if (!ask_default("type X", 0, SIGMA - 1, (uint64_t)d->busiest, &x) ||
        !ask_default("time A (from)", 0, UINT64_MAX, d->n ? d->tmin : 0, &a))
        return;
    build_index(d);

    putchar('\n');
    rule("RESULT");
    if (first_after(&d->ix, (int)x, a, &v)) {
        size_t p = pgm_lookup(&d->ix.pgm, a);
        int64_t pos = wt_select(d->ix.wt, (int)x, wt_rank(d->ix.wt, (int)x, p) + 1);
        printf("  " GREEN "first type %" PRIu64 " event" OFF " at or after %s:\n", x, time_str(a));
        printf("     " IRIS "%s" OFF "   " DIM "(position %" PRId64 ")" OFF "\n",
               time_str(v), pos);
        note(d, "first type %" PRIu64 " @ %s", x, time_str(v));
    } else {
        printf(AMBER "  no type %" PRIu64 " event at or after %s\n" OFF, x, time_str(a));
        note(d, "no type %" PRIu64 " event after %s", x, time_str(a));
    }
}

static void load_file(Data *d)
{
    char buf[256], path[256];
    printf(DIM "  Enter=../data/loghub/bgl_records.txt\n" OFF);
    printf("  file: ");
    if (!read_line(stdin, buf, sizeof buf))
        return;
    const char *s = buf + strspn(buf, " \t");
    snprintf(path, sizeof path, "%s", *s ? buf : "../data/loghub/bgl_records.txt");
    size_t len = strlen(path);
    while (len && isspace((unsigned char)path[len - 1]))
        path[--len] = '\0';
    FILE *f = fopen(path, "r");
    if (!f && !*s) {   /* works whether launched from app/ or the project root */
        snprintf(path, sizeof path, "data/loghub/bgl_records.txt");
        f = fopen(path, "r");
    }
    if (!f) {
        printf(RED "  Cannot open \"%s\".\n" OFF, path);
        return;
    }
    read_records(d, f, 0);
    fclose(f);
}

static void generate(Data *d)
{
    uint64_t n, seed;
    if (!ask_default("how many events", 1, MAXN, 100000, &n) ||
        !ask_default("random seed", 0, UINT64_MAX, 42, &seed))
        return;
    char msg[96];
    snprintf(msg, sizeof msg, "generating %" PRIu64 " events...", n);
    printf(CYAN "  %s\n" OFF, msg);
    if (reset(d, (size_t)n)) {
        gen_events((size_t)n, seed, d->ty, d->ts);
        refresh_stats(d);
        note(d, "%zu generated events · seed %" PRIu64, d->n, seed);
    }
}

int main(void)
{
    Data d = {0};
    uint64_t c;
    setvbuf(stdout, NULL, _IONBF, 0);   /* prompts show before input is read */

    for (;;) {
        header(&d);
        type_mix(&d);
        menu();
        if (!ask_choice(&c) || c == 0)
            break;

        switch (c) {
        case 1:
            printf("  One " CYAN "time type" OFF " per line (type 0..31). Empty line to finish.\n");
            read_records(&d, stdin, 1);
            if (d.n)
                note(&d, "%zu events typed in", d.n);
            break;
        case 2:
            generate(&d);
            break;
        case 3:
            if (!d.n)
                printf(RED "  No records yet: use 1, 2 or 6 first.\n" OFF);
            else
                show_records(&d);
            continue;               /* show_records has its own paging screen */
        case 4:
            if (!d.n) {
                printf(RED "  No records yet: use 1, 2 or 6 first.\n" OFF);
                break;
            }
            count_query(&d);
            break;
        case 5:
            if (!d.n) {
                printf(RED "  No records yet: use 1, 2 or 6 first.\n" OFF);
                break;
            }
            first_query(&d);
            break;
        case 6:
            load_file(&d);
            if (d.n)
                note(&d, "%zu events loaded", d.n);
            break;
        default:
            break;
        }
        if (d.n && !d.ix.wt)
            build_index(&d);
        if (!pause_screen())
            break;
    }

    if (d.n)
        ev_free(&d.ix);
    free(d.ts);
    free(d.ty);
    printf(OFF "\n  Bye.\n");
    return 0;
}
