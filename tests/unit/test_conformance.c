/* Conformance: every file listed in tests/conformance/expected.txt must run without errors and
 * give exactly the listed result hash. Run from the repository root. Lines: "HASH  PATH". */
#include "plob3d.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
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

/* A host over the repository: a path resolves against the referencing file's directory. The id is
 * the joined path, so it works the same on every platform. */
static int dir_resolve(void *user, const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen) {
    const char *slash = strrchr(from, '/');
    (void)user;
    (void)err;
    (void)errlen;
    if (slash) snprintf(id, idlen, "%.*s/%s", (int)(slash - from), from, path);
    else snprintf(id, idlen, "%s", path);
    return 0;
}

static int dir_fetch(void *user, const char *id, plob_bytes *out, char *err, size_t errlen) {
    size_t len;
    char *d = slurp(id, &len);
    (void)user;
    if (!d) {
        snprintf(err, errlen, "can't read %s", id);
        return 1;
    }
    out->data = (const uint8_t *)d;
    out->size = len;
    return 0;
}

static void dir_release(void *user, const char *id, plob_bytes *b) {
    (void)user;
    (void)id;
    free((void *)b->data);
}

static plob_host dir_host(void) {
    plob_host h;
    memset(&h, 0, sizeof h);
    h.resolve = dir_resolve;
    h.fetch = dir_fetch;
    h.release = dir_release;
    return h;
}

/* FNV-1a 64 over every bake of the result, in order (RGBA8 bytes; file textures through the
 * directory host). */
static int bake_hash(plob_result *r, char *out) {
    uint64_t h = 0xcbf29ce484222325ULL;
    int i, k;
    for (i = 0; i < plob_result_bake_count(r); i++) {
        plob_bake_info b = plob_result_bake(r, i);
        size_t n = (size_t)b.width * (size_t)b.height * 4, j;
        uint8_t *px = (uint8_t *)malloc(n);
        char err[256];
        if (!px || plob_bake(r, i, px, err, sizeof err) != 0) {
            free(px);
            return 1;
        }
        for (j = 0; j < n; j++) {
            h ^= px[j];
            h *= 0x100000001b3ULL;
        }
        free(px);
    }
    for (k = 0; k < 16; k++) out[k] = "0123456789abcdef"[(h >> (60 - 4 * k)) & 15];
    out[16] = 0;
    return 0;
}

/* tests/conformance/bakes.txt: "HASH  PATH" lines pin the baked images of a model. */
static int check_bakes(int print) {
    FILE *f = fopen("tests/conformance/bakes.txt", "r");
    char line[1200];
    int total = 0, bad = 0;
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        char hash[64], path[1024], got[17];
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
        {
            plob_host host = dir_host();
            r = plob_run_with(p, PLOB_ALL_STEPS, &host);
        }
        if (!plob_result_ok(r) || bake_hash(r, got)) {
            printf("ERROR    %s (bakes)\n", path);
            bad++;
        } else if (print) {
            printf("%s  %s\n", got, path);
        } else if (strcmp(got, hash) != 0) {
            printf("MISMATCH %s bakes: expected %s, got %s\n", path, hash, got);
            bad++;
        }
        plob_result_free(r);
        plob_program_free(p);
        free(src);
    }
    fclose(f);
    if (!print) printf("bakes: %d/%d files match\n", total - bad, total);
    return bad;
}

/* tests/conformance/materials.txt: "HASH  PATH" lines pin a material's every channel at its
 * reference grid: FNV-1a 64 over the binary32 values (little-endian bytes), channels in order. */
/* Build hashes (spec/files.md) of the files in builds.txt: models that use other files, resolved
 * from their directory. */
