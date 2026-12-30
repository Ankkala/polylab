/* plob unused: the steps a model would be the same without.
 *
 * A file is every step that made the model, and steps outlive their use: a part painted again
 * later, a tag its faces have already, a selection whose operation is gone. Here each step is left
 * out in turn and the model run again. It is unused if the result hash stays and no warning comes
 * up, and it stays left out while the rest are tried: without all the steps listed together the
 * model is the same (of two that do the same, the first is listed).
 *
 * A step can be unused by chance, moving a part where it stands already because a constant has the
 * value it has: the list is for a modeler to read, not to apply.
 *
 * Kept: checks (`expect`, `allow`, and `expect:` on a selection that something uses) and
 * `select.none`. A selection is unused when nothing could be selected in its place, not whenever
 * the step before happens to select the same: written out it says what the next step is about. */
#include "plob3d.h"
#include "plob_tools.h"

#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <pthread.h>
#endif

typedef struct outcome {
    int ok, warnings;
    char hash[32];
} outcome;

/* Warnings that stay to the end: a later step resolves the others. */
static int lasting_warnings(const plob_result *r) {
    int k, n = 0;
    for (k = 0; k < plob_result_diag_count(r); k++) n += !plob_result_diag(r, k)->transient;
    return n;
}

static outcome run_text(const char *src, size_t len, const char *path, const plob_host *host, plob_refs *refs) {
    outcome o;
    plob_program *p = plob_load(src, len, path);
    memset(&o, 0, sizeof o);
    if (p && plob_program_ok(p)) {
        plob_result *r = plob_run_refs(p, PLOB_ALL_STEPS, host, refs);
        o.ok = plob_result_ok(r);
        o.warnings = lasting_warnings(r);
        if (o.ok) snprintf(o.hash, sizeof o.hash, "%s", plob_result_hash(r));
        plob_result_free(r);
    }
    plob_program_free(p);
    return o;
}

/* Where source line `line` (from 1) starts. */
static size_t line_start(const char *s, size_t len, int line) {
    size_t i = 0;
    while (line > 1 && i < len)
        if (s[i++] == '\n') line--;
    return i;
}

/* Lines a..b blanked, so that the others keep their numbers; `instead` is written in their place
 * if it fits (a statement is always longer than the "select.none" put here for a selection). */
static int blank_lines(char *s, size_t len, int a, int b, const char *instead) {
    size_t i, from = line_start(s, len, a), to = line_start(s, len, b + 1), n = strlen(instead);
    size_t eol = from;
    while (eol < to && s[eol] != '\n') eol++;
    if (n > eol - from) return 0;
    for (i = from; i < to; i++)
        if (s[i] != '\n' && s[i] != '\r') s[i] = ' ';
    memcpy(s + from, instead, n);
    return 1;
}

static int same(const outcome *a, const outcome *b) {
    return b->ok && !strcmp(a->hash, b->hash) && b->warnings <= a->warnings;
}

#define MAX_TRIALS 16

static int is_select(const char *op) { return !strncmp(op, "select.", 7); }

static int never_unused(const char *op) {
    return !strcmp(op, "expect") || !strcmp(op, "allow") || !strcmp(op, "select.none") || !strcmp(op, "select.mode");
}

/* One step left out of `now`, the file without the steps found so far. Several are tried at once:
 * each has references of its own (plob_refs serves one run at a time). */
typedef struct trial {
    const char *path, *now;
    size_t len;
    const plob_host *host;
    plob_refs *refs;
    const outcome *base;
    plob_step_info step;
    char *text; /* scratch, len + 1 */
    int unused;
} trial;

static void *try_without(void *arg) {
    trial *t = (trial *)arg;
    outcome o;
    t->unused = 0;
    if (is_select(t->step.op)) {
        memcpy(t->text, t->now, t->len + 1);
        if (!blank_lines(t->text, t->len, t->step.line, t->step.end_line, "select.none")) return NULL;
        o = run_text(t->text, t->len, t->path, t->host, t->refs);
        if (!same(t->base, &o)) return NULL;
    }
    memcpy(t->text, t->now, t->len + 1);
    blank_lines(t->text, t->len, t->step.line, t->step.end_line, "");
    o = run_text(t->text, t->len, t->path, t->host, t->refs);
    t->unused = same(t->base, &o);
    return NULL;
}

