/* Conformance: every file listed in tests/conformance/expected.txt must run without errors and
 * give exactly the listed result hash. Run from the repository root. Lines: "HASH  PATH". */
#include "plob3d.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    char *b;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = (char *)malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) n = 0;
    fclose(f);
    b[n] = 0;
    *len = (size_t)n;
    return b;
}

int main(void) {
    FILE *f = fopen("tests/conformance/expected.txt", "r");
    char line[1200];
    int total = 0, bad = 0;
    if (!f) {
        fprintf(stderr, "test_conformance: run from the repository root (tests/conformance/expected.txt)\n");
        return 1;
    }
    while (fgets(line, sizeof line, f)) {
        char hash[64], path[1024];
        size_t len;
        char *src;
        plob_program *p;
        plob_result *r;
        if (line[0] == '#' || sscanf(line, "%63s %1023s", hash, path) != 2) continue;
        total++;
        src = slurp(path, &len);
        if (!src) {
            printf("MISSING  %s\n", path);
            bad++;
            continue;
        }
        p = plob_load(src, len, path);
        r = plob_run(p, PLOB_ALL_STEPS);
        if (!plob_result_ok(r)) {
            int i;
            printf("ERROR    %s\n", path);
            for (i = 0; i < plob_result_diag_count(r); i++)
                if (plob_result_diag(r, i)->severity == PLOB_ERROR)
                    printf("         line %d: %s\n", plob_result_diag(r, i)->line, plob_result_diag(r, i)->message);
            bad++;
        } else if (strcmp(plob_result_hash(r), hash) != 0) {
            printf("MISMATCH %s: expected %s, got %s\n", path, hash, plob_result_hash(r));
            bad++;
        }
        plob_result_free(r);
        plob_program_free(p);
        free(src);
    }
    fclose(f);
    printf("conformance: %d/%d files match\n", total - bad, total);
    return bad != 0 || total == 0;
}