static int check_builds(int print) {
    FILE *f = fopen("tests/conformance/builds.txt", "r");
    char line[1200];
    int total = 0, bad = 0;
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        char hash[64], path[1024], err[300];
        size_t len;
        char *src;
        const char *got;
        plob_program *p;
        plob_result *r;
        plob_host host = dir_host();
        if (line[0] == '#' || sscanf(line, "%63s %1023s", hash, path) != 2) continue;
        total++;
        src = slurp(path, &len);
        if (!src) {
            printf("MISSING  %s\n", path);
            bad++;
            continue;
        }
        p = plob_load(src, len, path);
        free(src);
        r = plob_run_with(p, PLOB_ALL_STEPS, &host);
        got = plob_result_ok(r) ? plob_result_build_hash(r, err, sizeof err) : NULL;
        if (!got) {
            printf("ERROR    %s (build hash)\n", path);
            bad++;
        } else if (print) printf("%s  %s\n", got, path);
        else if (strcmp(got, hash) != 0) {
            printf("MISMATCH %s build: expected %s, got %s\n", path, hash, got);
            bad++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    fclose(f);
    if (!print) printf("builds: %d/%d files match\n", total - bad, total);
    return bad;
}

static int check_materials(int print) {
    FILE *f = fopen("tests/conformance/materials.txt", "r");
    char line[1200];
    int total = 0, bad = 0;
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        char hash[64], path[1024], got[17];
        size_t len, q, n;
        char *src, err[300];
        plob_mat *m;
        plob_mat_info info;
        plob_mat_eval *e;
        plob_host host = dir_host();
        uint64_t h = 0xcbf29ce484222325ULL;
        int k, nc;
        if (line[0] == '#' || sscanf(line, "%63s %1023s", hash, path) != 2) continue;
        total++;
        src = slurp(path, &len);
        if (!src) {
            printf("MISSING  %s\n", path);
            bad++;
            continue;
        }
        m = plob_mat_load(src, len, path);
        free(src);
        info = plob_mat_get_info(m);
        e = plob_mat_ok(m) ? plob_mat_begin(m, info.ref_width, info.ref_height, (1u << PLOB_CH_COUNT) - 1, &host, err, sizeof err) : NULL;
        if (!e) {
            printf("ERROR    %s (material)\n", path);
            bad++;
            plob_mat_free(m);
            continue;
        }
        plob_mat_run(e);
        for (k = 0; k < PLOB_CH_COUNT; k++) {
            const float *v = plob_mat_channel(e, k, &nc);
            n = (size_t)info.ref_width * (size_t)info.ref_height * (size_t)nc;
            for (q = 0; q < n; q++) {
                uint32_t b;
                memcpy(&b, &v[q], 4);
                h = (h ^ (b & 0xff)) * 0x100000001b3ULL;
                h = (h ^ ((b >> 8) & 0xff)) * 0x100000001b3ULL;
                h = (h ^ ((b >> 16) & 0xff)) * 0x100000001b3ULL;
                h = (h ^ (b >> 24)) * 0x100000001b3ULL;
            }
        }
        for (k = 0; k < 16; k++) got[k] = "0123456789abcdef"[(h >> (60 - 4 * k)) & 15];
        got[16] = 0;
        if (print) printf("%s  %s\n", got, path);
        else if (strcmp(got, hash) != 0) {
            printf("MISMATCH %s material: expected %s, got %s\n", path, hash, got);
            bad++;
        }
        plob_mat_end(e);
        plob_mat_free(m);
    }
    fclose(f);
    if (!print) printf("materials: %d/%d files match\n", total - bad, total);
    return bad;
}

static int check_models(void) {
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
        {
            plob_host host = dir_host(); /* material files resolve from the model's directory */
            r = plob_run_with(p, PLOB_ALL_STEPS, &host);
        }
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

/* Everything, or one part by its name: CTest runs the parts side by side. */
int main(int argc, char **argv) {
    const char *part = argc > 1 ? argv[1] : "all";
    int all = !strcmp(part, "all"), known = all, bad = 0;
    if (!strcmp(part, "--print-bakes")) return check_bakes(1);
    if (!strcmp(part, "--print-materials")) return check_materials(1);
    if (!strcmp(part, "--print-builds")) return check_builds(1);
    if (all || !strcmp(part, "models")) known = 1, bad += check_models();
    if (all || !strcmp(part, "bakes")) known = 1, bad += check_bakes(0);
    if (all || !strcmp(part, "materials")) known = 1, bad += check_materials(0);
    if (all || !strcmp(part, "builds")) known = 1, bad += check_builds(0);
    if (!known) fprintf(stderr, "test_conformance: no part '%s' (models, bakes, materials, builds)\n", part);
    return bad != 0 || !known;
}