static void try_all(trial *t, int n) {
    int i;
#ifndef _WIN32
    pthread_t th[MAX_TRIALS];
    int started[MAX_TRIALS];
    for (i = 1; i < n; i++) started[i] = pthread_create(&th[i], NULL, try_without, &t[i]) == 0;
    try_without(&t[0]);
    for (i = 1; i < n; i++) {
        if (started[i]) pthread_join(th[i], NULL);
        else try_without(&t[i]);
    }
#else
    for (i = 0; i < n; i++) try_without(&t[i]);
#endif
}

static int unused_in(const char *path) {
    size_t len;
    char *src = read_file(path, &len), *now;
    plob_host host = tools_host();
    plob_program *p;
    plob_result *r;
    outcome base;
    trial t[MAX_TRIALS];
    char *gone;
    int *cand;
    int n, s, k, again, count = 0, last_use = 0, ntrials = mat_cpus();
    if (!src) {
        fprintf(stderr, "plob: can't read %s\n", path);
        return 1;
    }
    p = plob_load(src, len, path);
    r = tools_run(p, PLOB_ALL_STEPS);
    if (!plob_result_ok(r)) {
        for (k = 0; k < plob_result_diag_count(r); k++) print_diag(stdout, path, plob_result_diag(r, k), p);
        printf("%s: FAILED\n", path);
        plob_result_free(r);
        plob_program_free(p);
        free(src);
        return 1;
    }
    base.ok = 1;
    base.warnings = lasting_warnings(r);
    snprintf(base.hash, sizeof base.hash, "%s", plob_result_hash(r));
    plob_result_free(r);

    n = plob_program_step_count(p);
    gone = (char *)calloc((size_t)n + 1, 1);
    cand = (int *)malloc(sizeof(int) * ((size_t)n + 1));
    now = (char *)malloc(len + 1);
    memcpy(now, src, len + 1);
    if (ntrials < 1) ntrials = 1;
    if (ntrials > MAX_TRIALS) ntrials = MAX_TRIALS;
    for (k = 0; k < ntrials; k++) {
        t[k].path = path;
        t[k].now = now;
        t[k].len = len;
        t[k].host = &host;
        t[k].refs = plob_refs_new();
        t[k].base = &base;
        t[k].text = (char *)malloc(len + 1);
    }
    for (s = 1; s <= n; s++) /* the file may end with a selection: what a render shows */
        if (!is_select(plob_program_step(p, s).op)) last_use = s;
    do { /* again: a selection is unused once the steps using it are gone */
        int nc = 0, i = 0;
        again = 0;
        for (s = 1; s <= n; s++) {
            const char *op = plob_program_step(p, s).op;
            if (!gone[s] && !never_unused(op) && !(is_select(op) && s > last_use)) cand[nc++] = s;
        }
        while (i < nc) {
            int m = nc - i < ntrials ? nc - i : ntrials;
            for (k = 0; k < m; k++) t[k].step = plob_program_step(p, cand[i + k]);
            try_all(t, m);
            for (k = 0; k < m && !t[k].unused; k++) {}
            if (k < m) { /* the ones after it are tried again, without it */
                memcpy(now, t[k].text, len + 1);
                gone[cand[i + k]] = 1;
                again = 1;
                count++;
                k++;
            }
            i += k;
        }
    } while (again);

    for (s = 1; s <= n; s++) {
        plob_step_info si = plob_program_step(p, s);
        size_t a, e;
        if (!gone[s]) continue;
        a = e = line_start(src, len, si.line);
        while (e < len && src[e] != '\n' && src[e] != '\r' && e - a < 100) e++;
        while (e > a && e < len && ((unsigned char)src[e] & 0xc0) == 0x80) e--; /* whole characters */
        printf("%s:%d: %.*s%s\n", path, si.line, (int)(e - a), src + a,
               si.end_line > si.line || (e < len && src[e] != '\n' && src[e] != '\r') ? " ..." : "");
    }
    printf("%s: %d of %d steps unused%s\n", path, count, n, count ? ": without them the model is the same" : "");
    for (k = 0; k < ntrials; k++) {
        plob_refs_free(t[k].refs);
        free(t[k].text);
    }
    plob_program_free(p);
    free(gone);
    free(cand);
    free(now);
    free(src);
    return 0;
}

int cmd_unused(int argc, char **argv) {
    int i, bad = 0;
    if (argc < 1) {
        fprintf(stderr, "usage: plob unused FILE...\n");
        return 2;
    }
    for (i = 0; i < argc; i++) bad |= unused_in(argv[i]);
    return bad;
}
