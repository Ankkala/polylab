/* The language front end and diagnostics: every bad input gives the right error code at the
 * right line; good inputs run; the API reports steps and geometry. */
#include "plob3d.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

static double dm_abs_t(double x) { return x < 0 ? -x : x; }

static plob_result *run(const char *src, plob_program **pp) {
    plob_program *p = plob_load(src, strlen(src), "test.plob");
    plob_result *r = plob_run(p, PLOB_ALL_STEPS);
    *pp = p;
    return r;
}

/* The first error must have this code (and line, when line > 0). */
static void expect_error(const char *name, const char *src, const char *code, int line) {
    plob_program *p;
    plob_result *r = run(src, &p);
    const plob_diag *err = NULL;
    int i;
    for (i = 0; i < plob_result_diag_count(r) && !err; i++)
        if (plob_result_diag(r, i)->severity == PLOB_ERROR) err = plob_result_diag(r, i);
    if (!err) {
        printf("FAIL %s: expected error [%s], got none\n", name, code);
        failures++;
    } else if (strcmp(err->code, code) != 0 || (line > 0 && err->line != line)) {
        printf("FAIL %s: expected [%s] at line %d, got [%s] at line %d: %s\n", name, code, line, err->code, err->line, err->message);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

static void expect_ok(const char *name, const char *src, int verts, int faces) {
    plob_program *p;
    plob_result *r = run(src, &p);
    plob_mesh m;
    plob_result_mesh(r, &m);
    if (!plob_result_ok(r)) {
        int i;
        printf("FAIL %s: expected success\n", name);
        for (i = 0; i < plob_result_diag_count(r); i++)
            printf("     %s line %d: %s\n", plob_result_diag(r, i)->code, plob_result_diag(r, i)->line, plob_result_diag(r, i)->message);
        failures++;
    } else if ((verts >= 0 && m.nverts != verts) || (faces >= 0 && m.nfaces != faces)) {
        printf("FAIL %s: expected %d verts %d faces, got %d %d\n", name, verts, faces, m.nverts, m.nfaces);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

static void expect_warning(const char *name, const char *src, const char *code) {
    plob_program *p;
    plob_result *r = run(src, &p);
    int i, found = 0;
    for (i = 0; i < plob_result_diag_count(r); i++)
        if (plob_result_diag(r, i)->severity == PLOB_WARNING && !strcmp(plob_result_diag(r, i)->code, code)) found = 1;
    if (!found) {
        printf("FAIL %s: expected warning [%s]\n", name, code);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

static void expect_no_warning(const char *name, const char *src, const char *code) {
    plob_program *p;
    plob_result *r = run(src, &p);
    int i;
    for (i = 0; i < plob_result_diag_count(r); i++)
        if (!strcmp(plob_result_diag(r, i)->code, code)) {
            printf("FAIL %s: unexpected [%s] %s\n", name, code, plob_result_diag(r, i)->message);
            failures++;
        }
    plob_result_free(r);
    plob_program_free(p);
}

/* A host with in-memory files, for references and the build hash. */
typedef struct mem_host {
    const char *names[4];
    const char *data[4];
    int fetches;
} mem_host;

static int mem_resolve(void *user, const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen) {
    mem_host *h = (mem_host *)user;
    int i;
    for (i = 0; i < 4 && h->names[i]; i++)
        if (!strcmp(h->names[i], path)) {
            snprintf(id, idlen, "mem:%s:%s", from, path);
            return 0;
        }
    snprintf(err, errlen, "no file %s", path);
    return 1;
}

static int mem_fetch(void *user, const char *id, plob_bytes *out, char *err, size_t errlen) {
    mem_host *h = (mem_host *)user;
    int i;
    h->fetches++;
    for (i = 0; i < 4 && h->names[i]; i++)
        if (strstr(id, h->names[i])) {
            out->data = (const uint8_t *)h->data[i];
            out->size = strlen(h->data[i]);
            return 0;
        }
    snprintf(err, errlen, "gone");
    return 1;
}

static plob_host mem_host_of(mem_host *h) {
    plob_host host;
    memset(&host, 0, sizeof host);
    host.user = h;
    host.resolve = mem_resolve;
    host.fetch = mem_fetch;
    return host;
}

/* run src with a memory host holding a material (and an image it uses); the first error's code */
static const char *run_mat_model(const char *src, const char *mat, plob_result **out, plob_program **pout) {
    static char code[64];
    plob_program *p = plob_load(src, strlen(src), "models/m.plob");
    static mem_host mh; /* the result keeps the host for the build hash */
    plob_host host;
    plob_result *r;
    int i;
    memset(&mh, 0, sizeof mh);
    mh.names[0] = "../scan.png", mh.data[0] = "image bytes";
    mh.names[1] = "materials/m.plobmat", mh.data[1] = mat;
    host = mem_host_of(&mh);
    r = plob_run_with(p, PLOB_ALL_STEPS, &host);
    code[0] = 0;
    for (i = 0; i < plob_result_diag_count(r); i++)
        if (plob_result_diag(r, i)->severity == PLOB_ERROR) {
            snprintf(code, sizeof code, "%s", plob_result_diag(r, i)->code);
            break;
        }
    if (out) {
        *out = r;
        *pout = p;
    } else {
        plob_result_free(r);
        plob_program_free(p);
    }
    return code;
}

static void test_material_files(void) {
    static const char *MAT = "plobmat 0.1\ngraph 'm', tile: [2, 0.5]\nparam age = 0.3, range: [0, 1]\nparam tint = [1, 0.5, 0.2]\n"
                             "let s = image('../scan.png')\noutput baseColor: s * tint * (1 - age), roughness: age\n";
    static const char *MODEL = "plob3d 0.1\nmaterial.define 'brick', from: 'materials/m.plobmat', params: { tint: [0.5, 0.5, 0.5], age: 0.75 }\n"
                               "add.cube size: 1\nmaterial 'brick'\nuv.box\n";
    static const struct {
        const char *what, *src, *mat, *code;
    } errs[] = {
        {"no such param", "plob3d 0.1\nmaterial.define 'b', from: 'materials/m.plobmat', params: { rust: 1 }\n", NULL, "arguments"},
        {"param kind", "plob3d 0.1\nmaterial.define 'b', from: 'materials/m.plobmat', params: { tint: 1 }\n", NULL, "arguments"},
        {"color and from", "plob3d 0.1\nmaterial.define 'b', from: 'materials/m.plobmat', color: [1, 0, 0]\n", NULL, "arguments"},
        {"params without from", "plob3d 0.1\nmaterial.define 'b', params: { age: 1 }\n", NULL, "arguments"},
        {"missing file", "plob3d 0.1\nmaterial.define 'b', from: 'materials/x.plobmat'\n", NULL, "unresolved"},
        {"material with errors", "plob3d 0.1\nmaterial.define 'b', from: 'materials/m.plobmat'\n",
         "plobmat 0.1\ngraph 'm'\noutput baseColor: noise.fbmm(size: 1)\n", "material"},
        {"material version", "plob3d 0.1\nmaterial.define 'b', from: 'materials/m.plobmat'\n", "plobmat 9.9\ngraph 'm'\noutput roughness: 1\n",
         "version"},
        {"path from an expression", "plob3d 0.1\nlet f = 'materials/m.plobmat'\nmaterial.define 'b', from: f\n", NULL, "path"},
        {"frame texture on a file material",
         "plob3d 0.1\ntexture 't', size: [8, 8]\nmaterial.define 'b', from: 'materials/m.plobmat'\n"
         "material.animate 'b', frames: [{ duration: 1, texture: 't' }]\n",
         NULL, "arguments"},
    };
    plob_result *r;
    plob_program *p;
    plob_material mt;
    const plob_mat *mf;
    char err[256];
    int i;
    for (i = 0; i < (int)(sizeof errs / sizeof errs[0]); i++) {
        const char *code = run_mat_model(errs[i].src, errs[i].mat ? errs[i].mat : MAT, NULL, NULL);
        if (strcmp(code, errs[i].code) != 0) {
            printf("FAIL material file, %s: expected %s, got '%s'\n", errs[i].what, errs[i].code, code);
            failures++;
        }
    }
    /* the material and its params; its tile drives uv.box */
    if (run_mat_model(MODEL, MAT, &r, &p)[0]) {
        printf("FAIL material file: the model has errors\n");
        failures++;
        return;
    }
    for (i = 0; i < plob_result_material_count(r) && strcmp(plob_result_material(r, i).name, "brick"); i++) {
    }
    mt = plob_result_material(r, i);
    mf = plob_result_material_file(r, i);
    if (!mt.file || strcmp(mt.file, "materials/m.plobmat") || mt.tile[0] != 2 || mt.tile[1] != 0.5 || !mf ||
        plob_mat_param_get(mf, 0).value[0] != 0.75 || plob_mat_param_get(mf, 1).value[1] != 0.5) {
        printf("FAIL material file: the result's material (%s, tile %g x %g, %p)\n", mt.file ? mt.file : "no file", mt.tile[0], mt.tile[1],
               (const void *)mf);
        failures++;
    } else {
        /* every face of the 1 m cube: 1 m of a 2 m x 0.5 m tile is u 0.5 across and v 2 */
        plob_mesh me;
        int f, k, ok = 0;
        plob_result_mesh(r, &me);
        for (f = 0; f < me.nfaces; f++) {
            double umin = 1e9, umax = -1e9, vmin = 1e9, vmax = -1e9;
            for (k = 0; k < me.face_size[f]; k++) {
                double u = me.corner_uvs[2 * (me.face_start[f] + k)], v = me.corner_uvs[2 * (me.face_start[f] + k) + 1];
                umin = u < umin ? u : umin, umax = u > umax ? u : umax, vmin = v < vmin ? v : vmin, vmax = v > vmax ? v : vmax;
            }
            if (umax - umin == 0.5 && vmax - vmin == 2) ok++;
        }
        if (ok != 6) {
            printf("FAIL material file: uv.box at the material's tile (%d faces)\n", ok);
            failures++;
        }
    }
    if (plob_program_reference_count(p) != 1 || plob_program_reference(p, 0).kind != PLOB_REF_MATERIAL) {
        printf("FAIL material file: the reference\n");
        failures++;
    }
    /* the build hash reads the material and the image it uses */
    if (!plob_result_build_hash(r, err, sizeof err) || plob_result_dependency_count(r) != 2 ||
        plob_result_dependency(r, 1).kind != PLOB_REF_IMAGE || strcmp(plob_result_dependency(r, 1).path, "../scan.png") ||
        strcmp(plob_result_dependency(r, 1).from, plob_result_dependency(r, 0).id)) {
        printf("FAIL material file: build hash and dependencies (%s)\n", err);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* a host over named strings: a path is its own id */
typedef struct files_host {
    const char *names[8];
    const char *data[8];
    int fetches;
} files_host;

static int files_resolve(void *user, const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen) {
    files_host *h = (files_host *)user;
    int i;
    (void)from;
    for (i = 0; i < 8 && h->names[i]; i++)
        if (!strcmp(h->names[i], path)) {
            snprintf(id, idlen, "%s", path);
            return 0;
        }
    snprintf(err, errlen, "no file %s", path);
    return 1;
}

static int files_fetch(void *user, const char *id, plob_bytes *out, char *err, size_t errlen) {
    files_host *h = (files_host *)user;
    int i;
    h->fetches++;
    for (i = 0; i < 8 && h->names[i]; i++)
        if (!strcmp(h->names[i], id)) {
            out->data = (const uint8_t *)h->data[i];
            out->size = strlen(h->data[i]);
            return 0;
        }
    snprintf(err, errlen, "gone");
    return 1;
}

static files_host FH;

static plob_result *run_files(const char *src, plob_program **pp) {
    plob_host host;
    memset(&host, 0, sizeof host);
    host.user = &FH;
    host.resolve = files_resolve;
    host.fetch = files_fetch;
    *pp = plob_load(src, strlen(src), "scene.plob");
    return plob_run_with(*pp, PLOB_ALL_STEPS, &host);
}

static const char *first_error_code(const plob_result *r) {
    int i;
    for (i = 0; i < plob_result_diag_count(r); i++)
        if (plob_result_diag(r, i)->severity == PLOB_ERROR) return plob_result_diag(r, i)->code;
    return "";
}

static int find_object(const plob_result *r, const char *name) {
    int i;
    for (i = 0; i < plob_result_object_count(r); i++)
        if (!strcmp(plob_result_object(r, i).name, name)) return i;
    return -1;
}

/* runs that share the models they reference (plob_run_refs) come out as they do by themselves, and run and
 * read each file once */
static void test_shared_references(void) {
    static const char *const SRC[4] = {
        "plob3d 0.1\nobject 'a', import: 'crate.plob'\nmove [1, 0, 0]\n",
        "plob3d 0.1\nobject 'b', import: 'crate.plob', params: { size: 2 }\ninstance 'c', of: 'stack.plob'\n",
        "plob3d 0.1\ninstance 'x', of: 'loop_a.plob'\n", /* an error leaves the others alone */
        "plob3d 0.1\ninstance 'd', of: 'stack.plob', at: [0, 3, 0]\nobject 'e', import: 'crate.plob'\n"};
    plob_program *p[4];
    plob_result *r[4];
    plob_refs *refs = plob_refs_new();
    plob_host host;
    int i, own = 0, shared = 0;
    memset(&FH, 0, sizeof FH);
    FH.names[0] = "crate.plob", FH.data[0] = "plob3d 0.1\nparam size = 1\nadd.cube size: size\n";
    FH.names[1] = "stack.plob", FH.data[1] = "plob3d 0.1\nobject 'low', import: 'crate.plob'\nobject 'high', import: 'crate.plob', at: [0, 0, 1]\n";
    FH.names[2] = "loop_a.plob", FH.data[2] = "plob3d 0.1\nobject 'l', import: 'loop_a.plob'\n";
    memset(&host, 0, sizeof host);
    host.user = &FH;
    host.resolve = files_resolve;
    host.fetch = files_fetch;
    for (i = 0; i < 4; i++) {
        plob_program *q;
        plob_result *alone;
        FH.fetches = 0;
        alone = run_files(SRC[i], &q);
        own += FH.fetches;
        FH.fetches = 0;
        p[i] = plob_load(SRC[i], strlen(SRC[i]), "scene.plob");
        r[i] = plob_run_refs(p[i], PLOB_ALL_STEPS, &host, refs);
        shared += FH.fetches;
        if (plob_result_ok(alone) != (i != 2) || plob_result_ok(r[i]) != (i != 2) || strcmp(plob_result_hash(alone), plob_result_hash(r[i])) != 0 ||
            strcmp(first_error_code(alone), first_error_code(r[i])) != 0) {
            printf("FAIL shared references %d: %s alone, %s sharing\n", i, plob_result_hash(alone), plob_result_hash(r[i]));
            failures++;
        }
        plob_result_free(alone);
        plob_program_free(q);
    }
    if (shared != 4 || own <= shared) { /* the crate twice, as it has params once, and the others */
        printf("FAIL shared references: %d files read, %d without sharing\n", shared, own);
        failures++;
    }
    for (i = 0; i < 4; i++) {
        plob_result_free(r[i]);
        plob_program_free(p[i]);
    }
    plob_refs_free(refs);
}

/* imports and instances (spec/operations.md) */
static void test_models_using_models(void) {
    static const char *CRATE = "plob3d 0.1\nparam size = 1, range: [0.5, 2]\nmaterial.define 'wood', color: [0.6, 0.4, 0.2]\n"
                               "add.cube size: size\nmaterial 'wood'\nmarker 'top', at: [0, 0, size / 2], dir: '+z'\n";
    static const char *PAIR = "plob3d 0.1\nobject 'a'\nadd.cube size: 1\nobject 'b'\nadd.cube size: 0.5, at: [3, 0, 0]\n"
                              "object 'helper', export: false\nadd.cube size: 9\nobject 'empty', export: false\n";
    static const struct {
        const char *what, *src, *code;
    } errs[] = {
        {"edit an instance", "plob3d 0.1\ninstance 'c', of: 'crate.plob'\nextrude 0.1\n", "instance"},
        {"drag on an instance", "plob3d 0.1\ninstance 'c', of: 'crate.plob'\ndrag [0, 0, 0], [1, 0, 0]\n", "instance"},
        {"moveTo nowhere on an instance", "plob3d 0.1\ninstance 'c', of: 'crate.plob'\nmoveTo pivot: 'origin'\n", "missing-option"},
        {"move near on an instance", "plob3d 0.1\ninstance 'c', of: 'crate.plob'\nmove x: 1, near: [0, 0, 0]\n", "instance"},
        {"falloff on an instance", "plob3d 0.1\ninstance 'c', of: 'crate.plob'\nmove [1, 0, 0], falloff: 1\n", "instance"},
        {"individual pivot", "plob3d 0.1\ninstance 'c', of: 'crate.plob'\nscale 2, pivot: 'individual'\n", "instance"},
        {"missing model", "plob3d 0.1\ninstance 'c', of: 'nope.plob'\n", "unresolved"},
        {"cycle", "plob3d 0.1\ninstance 'x', of: 'loop_a.plob'\n", "cycle"},
        {"unknown param", "plob3d 0.1\ninstance 'c', of: 'crate.plob', params: { sise: 2 }\n", "reference"},
        {"copy a missing object of several", "plob3d 0.1\nobject 'a'\nadd.cube\nobject 'b', from: ['a', 'c']\n", "unknown-object"},
        {"copy none", "plob3d 0.1\nobject 'a'\nadd.cube\nobject 'b', from: []\n", "arguments"},
        {"copy an instance with others", "plob3d 0.1\nobject 'a'\nadd.cube\ninstance 'c', of: 'crate.plob'\nobject 'b', from: ['a', 'c']\n", "instance"},
        {"import an empty object", "plob3d 0.1\nobject 'h', import: 'pair.plob#empty'\n", "topology"},
        {"import a missing object", "plob3d 0.1\nobject 'h', import: 'pair.plob#c'\n", "unknown-object"},
        {"material clash", "plob3d 0.1\nmaterial.define 'wood', color: [1, 0, 0]\nobject 'i', import: 'crate.plob'\n", "redefined"},
        {"same name twice", "plob3d 0.1\ninstance 'c', of: 'crate.plob'\ninstance 'c', of: 'crate.plob'\n", "redefined"},
    };
    plob_program *p;
    plob_result *r;
    int i;
    memset(&FH, 0, sizeof FH);
    FH.names[0] = "crate.plob", FH.data[0] = CRATE;
    FH.names[1] = "pair.plob", FH.data[1] = PAIR;
    FH.names[2] = "loop_a.plob", FH.data[2] = "plob3d 0.1\ninstance 'b', of: 'loop_b.plob'\n";
    FH.names[3] = "loop_b.plob", FH.data[3] = "plob3d 0.1\ninstance 'a', of: 'loop_a.plob'\n";
    for (i = 0; i < (int)(sizeof errs / sizeof errs[0]); i++) {
        r = run_files(errs[i].src, &p);
        if (strcmp(first_error_code(r), errs[i].code) != 0) {
            printf("FAIL models using models, %s: expected %s, got '%s'\n", errs[i].what, errs[i].code, first_error_code(r));
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    /* instances: transforms, params, one run per file and params */
    r = run_files("plob3d 0.1\ninstance 'c1', of: 'crate.plob', at: [2, 0, 0]\ninstance 'c2', of: 'crate.plob', at: [4, 0, 0], params: { size: 2 }\n"
                  "rotate 'z', 90\ninstance 'c3', of: 'crate.plob', at: [6, 0, 0]\nscale 2, pivot: 'origin'\n",
                  &p);
    {
        int c1 = find_object(r, "c1"), c2 = find_object(r, "c2"), c3 = find_object(r, "c3");
        plob_object o2 = c2 >= 0 ? plob_result_object(r, c2) : plob_result_object(r, 0), o3 = c3 >= 0 ? plob_result_object(r, c3) : o2;
        plob_mesh m;
        if (!plob_result_ok(r) || c1 < 0 || c2 < 0 || c3 < 0 || o2.kind != PLOB_OBJECT_INSTANCE) {
            printf("FAIL instances: %s\n", first_error_code(r));
            failures++;
        } else {
            plob_result_object_mesh(plob_result_instance_result(r, c2), 0, &m);
            if (!(o2.transform[0] == 0 && o2.transform[1] == -1 && o2.transform[4] == 1 && o2.transform[3] == 4) || o2.mirrored ||
                !(o3.transform[0] == 2 && o3.transform[3] == 12) || plob_result_instance_result(r, c1) != plob_result_instance_result(r, c3) ||
                plob_result_instance_result(r, c1) == plob_result_instance_result(r, c2) || m.nverts != 8 || m.positions[0] != -1 ||
                plob_result_instance(r, c2).nparams != 1 || strcmp(plob_result_instance(r, c2).param_names[0], "size")) {
                printf("FAIL instances: transforms, params or caching\n");
                failures++;
            }
        }
        {
            plob_flat fl;
            plob_result_flatten(r, &fl);
            if (fl.tris.ntris != 36 || fl.nmaterials < 1 || strcmp(fl.materials[fl.tri_material[0]], "wood")) {
                printf("FAIL flatten: %d triangles\n", fl.tris.ntris);
                failures++;
            }
        }
    }
    {
        char err[300];
        const char *bh = plob_result_build_hash(r, err, sizeof err);
        if (!bh || plob_result_dependency_count(r) != 1 || plob_result_dependency(r, 0).kind != PLOB_REF_MODEL) {
            printf("FAIL build hash with models (%s, %d dependencies)\n", bh ? bh : err, plob_result_dependency_count(r));
            failures++;
        }
    }
    plob_result_free(r);
    plob_program_free(p);
    /* imports: copied, placed, markers and materials along; '#' picks an object; prefix renames */
    r = run_files("plob3d 0.1\nmaterial.define 'wood', color: [1, 0, 0]\nobject 'i', import: 'crate.plob', at: [0, 0, 1], scale: 2, prefix: 'crate_'\n"
                  "object 'j', import: 'pair.plob#b', rotate: [0, 0, 180]\nobject 'whole', import: 'pair.plob'\n"
                  "object 'h', import: 'pair.plob#helper', export: false\nobject 'h2', import: 'pair.plob#helper'\n",
                  &p);
    {
        int oi = find_object(r, "i"), oj = find_object(r, "j"), k, found = 0;
        plob_mesh m;
        double zmax = -1e9, xmin = 1e9;
        if (!plob_result_ok(r) || oi < 0 || oj < 0) {
            printf("FAIL imports: %s\n", first_error_code(r));
            failures++;
        } else {
            plob_result_object_mesh(r, oi, &m);
            for (k = 0; k < m.nverts; k++) zmax = m.positions[3 * k + 2] > zmax ? m.positions[3 * k + 2] : zmax;
            if (m.nverts != 8 || zmax != 2 || strcmp(m.materials[m.face_material[0]], "crate_wood")) {
                printf("FAIL import: placement or materials\n");
                failures++;
            }
            for (k = 0; k < plob_result_marker_count(r); k++) {
                plob_marker mk = plob_result_marker(r, k);
                if (!strcmp(mk.name, "top") && mk.object == oi && mk.at[2] == 2 && mk.dir[2] == 1) found = 1;
            }
            if (!found) {
                printf("FAIL import: the marker\n");
                failures++;
            }
            plob_result_object_mesh(r, oj, &m);
            for (k = 0; k < m.nverts; k++) xmin = m.positions[3 * k] < xmin ? m.positions[3 * k] : xmin;
            if (m.nverts != 8 || !(xmin < -3.2 && xmin > -3.3)) {
                printf("FAIL import of one object: %d vertices, x from %g\n", m.nverts, xmin);
                failures++;
            }
            /* a helper (export: false) comes only by name, and is one here only if this file says so */
            {
                int ow = find_object(r, "whole"), oh = find_object(r, "h"), oh2 = find_object(r, "h2");
                plob_mesh mh;
                plob_result_object_mesh(r, ow, &m);
                plob_result_object_mesh(r, oh, &mh);
                if (m.nverts != 16 || mh.nverts != 8 || mh.positions[0] != -4.5 || plob_result_object(r, oh).exported || !plob_result_object(r, oh2).exported) {
                    printf("FAIL import of a helper: %d and %d vertices\n", m.nverts, mh.nverts);
                    failures++;
                }
            }
        }
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* Copies of several objects in one: everything of theirs, one after another; the originals stay */
static void test_copy_objects(void) {
    static const char *SRC =
        "plob3d 0.1\nmaterial.define 'red', color: [1, 0, 0]\nobject 'a'\nadd.plane size: 2, tag: 'floor'\nuv.planar\nobject 'b'\n"
        "add.cube size: 1, at: [3, 0, 0], material: 'red', tag: 'box'\nselect.edges axis: 'z'\nmarkSharp\nselect.none\n"
        "object 'both', from: ['b', 'a'], export: false\nmove z: 1\nobject 'one', from: ['a']\n";
    plob_program *p = plob_load(SRC, strlen(SRC), "t.plob");
    plob_result *r = plob_run(p, PLOB_ALL_STEPS);
    int both = find_object(r, "both"), b = find_object(r, "b"), one = find_object(r, "one");
    plob_mesh m, mb, mo;
    if (!plob_result_ok(r) || both < 0) {
        printf("FAIL copies of several objects: %s\n", first_error_code(r));
        failures++;
    } else {
        plob_result_object_mesh(r, both, &m);
        plob_result_object_mesh(r, b, &mb);
        plob_result_object_mesh(r, one, &mo);
        if (m.nverts != 12 || m.nfaces != 7 || m.positions[2] != 0.5 || mb.positions[2] != -0.5 || mb.nfaces != 6 || mo.nfaces != 1 ||
            plob_result_object(r, both).exported || strcmp(m.materials[m.face_material[0]], "red") || !(m.face_flags[6] & PLOB_FACE_HAS_UV) ||
            (m.face_flags[0] & PLOB_FACE_HAS_UV) || plob_result_object_edge_flags(r, both, 0, 4) != PLOB_EDGE_SHARP ||
            plob_result_object_edge_flags(r, both, 0, 1) || !plob_result_object_face_has_tag(r, both, 6, 0) || plob_result_object_face_has_tag(r, both, 0, 0)) {
            printf("FAIL copies of several objects: %d vertices, %d faces\n", m.nverts, m.nfaces);
            failures++;
        }
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* A deleted face takes its UV layers with it: the faces after it keep their own. */
static void test_delete_uv_layers(void) {
    static const char *src =
        "plob3d 0.1\nadd.plane size: 1, tag: 'a'\nuv.layer 'one'\nuv.planar\nadd.plane size: 1, at: [2, 0, 0], tag: 'b'\n"
        "uv.layer 'two'\nuv.planar\nadd.plane size: 1, at: [4, 0, 0], tag: 'c'\nselect.tagged 'a'\ndelete\n";
    plob_program *p = plob_load(src, strlen(src), "t.plob");
    plob_result *r = plob_run(p, PLOB_ALL_STEPS);
    plob_mesh m;
    plob_result_mesh(r, &m);
    if (!plob_result_ok(r) || m.nfaces != 2 || m.face_uv_layers[0] != 4 || m.face_uv_layers[1] != 0 || m.corner_uv_layers[2][0] != 1.5) {
        printf("FAIL delete with UV layers: layers %u and %u (want 4 and 0)\n", (unsigned)m.face_uv_layers[0], (unsigned)m.face_uv_layers[1]);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* A property as text, to compare: numbers %g, true/false, strings as they are, [ ] and { }. */
static void prop_text(const plob_value *v, char *out, size_t cap) {
    size_t n = strlen(out);
    int i;
    if (v->kind == PLOB_VALUE_NUMBER) snprintf(out + n, cap - n, "%g", v->number);
    else if (v->kind == PLOB_VALUE_BOOL) snprintf(out + n, cap - n, "%s", v->number != 0 ? "true" : "false");
    else if (v->kind == PLOB_VALUE_STRING) snprintf(out + n, cap - n, "%s", v->string);
    else {
        snprintf(out + n, cap - n, "%s", v->keys ? "{" : "[");
        for (i = 0; i < v->count; i++) {
            n = strlen(out);
            snprintf(out + n, cap - n, "%s%s%s", i ? "," : "", v->keys ? v->keys[i] : "", v->keys ? ":" : "");
            prop_text(&v->items[i], out, cap);
        }
        n = strlen(out);
        snprintf(out + n, cap - n, "%s", v->keys ? "}" : "]");
    }
}

/* marker props: the values, in order of their names, and what can't be one */
static void test_marker_props(void) {
    static const struct {
        const char *props, *want;
    } cases[] = {
        {"{}", "{}"},
        {"{ rate: 15, size: [4.5, 2] }", "{rate:15,size:[4.5,2]}"},
        {"{ b: true, a: 'x', B: false }", "{B:false,a:x,b:true}"},
        {"{ list: [1, 'two', [], { z: 1, y: [2] }] }", "{list:[1,two,[],{y:[2],z:1}]}"},
        {"{ squares: map(range(3), k => k * k) }", "{squares:[0,1,4]}"},
        {"{ joined: concat(['a'], [], map(range(2), k => 'b'), [[1, 2]]) }", "{joined:[a,b,b,[1,2]]}"},
    };
    int i;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        char src[400], got[400] = "";
        plob_program *p;
        plob_result *r;
        plob_marker mk;
        snprintf(src, sizeof src, "plob3d 0.1\nmarker 'm', at: [0, 0, 0], props: %s\nmarker 'n', at: [0, 0, 0]\n", cases[i].props);
        p = plob_load(src, strlen(src), "t.plob");
        r = plob_run(p, PLOB_ALL_STEPS);
        mk = plob_result_marker(r, 0);
        if (mk.props) prop_text(mk.props, got, sizeof got);
        if (!plob_result_ok(r) || strcmp(got, cases[i].want) || plob_result_marker(r, 1).props) {
            printf("FAIL marker props %s: %s\n", cases[i].props, got);
            failures++;
        }
        if (i == 1 && (plob_value_get(mk.props, "rate") != &mk.props->items[0] || plob_value_get(mk.props, "none") ||
                       plob_value_get(NULL, "rate") || plob_value_get(&mk.props->items[0], "rate"))) {
            printf("FAIL plob_value_get\n");
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    expect_error("props: a function", "plob3d 0.1\nmarker 'm', at: [0, 0, 0], props: { f: x => x }\n", "arguments", 2);
    expect_error("props: too many", "plob3d 0.1\nmarker 'm', at: [0, 0, 0], props: { a: range(4095) }\n", "arguments", 2);
    expect_error("props: too deep",
                 "plob3d 0.1\nlet a = [[[[1]]]]\nlet b = [[[[a]]]]\nlet c = [[[[b]]]]\nmarker 'm', at: [0, 0, 0], props: { d: [[[[c]]]] }\n",
                 "arguments", 5);
    expect_error("props: many through shared lists",
                 "plob3d 0.1\nlet a = [0, 0, 0, 0, 0, 0, 0, 0]\nlet b = [a, a, a, a, a, a, a, a]\nlet c = [b, b, b, b, b, b, b, b]\n"
                 "marker 'm', at: [0, 0, 0], props: { d: [c, c, c, c, c, c, c, c] }\n",
                 "arguments", 5);
}

/* material: on a primitive: its faces alone, and the same as a material step after it */
static void test_primitive_material(void) {
    static const char *src =
        "plob3d 0.1\nadd.plane\nadd.cube at: [2, 0, 0], material: 'steel'\nadd.face [[0, 0, 3], [1, 0, 3], [0, 1, 3]], tag: 'a', material: 'steel'\n"
        "add.circle at: [5, 0, 0], material: 'steel'\n";
    static const char *longer =
        "plob3d 0.1\nadd.plane\nadd.cube at: [2, 0, 0]\nmaterial 'steel'\nadd.face [[0, 0, 3], [1, 0, 3], [0, 1, 3]], tag: 'a'\nmaterial 'steel'\n"
        "add.circle at: [5, 0, 0]\n";
    plob_program *p = plob_load(src, strlen(src), "t.plob"), *q = plob_load(longer, strlen(longer), "t.plob");
    plob_result *r = plob_run(p, PLOB_ALL_STEPS), *s = plob_run(q, PLOB_ALL_STEPS);
    plob_mesh m;
    int f, wrong = 0;
    plob_result_mesh(r, &m);
    for (f = 0; f < m.nfaces; f++) wrong += strcmp(m.materials[m.face_material[f]], f ? "steel" : "default") != 0;
    if (!plob_result_ok(r) || !plob_result_ok(s) || m.nfaces != 8 || wrong || strcmp(plob_result_hash(r), plob_result_hash(s))) {
        printf("FAIL material: on primitives (%d faces, %d wrong)\n", m.nfaces, wrong);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
    plob_result_free(s);
    plob_program_free(q);
}

/* poke: the triangles keep the face's UVs, in every layer, and colors, the center their mean */
static void test_poke_uvs(void) {
    static const char *src = "plob3d 0.1\nadd.plane size: 2\nuv.reset uv: [[0, 1], [1, 1], [1, 0.5], [0, 0]]\nuv.layer 'b'\n"
                             "uv.reset uv: [[0, 0], [4, 0], [4, 4], [0, 4]]\npaint [0.5, 0.25, 1]\npoke 0.5\n";
    plob_program *p = plob_load(src, strlen(src), "t.plob");
    plob_result *r = plob_run(p, PLOB_ALL_STEPS);
    plob_mesh m;
    int f, bad = 0;
    plob_result_mesh(r, &m);
    for (f = 0; f < m.nfaces; f++) {
        int c = m.face_start[f];
        bad += m.face_size[f] != 3 || m.face_uv_layers[f] != 2 || !(m.face_flags[f] & PLOB_FACE_HAS_UV) || !(m.face_flags[f] & PLOB_FACE_HAS_COLOR) ||
               m.corner_uvs[2 * c] != 0.5 || m.corner_uvs[2 * c + 1] != 0.625 || m.corner_uv_layers[1][2 * c] != 2 || m.corner_uv_layers[1][2 * c + 1] != 2 ||
               m.corner_colors[4 * c] != 0.5 || m.corner_colors[4 * c + 1] != 0.25 || m.corner_colors[4 * c + 2] != 1;
    }
    /* the third corner of a new triangle is the corner after its second */
    bad += m.nfaces != 4 || m.corner_uvs[2 * m.face_start[1] + 2] != 1 || m.corner_uvs[2 * m.face_start[1] + 5] != 0.5;
    if (!plob_result_ok(r) || bad) {
        printf("FAIL poke with UVs: ok %d, %d faces, %d wrong\n", plob_result_ok(r), m.nfaces, bad);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* uv.snap: to the nearest pixel, halves away from zero, or down */
static void test_uv_snap(void) {
#define PAGE "plob3d 0.1\ntexture 't', size: [8, 4]\nmaterial.define 'm', texture: 't'\nadd.face [[0, 0, 0], [1, 0, 0], [0, 1, 0]], material: 'm'\n"
    static const struct {
        const char *step;
        double uv[6]; /* in pixels */
    } cases[] = {
        {"uv.snap\n", {2, 1, -2, 4, 5, 0}},
        {"uv.snap round: 'down'\n", {1, 0, -2, 3, 5, -1}},
        {"uv.snap pixels: 2\n", {2, 0, -2, 4, 6, 0}},
        {"uv.snap pixels: 0.5\n", {1.5, 0.5, -1.5, 3.5, 5, 0}},
    };
    int i, k;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        char src[600];
        plob_program *p;
        plob_result *r;
        plob_mesh m;
        int bad = 0;
        snprintf(src, sizeof src, PAGE "uv.reset pixels: [[1.5, 0.5], [-1.5, 3.5], [5, -0.2]]\n%s", cases[i].step);
        p = plob_load(src, strlen(src), "t.plob");
        r = plob_run(p, PLOB_ALL_STEPS);
        plob_result_mesh(r, &m);
        for (k = 0; k < 6 && plob_result_ok(r); k++) bad += m.corner_uvs[k] != cases[i].uv[k] / (k % 2 ? 4 : 8);
        if (!plob_result_ok(r) || bad) {
            printf("FAIL %s: ok %d, %d coordinates off\n", cases[i].step, plob_result_ok(r), bad);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    expect_error("uv.snap without UVs", PAGE "uv.snap\n", "uv-missing", 5);
    expect_error("uv.snap without a texture", "plob3d 0.1\nadd.plane\nuv.planar\nuv.snap\n", "arguments", 4);
    expect_error("uv.snap on no grid", PAGE "uv.reset pixels: [[0, 0], [1, 0], [0, 1]]\nuv.snap pixels: 0\n", "arguments", 6);
#undef PAGE
}

/* add.faces: as add.face one after the other */
static void test_add_faces(void) {
    static const char *src =
        "plob3d 0.1\nlet at = (k, z) => [cosd(90 * k), sind(90 * k), z]\n"
        "add.faces map(range(4), k => [at(k, 0), at(k + 1, 0), at(k + 1, 1), at(k, 1)]), at: [1, 0, 0], rotate: [0, 0, 30], tag: 'side', material: 'm'\n"
        "add.faces [[[0, 0, 0], [1, 0, 0], [0, 1, 0]]]\n";
    static const char *longer =
        "plob3d 0.1\nlet at = (k, z) => [cosd(90 * k), sind(90 * k), z]\nlet side = k => [at(k, 0), at(k + 1, 0), at(k + 1, 1), at(k, 1)]\n"
        "add.face side(0), at: [1, 0, 0], rotate: [0, 0, 30], tag: 'side', material: 'm'\n"
        "add.face side(1), at: [1, 0, 0], rotate: [0, 0, 30], tag: 'side', material: 'm'\n"
        "add.face side(2), at: [1, 0, 0], rotate: [0, 0, 30], tag: 'side', material: 'm'\n"
        "add.face side(3), at: [1, 0, 0], rotate: [0, 0, 30], tag: 'side', material: 'm'\n"
        "add.face [[0, 0, 0], [1, 0, 0], [0, 1, 0]]\n";
    plob_program *p = plob_load(src, strlen(src), "t.plob"), *q = plob_load(longer, strlen(longer), "t.plob");
    plob_result *r = plob_run(p, PLOB_ALL_STEPS), *s = plob_run(q, PLOB_ALL_STEPS);
    if (!plob_result_ok(r) || !plob_result_ok(s) || strcmp(plob_result_hash(r), plob_result_hash(s))) {
        printf("FAIL add.faces isn't add.face repeated\n");
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
    plob_result_free(s);
    plob_program_free(q);
    expect_error("add.faces of one face's points", "plob3d 0.1\nadd.faces [[0, 0, 0], [1, 0, 0], [0, 1, 0]]\n", "type", 2);
    expect_error("add.faces with a face of two", "plob3d 0.1\nadd.faces [[[0, 0, 0], [1, 0, 0]]]\n", "arguments", 2);
}

/* UVs turned and scaled about their middle, and a rectangle as an outline, against the same thing written out */
static void test_uv_shorthands(void) {
    static const struct {
        const char *what, *src, *longer;
        int verts, faces;
    } cases[] = {
        {"uv.rotate about the middle", "plob3d 0.1\nadd.plane\nuv.reset uv: [0.25, 0.5, 0.75, 0.25]\nuv.rotate 180, pivot: 'bounds'\n",
         "plob3d 0.1\nadd.plane\nuv.reset uv: [0.75, 0.25, 0.25, 0.5]\n", 4, 1},
        {"uv.rotate of each face", "plob3d 0.1\nadd.cube\nuv.reset uv: [0, 0.5, 0.5, 0]\nuv.rotate 90, individual: true\n",
         "plob3d 0.1\nadd.cube\nuv.reset uv: [[0, 0], [0, 0.5], [0.5, 0.5], [0.5, 0]]\n", 8, 6},
        {"uv.scale about the middle", "plob3d 0.1\nadd.plane\nuv.reset uv: [0.25, 0.5, 0.75, 0]\nuv.scale [-1, 0.5], pivot: 'bounds'\n",
         "plob3d 0.1\nadd.plane\nuv.reset uv: [0.75, 0.375, 0.25, 0.125]\n", 4, 1},
        {"rectangles", "plob3d 0.1\nadd.faces [[[0, 0, 0], [1, 0, 0], [1, 0, 1], [0, 0, 1]], [[1, 0, 0], [2, 0, 0], [2, 0, 1], [1, 0, 1]]]\nuv.reset uv: [[0, 1, 0.5, 0], [[1, 1], [0, 1], [0, 0], [1, 0]]], fan: true\n",
         "plob3d 0.1\nadd.faces [[[0, 0, 0], [1, 0, 0], [1, 0, 1], [0, 0, 1]], [[1, 0, 0], [2, 0, 0], [2, 0, 1], [1, 0, 1]]]\nuv.reset uv: [[[0, 1], [0.5, 1], [0.5, 0], [0, 0]], [1, 1, 0, 0]], fan: true\n", 8, 2},
        {"one rectangle for all", "plob3d 0.1\nadd.cube\nuv.reset uv: [0, 0, 1, 1]\n", "plob3d 0.1\nadd.cube\nuv.reset uv: [[0, 0], [1, 0], [1, 1], [0, 1]]\n", 8, 6},
    };
    int i;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        plob_program *p, *q;
        plob_result *r = run(cases[i].src, &p), *s = run(cases[i].longer, &q);
        plob_mesh m, n;
        int same = plob_result_ok(r) && plob_result_ok(s), f, k, j;
        plob_result_mesh(r, &m);
        plob_result_mesh(s, &n);
        same = same && m.nverts == cases[i].verts && m.nfaces == cases[i].faces && n.nfaces == m.nfaces;
        for (f = 0; same && f < m.nfaces; f++) {
            same = m.face_size[f] == n.face_size[f] && m.face_flags[f] == n.face_flags[f];
            for (k = 0; same && k < m.face_size[f]; k++) {
                int a = m.face_start[f] + k, b = n.face_start[f] + k;
                for (j = 0; same && j < 3; j++) same = m.positions[3 * m.face_verts[a] + j] == n.positions[3 * n.face_verts[b] + j];
                for (j = 0; same && j < 2 && (m.face_flags[f] & PLOB_FACE_HAS_UV); j++) same = m.corner_uvs[2 * a + j] == n.corner_uvs[2 * b + j];
            }
        }
        if (!same) {
            printf("FAIL %s: ok %d %d, %d verts, %d faces\n", cases[i].what, plob_result_ok(r), plob_result_ok(s), m.nverts, m.nfaces);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
        plob_result_free(s);
        plob_program_free(q);
    }
    expect_error("uv.rotate about each middle and the origin", "plob3d 0.1\nadd.plane\nuv.reset uv: [0, 0, 1, 1]\nuv.rotate 90, pivot: 'origin', individual: true\n",
                 "arguments", 4);
    expect_error("uv.reset of three numbers", "plob3d 0.1\nadd.plane\nuv.reset uv: [0, 0, 1]\n", "type", 3);
}

/* Cuts keep a face's picture where it is: a plane mapped and painted by its place, cut, is mapped and
 * painted by its place still, and in the other UV layer too. */
static void test_cuts_keep_mapping(void) {
#define MAPPED "plob3d 0.1\nadd.plane size: 2\nuv.reset uv: [[0, 0], [1, 0], [1, 1], [0, 1]]\nuv.layer 'b'\nuv.reset uv: [[4, 0], [4, 8], [0, 8], [0, 0]]\n" \
               "uv.layer 'default'\nselect.verts where: v => v.x > 0\npaint each: [[1, 0, 1], [1, 1, 1]]\nselect.verts where: v => v.x < 0\npaint each: [[0, 0, 1], [0, 1, 1]]\nselect.all\n"
    static const struct {
        const char *step;
        int faces;
    } cases[] = {
        {"loopCut x: [-0.3, 0.5]\nselect.all\nloopCut y: 0.25\n", 6},
        {"loopCut near: [0, -1, 0], cuts: 3\n", 4},
        {"subdivide 2\n", 9},
        {"triangulate\nsubdivide 2\n", 18},
        {"select.edges near: [[0, -1, 0], [1, 0, 0]]\nsubdivide 2\nselect.verts where: v => abs(v.x + 1 / 3) < 0.001 or abs(v.y - 1 / 3) < 0.001\nconnect\n", 2},
        {"bisect x: 0.2, y: [-0.6, 0.1]\n", 6},
        {"bisect at: [0.1, 0, 0], normal: [1, 2, 0]\n", 2},
        {"bisect at: [0.1, 0, 0], normal: [1, 2, 0], clear: 'inner'\n", 1},
        {"triangulate\nbisect x: 0.5\n", 4},
        {"poke\nselect.edges where: e => e.x == 0.5 and e.y == 0.5\nsubdivide\n", 4},
        {"subdivide 3\nselect.verts near: [[0, 0, 0], [0.5, 0, 0]]\nmerge 'last'\n", 16}, /* the merged corner moved: checked apart */
        {"extrude 0.5\nselect.last 'sides'\ndelete\n", 1},
    };
    int i, k;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        char src[1600];
        plob_program *p;
        plob_result *r;
        plob_mesh m;
        int f, bad = 0, merged = strstr(cases[i].step, "merge") != NULL;
        snprintf(src, sizeof src, "%s%s", MAPPED, cases[i].step);
        r = run(src, &p);
        plob_result_mesh(r, &m);
        for (f = 0; f < m.nfaces; f++) {
            if (!(m.face_flags[f] & PLOB_FACE_HAS_UV) || !(m.face_flags[f] & PLOB_FACE_HAS_COLOR) || m.face_uv_layers[f] != 2) bad++;
            else
                for (k = m.face_start[f]; k < m.face_start[f] + m.face_size[f]; k++) {
                    const double *q = m.positions + 3 * m.face_verts[k], *uv = m.corner_uvs + 2 * k, *b = m.corner_uv_layers[1] + 2 * k,
                                 *c = m.corner_colors + 4 * k;
                    double x = (q[0] + 1) / 2, y = (q[1] + 1) / 2;
                    if (merged && dm_abs_t(uv[0] - x) > 1e-12) x = 0.5; /* a corner that was at the merged point's old place */
                    bad += dm_abs_t(uv[0] - x) > 1e-12 || dm_abs_t(uv[1] - y) > 1e-12 || dm_abs_t(b[0] - 4 * (1 - y)) > 1e-12 ||
                           dm_abs_t(b[1] - 8 * x) > 1e-12 || dm_abs_t(c[0] - x) > 1e-12 || dm_abs_t(c[1] - y) > 1e-12 || c[2] != 1 || c[3] != 1;
                }
        }
        if (!plob_result_ok(r) || m.nfaces != cases[i].faces || bad) {
            printf("FAIL the mapping after %s: ok %d, %d faces, %d wrong\n", cases[i].step, plob_result_ok(r), m.nfaces, bad);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    { /* subsurf: even, though the points move: the middle of the plane shows the middle of the picture */
        plob_program *p;
        plob_result *r = run(MAPPED "subsurf 2\n", &p);
        plob_mesh m;
        int f, bad = 0, mid = 0;
        plob_result_mesh(r, &m);
        for (f = 0; f < m.nfaces; f++)
            for (k = m.face_start[f]; k < m.face_start[f] + m.face_size[f]; k++) {
                const double *uv = m.corner_uvs + 2 * k;
                bad += !(m.face_flags[f] & PLOB_FACE_HAS_UV) || uv[0] * 4 != (int)(uv[0] * 4 + 0.5) || uv[1] * 4 != (int)(uv[1] * 4 + 0.5);
                mid += uv[0] == 0.5 && uv[1] == 0.5;
            }
        if (!plob_result_ok(r) || m.nfaces != 16 || bad || mid != 4) {
            printf("FAIL the mapping after subsurf: ok %d, %d faces, %d wrong, %d in the middle\n", plob_result_ok(r), m.nfaces, bad, mid);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
#undef MAPPED
}

/* Values for each selected element: the same as giving them one element at a time */
static void test_each(void) {
#define PAGE "plob3d 0.1\ntexture 't', size: [100, 50]\nmaterial.define 'm', texture: 't'\n"
#define END "select.none\n"
    static const struct {
        const char *what, *src, *longer;
    } cases[] = {
        {"paint each", PAGE "add.faces map(range(3), k => [[k, 0, 0], [k + 1, 0, 0], [k, 1, 0]])\npaint each: [0.5, [1, 0, 0], srgb(1)], alpha: 0.5\n" END,
         PAGE "add.faces map(range(3), k => [[k, 0, 0], [k + 1, 0, 0], [k, 1, 0]])\nselect.faces where: f => f.x < 1\npaint [0.5, 0.5, 0.5], alpha: 0.5\n"
              "select.faces where: f => f.x > 1 and f.x < 2\npaint [1, 0, 0], alpha: 0.5\nselect.faces where: f => f.x > 2\npaint 1, alpha: 0.5\n" END},
        {"paint each, vertices", PAGE "add.plane size: 2\nselect.verts where: v => v.y < 0\npaint each: [0.25, 0.75]\n" END,
         PAGE "add.plane size: 2\nselect.verts near: [-1, -1, 0]\npaint 0.25\nselect.verts near: [1, -1, 0]\npaint 0.75\n" END},
        {"paint each, mirrored", PAGE "symmetry 'x'\nadd.cube\nadd.cube size: 0.5, at: [3, 0, 0]\nmirror 'x', selected: true\n"
              "select.faces normal: '+z', where: f => f.x > -1\npaint each: [0.2, 0.7]\n" END,
         PAGE "add.cube\nadd.cube size: 0.5, at: [3, 0, 0]\nmirror 'x', selected: true\nselect.faces normal: '+z', where: f => f.x == 0\npaint 0.2\n"
              "select.faces normal: '+z', where: f => abs(f.x) > 1\npaint 0.7\nsymmetry 'x'\n" END},
        {"uv.reset of a triangle and a quad", PAGE "add.faces [[[0, 0, 0], [1, 0, 0], [0, 1, 0]], [[2, 0, 0], [3, 0, 0], [3, 1, 0], [2, 1, 0]]], material: 'm'\n"
              "uv.reset pixels: [[[0, 0], [50, 0], [0, 25]], [[10, 10], [20, 10], [20, 20], [10, 20]]], fan: true\n" END,
         PAGE "add.faces [[[0, 0, 0], [1, 0, 0], [0, 1, 0]], [[2, 0, 0], [3, 0, 0], [3, 1, 0], [2, 1, 0]]], material: 'm'\n"
              "select.faces sides: 3\nuv.reset pixels: [[0, 0], [50, 0], [0, 25]], fan: true\n"
              "select.faces sides: 4\nuv.reset uv: [[0.1, 0.2], [0.2, 0.2], [0.2, 0.4], [0.1, 0.4]], fan: true\n" END},
        {"uv.corners", PAGE "add.plane size: 2, material: 'm'\nuv.corners at: [[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]], pixels: [[1, 30], [20, 31], [22, 3], [0, 2]]\n" END,
         PAGE "add.plane size: 2, material: 'm'\nuv.set at: [[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]], pixels: [[1, 30], [20, 31], [22, 3], [0, 2]]\n" END},
        {"uv.corners of some", PAGE "add.plane size: 2, material: 'm'\nuv.fit pixels: [0, 0, 32, 32]\nuv.corners at: [1, -1, 0], pixels: [20, 30]\n" END,
         PAGE "add.plane size: 2, material: 'm'\nuv.set at: [[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]], pixels: [[0, 32], [20, 30], [32, 0], [0, 0]]\n" END},
        {"uv.fit individual", PAGE "add.cube material: 'm'\nselect.faces where: f => abs(f.normal.z) < 0.5\nuv.fit pixels: [20, 10, 60, 40], individual: true\n" END,
         PAGE "add.cube material: 'm'\nselect.faces where: f => abs(f.normal.z) < 0.5\nuv.fit pixels: map(range(4), k => [20, 10, 60, 40])\n" END},
        {"uv.fit mirrored", PAGE "add.plane material: 'm'\nuv.fit pixels: [60, 10, 20, 40]\n" END,
         PAGE "add.plane material: 'm'\nuv.fit pixels: [20, 10, 60, 40], flip: 'u'\n" END},
        {"fan corner of each", "plob3d 0.1\nadd.cube\nselect.faces near: [[0, 0, 1], [1, 0, 0]]\nfan corner: [1, -1]\n" END,
         "plob3d 0.1\nadd.cube\nselect.faces '+z'\nfan corner: 1\nselect.faces '+x'\nfan corner: 3\n" END},
        {"fan along diagonals in any order", "plob3d 0.1\nadd.face [[2, 0, 0], [1, 2, 0], [-1, 2, 0], [-2, 0, 0], [-1, -2, 0]]\n"
              "fan along: [[[-1, 2, 0], [-1, -2, 0]], [[2, 0, 0], [-1, 2, 0]]]\n" END,
         "plob3d 0.1\nadd.face [[2, 0, 0], [1, 2, 0], [-1, 2, 0], [-2, 0, 0], [-1, -2, 0]]\nfan from: [-1, 2, 0]\n" END},
        {"fan along a line through the corner", "plob3d 0.1\nadd.face [[2, 0, 0], [1, 2, 0], [-1, 2, 0], [-2, 0, 0], [-1, -2, 0]]\n"
              "fan along: [[1, 2, 0], [-2, 0, 0], [2, 0, 0]]\n" END,
         "plob3d 0.1\nadd.face [[2, 0, 0], [1, 2, 0], [-1, 2, 0], [-2, 0, 0], [-1, -2, 0]]\nfan from: [-2, 0, 0]\n" END},
        {"fill by the rim's vertices", "plob3d 0.1\nadd.cube\nselect.faces '+z'\ndelete\nselect.verts where: v => v.z > 0\nfill\n" END,
         "plob3d 0.1\nadd.cube\nselect.faces '+z'\ndelete\nselect.edges boundary: true\nfill\n" END},
        {"fill the gap at a corner", "plob3d 0.1\nadd.cube\nselect.faces '+z'\ndelete\nselect.verts near: [[-1, -1, 1], [1, -1, 1], [1, 1, 1]], expect: 3\nfill\n"
              "select.verts near: [[-1, -1, 1], [1, 1, 1], [-1, 1, 1]], expect: 3\nfill\n" END,
         "plob3d 0.1\nadd.cube\nselect.faces '+z'\ndelete\nselect.edges boundary: true\nfill\nselect.verts near: [[-1, -1, 1], [1, 1, 1]]\nconnect\n" END},
        {"moveTo near points", "plob3d 0.1\nadd.cube\nadd.cube at: [1, 0, 0]\nselect.faces '+z'\nmoveTo [0, 0, 5], near: [[0.5, 0.5, 0.5], [-1, -1, 1]]\n" END,
         "plob3d 0.1\nadd.cube\nadd.cube at: [1, 0, 0]\nselect.verts near: [[0.5, 0.5, 0.5], [-1, -1, 1]], expect: 3\nmoveTo [0, 0, 5]\nselect.all\n" END},
        {"drag corners", "plob3d 0.1\nadd.cube\nadd.cube at: [1, 0, 0]\nselect.faces '+z'\ndrag [0.5, 0.5, 0.5], [1.5, 1.5, 2]\ndrag [-1, -1, 1], [-2, -2, 3]\n" END,
         "plob3d 0.1\nadd.cube\nadd.cube at: [1, 0, 0]\nselect.verts near: [0.5, 0.5, 0.5], expect: 2\nmoveTo [1.5, 1.5, 2]\n"
         "select.verts near: [-1, -1, 1]\nmoveTo [-2, -2, 3]\nselect.all\n" END},
        {"drag a corner, mirrored", "plob3d 0.1\nadd.cube\nsymmetry 'x'\ndrag [1, 1, 1], [2, 2, 2]\nsymmetry 'none'\n" END,
         "plob3d 0.1\nadd.cube\ndrag [1, 1, 1], [2, 2, 2]\ndrag [-1, 1, 1], [-2, 2, 2]\n" END},
        {"align and move near points", "plob3d 0.1\nadd.cube\nalign z: 2, near: [[1, 1, 1], [-1, -1, 1]]\nmove x: 1, near: [1, 1, 2]\nmoveTo [0, 0, 5], near: [-1, -1, 3]\n" END,
         "plob3d 0.1\nadd.cube\nselect.verts near: [[1, 1, 1], [-1, -1, 1]]\nalign z: 2\nselect.verts near: [1, 1, 2]\nmove x: 1\nselect.verts near: [-1, -1, 3]\nmoveTo [0, 0, 5]\nselect.all\n" END},
        {"connect near corners", "plob3d 0.1\nadd.grid size: 2, divisions: 2\nconnect near: [[-1, -1, 0], [0, 0, 0]]\nselect.none\nconnect near: [[1, 0, 0], [0, 1, 0]]\n",
         "plob3d 0.1\nadd.grid size: 2, divisions: 2\nselect.verts near: [[-1, -1, 0], [0, 0, 0]]\nconnect\nselect.verts near: [[1, 0, 0], [0, 1, 0]]\nconnect\n"},
        {"paint near points", "plob3d 0.1\nadd.cube\npaint near: [[0, 0, 1], [1, 0, 0]], each: [0.2, 0.7]\nselect.verts where: v => v.x < 0\n"
              "paint 0.4, near: [-1, 0, 0]\n" END,
         "plob3d 0.1\nadd.cube\nselect.faces '+z'\npaint 0.2\nselect.faces '+x'\npaint 0.7\nselect.faces '-x'\npaint 0.4\n" END},
        {"paint near points, mirrored", "plob3d 0.1\nadd.cube at: [2, 0, 0]\nmirror 'x'\nsymmetry 'x'\nselect.faces where: f => f.x > 0\n"
              "paint near: [[2, 0, 1], [3, 0, 0]], each: [0.2, 0.7]\nsymmetry 'none'\n" END,
         "plob3d 0.1\nadd.cube at: [2, 0, 0]\nmirror 'x'\nselect.faces '+z'\npaint 0.2\nselect.faces near: [[2.5, 0, 0], [-2.5, 0, 0]]\npaint 0.7\n" END},
        {"move along an axis", "plob3d 0.1\nadd.cube\nmove z: -1.5\nselect.verts where: v => v.x > 0\nmove x: 1, y: 2, falloff: 2\n" END,
         "plob3d 0.1\nadd.cube\nmove [0, 0, -1.5]\nselect.verts where: v => v.x > 0\nmove [1, 2, 0], falloff: 2\n" END},
        {"scale along an axis", "plob3d 0.1\nadd.cube\nscale x: 0.5, z: 3, pivot: [1, 1, 1]\n" END,
         "plob3d 0.1\nadd.cube\nscale [0.5, 1, 3], pivot: [1, 1, 1]\n" END},
        {"uv.move by pixels", PAGE "add.plane size: 2, material: 'm'\nuv.fit pixels: [10, 20, 40, 45]\nuv.move pixels: [-1, 2]\n" END,
         PAGE "add.plane size: 2, material: 'm'\nuv.fit pixels: [9, 22, 39, 47]\n" END},
        {"uv.move where the texels are", PAGE "add.plane size: 2, material: 'm'\nuv.fit pixels: [10, 20, 40, 45]\nuv.move pixels: [5, 0], where: p => p.x == 40 and p.y > 30\n" END,
         PAGE "add.plane size: 2, material: 'm'\nuv.reset pixels: [[10, 45], [45, 45], [40, 20], [10, 20]]\n" END},
        {"inset keeps the picture", PAGE "add.plane size: 2, material: 'm'\nuv.fit pixels: [0, 32, 64, 0]\ninset 0.5\n" END,
         PAGE "add.plane size: 2, material: 'm'\ninset 0.5\nselect.all\nuv.fit pixels: [0, 32, 64, 0]\n" END},
        {"inset keeps the paint", "plob3d 0.1\nadd.cube size: 2\npaint 0.25\nselect.faces '+z'\ninset 0.5\n" END,
         "plob3d 0.1\nadd.cube size: 2\nselect.faces '+z'\ninset 0.5\nselect.all\npaint 0.25\n" END},
        {"uv.fit near points", PAGE "add.cube size: 2, material: 'm'\nuv.fit near: [[0, -1, 0], [1, 0, 0]], pixels: [[0, 0, 40, 25], [50, 0, 90, 25]]\n" END,
         PAGE "add.cube size: 2, material: 'm'\nselect.faces '-y'\nuv.fit pixels: [0, 0, 40, 25]\nselect.faces '+x'\nuv.fit pixels: [50, 0, 90, 25]\n" END},
        {"uv.reset near points, mirrored", PAGE "add.cube at: [2, 0, 0], material: 'm'\nmirror 'x'\nsymmetry 'x'\nselect.faces where: f => f.x > 0\n"
              "uv.reset near: [[2, 0, 0.5], [2, -0.5, 0]], pixels: [[0, 0, 40, 25], [50, 0, 90, 25]]\nsymmetry 'none'\n" END,
         PAGE "add.cube at: [2, 0, 0], material: 'm'\nselect.faces '+z'\nuv.reset pixels: [0, 0, 40, 25]\nselect.faces '-y'\nuv.reset pixels: [50, 0, 90, 25]\nmirror 'x'\n" END},
        {"uv.fit near points together", PAGE "add.grid size: 4, divisions: 4, material: 'm'\nselect.none\nuv.fit near: [[-1.5, -1.5, 0], [-0.5, -1.5, 0]], pixels: [0, 0, 80, 40]\n" END,
         PAGE "add.grid size: 4, divisions: 4, material: 'm'\nselect.faces near: [[-1.5, -1.5, 0], [-0.5, -1.5, 0]]\nuv.fit pixels: [0, 0, 80, 40]\n" END},
        {"knife an outline over several faces", "plob3d 0.1\nadd.grid size: 6, divisions: 3\n"
              "knife [[2, -2, 0], [2, 2, 0], [-2, 2, 0], [-2, -2, 0], [0.5, -2, 0], [0.5, -1.25, 0], [2, -2, 0]]\n" END,
         "plob3d 0.1\nadd.grid size: 6, divisions: 3\n"
              "knife [[2, -2, 0], [2, -1, 0], [2, 1, 0], [2, 2, 0], [1, 2, 0], [-1, 2, 0], [-2, 2, 0], [-2, 1, 0], [-2, -1, 0], [-2, -2, 0],\n"
              "[-1, -2, 0], [0.5, -2, 0], [0.5, -1.25, 0], [1, -1.5, 0], [2, -2, 0]]\n" END},
        {"rotate around an axis", "plob3d 0.1\nadd.cube\nrotate z: 30, pivot: [1, 1, 1]\nadd.cube\nrotate x: 10, y: 20, z: 30, pivot: 'origin'\n" END,
         "plob3d 0.1\nadd.cube\nrotate 'z', 30, pivot: [1, 1, 1]\nadd.cube rotate: [10, 20, 30]\n" END},
        {"faces facing any of several ways", "plob3d 0.1\nadd.cube\nselect.faces ['-z', [1, 0, 0]], expect: 2\ndelete\n" END,
         "plob3d 0.1\nadd.cube\nselect.faces '-z'\nselect.faces [1, 0, 0], add: true\ndelete\n" END},
        {"rgb and srgb", "plob3d 0.1\nadd.plane\npaint rgb('#80ff00')\n" END, "plob3d 0.1\nadd.plane\npaint srgb([128, 255, 0] / 255)\n" END},
        {"srgb", "plob3d 0.1\nadd.plane\npaint srgb(0.5)\n" END, "plob3d 0.1\nadd.plane\npaint pow((0.5 + 0.055) / 1.055, 2.4)\n" END},
    };
    int i;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        plob_program *p, *q;
        plob_result *r = run(cases[i].src, &p), *s = run(cases[i].longer, &q);
        plob_mesh m, n;
        int same = plob_result_ok(r) && plob_result_ok(s), f, k;
        plob_result_mesh(r, &m);
        plob_result_mesh(s, &n);
        same = same && m.nverts == n.nverts && m.nfaces == n.nfaces;
        for (k = 0; same && k < 3 * m.nverts; k++) same = m.positions[k] == n.positions[k];
        for (f = 0; same && f < m.nfaces; f++) {
            int at = m.face_start[f], size = m.face_size[f];
            same = size == n.face_size[f] && m.face_flags[f] == n.face_flags[f];
            for (k = 2 * at; same && (m.face_flags[f] & PLOB_FACE_HAS_UV) && k < 2 * (at + size); k++)
                same = dm_abs_t(m.corner_uvs[k] - n.corner_uvs[k]) < 1e-15;
            for (k = 4 * at; same && (m.face_flags[f] & PLOB_FACE_HAS_COLOR) && k < 4 * (at + size); k++)
                same = m.corner_colors[k] == n.corner_colors[k];
        }
        if (!same) {
            printf("FAIL %s: ok %d %d, %d and %d faces\n", cases[i].what, plob_result_ok(r), plob_result_ok(s), m.nfaces, n.nfaces);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
        plob_result_free(s);
        plob_program_free(q);
    }
    { /* uv.fit of a list: each wall upright on its own rectangle, as seen from outside */
        plob_program *p;
        plob_result *r = run(PAGE "add.cube material: 'm'\nselect.faces where: f => f.normal.z == 0, expect: 4\n"
                                  "uv.fit pixels: map(range(4), k => [10 * k, 5, 10 * k + 10, 45])\n", &p);
        plob_mesh m;
        int f, k, bad = 0, wall = 0;
        plob_result_mesh(r, &m);
        for (f = 0; f < m.nfaces; f++) {
            int c = m.face_start[f];
            if (!(m.face_flags[f] & PLOB_FACE_HAS_UV)) continue;
            for (k = 0; k < 4; k++) {
                double z = m.positions[3 * m.face_verts[c + k] + 2], u = m.corner_uvs[2 * (c + k)], v = m.corner_uvs[2 * (c + k) + 1];
                bad += v != (z > 0 ? 0.1 : 0.9) || (dm_abs_t(u - 0.1 * wall) > 1e-15 && dm_abs_t(u - 0.1 * (wall + 1)) > 1e-15);
            }
            wall++;
        }
        if (!plob_result_ok(r) || wall != 4 || bad) {
            printf("FAIL uv.fit each: ok %d, %d walls, %d corners off\n", plob_result_ok(r), wall, bad);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    expect_error("paint without a color", "plob3d 0.1\nadd.plane\npaint alpha: 1\n", "arguments", 3);
    expect_error("paint a color and each", "plob3d 0.1\nadd.plane\npaint 1, each: [1]\n", "arguments", 3);
    expect_error("paint each of too few", "plob3d 0.1\nadd.cube\npaint each: [1, 0]\n", "arguments", 3);
    expect_error("paint each out of range", "plob3d 0.1\nadd.plane\npaint each: [2]\n", "arguments", 3);
    expect_error("paint each of a string", "plob3d 0.1\nadd.plane\npaint each: ['red']\n", "type", 3);
    expect_error("uv.reset of too many", PAGE "add.plane material: 'm'\nuv.reset uv: [[[0, 0], [1, 0], [1, 1], [0, 1]], [[0, 0], [1, 0], [1, 1], [0, 1]]]\n", "arguments", 5);
    expect_error("uv.corners without a corner's", PAGE "add.plane size: 2, material: 'm'\nuv.corners at: [1, -1, 0], pixels: [[20, 30]]\n", "uv-missing", 5);
    expect_error("uv.corners of too few", PAGE "add.plane size: 2, material: 'm'\nuv.corners at: [[1, -1, 0], [1, 1, 0]], pixels: [[20, 30]]\n", "arguments", 5);
    expect_error("uv.fit of too few", PAGE "add.cube material: 'm'\nuv.fit rect: [[0, 0, 1, 1], [0, 0, 1, 1]]\n", "arguments", 5);
    expect_error("uv.fit on nothing", PAGE "add.plane material: 'm'\nuv.fit rect: [0.5, 0, 0.5, 1]\n", "arguments", 5);
    expect_error("paint near of too few", "plob3d 0.1\nadd.cube\npaint near: [[0, 0, 1], [1, 0, 0]], each: [0.2]\n", "arguments", 3);
    expect_error("paint near the same face twice", "plob3d 0.1\nadd.cube\npaint near: [[0, 0, 1], [0.1, 0, 2]], each: [0.2, 0.3]\n", "arguments", 3);
    expect_error("fill between two vertices", "plob3d 0.1\nadd.cube\nselect.faces '+z'\ndelete\nselect.verts near: [[-1, -1, 1], [1, -1, 1]]\nfill\n", "selection", 6);
    expect_ok("fill: a face between two parts", "plob3d 0.1\nadd.plane\nadd.plane at: [0, 0, 3]\nselect.verts near: [[-1, -1, 0], [1, 1, 0], [-1, -1, 3], [1, 1, 3]]\nfill\n", 8, 3);
    expect_ok("fill: one of the vertices in a place", "plob3d 0.1\nadd.plane\nadd.plane\nadd.plane at: [0, 0, 3]\nselect.verts near: [[-1, -1, 0], [1, 1, 0], [-1, -1, 3]]\nfill\n", 12, 4);
    expect_error("fill: vertices in a row", "plob3d 0.1\nadd.grid size: 2, divisions: 2\nselect.verts near: [[-1, 1, 0], [0, 0, 0], [1, -1, 0]]\nfill\n", "topology", 4);
    expect_error("fill: across an edge with two faces", "plob3d 0.1\nadd.cube\nadd.plane at: [5, 0, 0]\nselect.verts near: [[1, 1, 1], [1, -1, 1], [4, -1, 0], [4, 1, 0]]\nfill\n", "topology", 5);
    expect_error("fill what has its faces", "plob3d 0.1\nadd.cube\nselect.verts where: v => v.z > 0\nfill\n", "topology", 4);
    expect_error("fill by an edge that has two faces", "plob3d 0.1\nadd.cube\nselect.faces '+z'\ndelete\nselect.edges near: [1, 1, 0]\nfill\n", "topology", 6);
    expect_error("drag along a line", "plob3d 0.1\nadd.cube\ndrag [[1, 1, 1], [2, 2, 2]]\n", "type", 3);
    expect_error("drag to nowhere", "plob3d 0.1\nadd.cube\ndrag [1, 1, 1]\n", "missing-option", 3);
    expect_error("align near one vertex twice", "plob3d 0.1\nadd.cube\nalign z: 1, near: [[1, 1, 1], [1, 1, 1.1]]\n", "arguments", 3);
    expect_error("moveTo nowhere", "plob3d 0.1\nadd.plane\nmoveTo pivot: 'origin'\n", "missing-option", 3);
    expect_error("moveTo a list", "plob3d 0.1\nadd.plane\nmoveTo [[0, 0, 0], [1, 1, 1]]\n", "type", 3);
    expect_error("align to a list", "plob3d 0.1\nadd.plane\nalign z: [1, 2, 3, 4]\n", "type", 3);
    expect_error("rgb of too few digits", "plob3d 0.1\nlet c = rgb('#fff')\n", "type", 2);
    expect_error("srgb of a string", "plob3d 0.1\nlet c = srgb('white')\n", "type", 2);
#undef PAGE
#undef END
}

/* dissolve: which corners go, and when the merged face keeps the UVs and colors (spec/operations.md) */
static void test_dissolve(void) {
#define TWO "plob3d 0.1\nadd.plane size: [2, 1]\nloopCut x: 0\nselect.all\n"
#define MAPPED TWO "uv.planar\npaint [1, 0, 0]\n"
    static const struct {
        const char *what, *src;
        int faces, verts;
        unsigned has_uv, has_color; /* of face 0 */
    } cases[] = {
        {"an edge, its ends on a border", TWO "select.edges boundary: false\ndissolve\n", 1, 4, 0, 0},
        {"a vertex on a border", TWO "select.verts near: [0, 0.5, 0]\ndissolve\n", 1, 5, 0, 0},
        {"both vertices of the cut", TWO "select.verts where: v => v.x == 0\ndissolve\n", 1, 4, 0, 0},
        {"faces: the border as it is", TWO "dissolve\n", 1, 6, 0, 0},
        {"mapped and painted as one", MAPPED "select.edges boundary: false\ndissolve\n", 1, 4, 1, 1},
        {"by its faces", MAPPED "dissolve\n", 1, 6, 1, 1},
        {"by a vertex", MAPPED "select.verts near: [0, 0.5, 0]\ndissolve\n", 1, 5, 1, 1},
        {"mapped apart", MAPPED "select.faces near: [1, 0, 0]\nuv.move [3, 0]\nselect.edges boundary: false\ndissolve\n", 1, 4, 0, 1},
        {"painted apart", MAPPED "select.faces near: [1, 0, 0]\npaint [0, 1, 0]\nselect.edges boundary: false\ndissolve\n", 1, 4, 1, 0},
        {"one of them unmapped", TWO "select.faces near: [1, 0, 0]\nuv.planar\nselect.edges boundary: false\ndissolve\n", 1, 4, 0, 0},
        {"another UV layer apart", MAPPED "uv.layer 'b'\nselect.faces near: [1, 0, 0]\nuv.planar\nselect.edges boundary: false\ndissolve\n", 1, 4, 0, 1},
        {"a corner keeps the others' mapping", MAPPED "select.verts near: [1, 0.5, 0]\ndissolve\n", 2, 5, 1, 1},
        {"a triangle's corner takes it along", "plob3d 0.1\nadd.face [[0, 0, 0], [1, 0, 0], [0, 1, 0]]\nselect.verts near: [1, 0, 0]\ndissolve\n", 0, 2, 0, 0},
        {"an edge, where the outline bends", TWO "select.verts near: [0, 0.5, 0]\nmove [0, 0.1, 0]\nselect.edges boundary: false\ndissolve\n", 1, 5, 0, 0},
        {"a border edge stays", TWO "select.edges near: [-0.5, 0.5, 0]\ndissolve\n", 2, 6, 0, 0},
    };
    int i;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        plob_program *p = plob_load(cases[i].src, strlen(cases[i].src), "t.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_mesh m;
        unsigned flags;
        plob_result_mesh(r, &m);
        flags = m.nfaces ? (unsigned)m.face_flags[0] : 0;
        if (!plob_result_ok(r) || m.nfaces != cases[i].faces || m.nverts != cases[i].verts ||
            !(flags & PLOB_FACE_HAS_UV) != !cases[i].has_uv || !(flags & PLOB_FACE_HAS_COLOR) != !cases[i].has_color) {
            printf("FAIL dissolve %s: ok %d, %d faces, %d vertices, flags %x\n", cases[i].what, plob_result_ok(r), m.nfaces, m.nverts, flags);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
#undef TWO
#undef MAPPED
}

/* uv.set with a hexagon: the corners get their UVs, inside points the fan triangles' (spec/operations.md) */
static void test_uv_set_ngon(void) {
    static const char *src =
        "plob3d 0.1\nlet h = sqrt(3) / 2\nadd.circle segments: 6, radius: 1, fill: 'ngon'\npoke\nselect.all\n"
        "uv.set at: [[1, 0, 0], [0.5, h, 0], [-0.5, h, 0], [-1, 0, 0], [-0.5, -h, 0], [0.5, -h, 0]], "
        "uv: [[1, 0.5], [0.75, 0], [0.25, 0], [0, 0.5], [0.25, 1], [0.75, 1]]\n";
    plob_program *p = plob_load(src, strlen(src), "t.plob");
    plob_result *r = plob_run(p, PLOB_ALL_STEPS);
    plob_mesh m;
    int f, k, center = 0, corners = 0;
    plob_result_mesh(r, &m);
    for (f = 0; f < m.nfaces; f++)
        for (k = 0; k < m.face_size[f]; k++) {
            int v = m.face_verts[m.face_start[f] + k];
            const double *uv = m.corner_uvs + 2 * (m.face_start[f] + k), *pos = m.positions + 3 * v;
            if (pos[0] == 0 && pos[1] == 0) center += uv[0] == 0.5 && uv[1] == 0.5;
            else if (pos[0] == 1 && pos[1] == 0) corners += uv[0] == 1 && uv[1] == 0.5;
        }
    if (!plob_result_ok(r) || m.nfaces != 6 || center != 6 || corners != 2) {
        printf("FAIL uv.set with a hexagon (%d faces, center %d, corner %d)\n", m.nfaces, center, corners);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* The diagonal a quad's two triangles share: its lower corner's vertex index, -1 without the quad. The
 * face is the one of 4 corners facing `dir` (0 x, 1 y, 2 z; signed by `sign`) most. */
static int quad_diagonal(const plob_result *r, int axis, double sign, uint32_t *flags, int *first) {
    plob_mesh m;
    plob_tris t;
    int f, i, k, best = -1, a = -1, b = -1;
    double most = 0;
    plob_result_mesh(r, &m);
    plob_result_tris((plob_result *)r, &t);
    for (i = 0; i < t.ntris; i++) {
        double n = t.normals[3 * t.indices[3 * i] + axis] * sign;
        if (m.face_size[t.tri_face[i]] == 4 && n > most) most = n, best = t.tri_face[i];
    }
    if (best < 0) return -1;
    for (i = 0; i < t.ntris; i++) { /* the corners in both of the face's triangles */
        int seen[3];
        if (t.tri_face[i] != best) continue;
        for (k = 0; k < 3; k++) seen[k] = t.source_vert[t.indices[3 * i + k]];
        for (f = i + 1; f < t.ntris; f++) {
            int j;
            if (t.tri_face[f] != best) continue;
            for (k = 0; k < 3; k++)
                for (j = 0; j < 3; j++)
                    if (t.source_vert[t.indices[3 * f + j]] == seen[k]) {
                        if (a < 0) a = seen[k];
                        else b = seen[k];
                    }
        }
    }
    *flags = m.face_flags[best];
    *first = m.face_verts[m.face_start[best]];
    return a < b ? a : b;
}

/* fan, uv.set fan: and uv.reset: which corner a face starts at, and how it is triangulated
 * (spec/operations.md). A plane's vertices are (-1, -1), (1, -1), (1, 1), (-1, 1), numbered 0 to 3; the kite's vertex
 * 2 is drawn out to (2, 2), so its shape asks for the diagonal 1-3. */
static void test_fan(void) {
#define KITE PLANE "select.verts where: v => v.x > 0 and v.y > 0\nmove [1, 1, 0]\nselect.all\n"
#define PLANE "plob3d 0.1\nadd.plane size: 2\n"
    static const struct {
        const char *what, *src;
        int diagonal, first, fan; /* the diagonal's lower vertex, the face's first, whether it is a fan */
    } cases[] = {
        {"as made", PLANE, 0, 0, 0},
        {"fan from a corner", PLANE "fan from: [1, -1, 0]\n", 1, 1, 1},
        {"fan from the other end", PLANE "fan from: [-1, 1, 0]\n", 1, 3, 1},
        {"fan from a corner's number", PLANE "fan corner: 1\n", 1, 1, 1},
        {"counted round, back", PLANE "fan corner: -1\n", 1, 3, 1},
        {"counted from where it starts", PLANE "fan corner: 3\nfan corner: 7\n", 0, 2, 1},
        {"the back of a card from its other end", PLANE "flip\nfan corner: 1\nflip\n", 1, 3, 1},
        {"fan along a diagonal", PLANE "fan along: [[1, -1, 0], [-1, 1, 0]]\n", 1, 1, 1},
        {"fan along the same from its other end", PLANE "fan along: [[[-1, 1, 0], [1, -1, 0]]]\n", 1, 3, 1},
        {"fan from one of several points", PLANE "fan from: [[9, 9, 9], [1, 1, 0]]\n", 0, 2, 1},
        {"a kite by its shape", KITE, 1, 0, 0},
        {"a kite as a fan", KITE "fan\n", 0, 0, 1},
        {"fan false", KITE "fan\nfan false\n", 1, 0, 0},
        {"uv.set fan", PLANE "uv.set at: [[1, -1, 0], [1, 1, 0], [-1, 1, 0], [-1, -1, 0]], uv: [[0, 0], [1, 0], [1, 1], [0, 1]], fan: true\n", 1, 1, 1},
        {"uv.set without it", PLANE "uv.set at: [[1, -1, 0], [1, 1, 0], [-1, 1, 0], [-1, -1, 0]], uv: [[0, 0], [1, 0], [1, 1], [0, 1]]\n", 0, 0, 0},
        {"kept when moved and flipped twice", PLANE "fan from: [1, -1, 0]\nmove [0, 0, 1]\nflip\nflip\n", 1, 1, 1},
        {"cleared by a corner cut in", KITE "fan\nselect.edges where: e => e.y < -0.9\nsubdivide\ndissolve\n", 1, -1, 0},
    };
    int i;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        plob_program *p;
        plob_result *r = run(cases[i].src, &p);
        uint32_t flags = 0;
        int first = -1, d = plob_result_ok(r) ? quad_diagonal(r, 2, 1, &flags, &first) : -2;
        if (d != cases[i].diagonal || (cases[i].first >= 0 && first != cases[i].first) || ((flags & PLOB_FACE_FAN) != 0) != cases[i].fan) {
            printf("FAIL fan, %s: diagonal from vertex %d (want %d), starts at %d (want %d), flags %u\n", cases[i].what, d,
                   cases[i].diagonal, first, cases[i].first, (unsigned)flags);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    { /* mirror editing: the left side starts at the mirror image of the right side's corner */
        plob_program *p;
        plob_result *r = run("plob3d 0.1\nadd.cube size: 2\nsymmetry 'x'\nselect.faces '+x'\nfan from: [1, -1, 1]\n", &p);
        uint32_t fr = 0, fl = 0;
        int a = -1, b = -1;
        plob_mesh m;
        quad_diagonal(r, 0, 1, &fr, &a);
        quad_diagonal(r, 0, -1, &fl, &b);
        plob_result_mesh(r, &m);
        if (a < 0 || b < 0 || !(fr & PLOB_FACE_FAN) || !(fl & PLOB_FACE_FAN) || m.positions[3 * a] != 1 || m.positions[3 * b] != -1 ||
            m.positions[3 * a + 1] != -1 || m.positions[3 * b + 1] != -1 || m.positions[3 * a + 2] != 1 || m.positions[3 * b + 2] != 1) {
            printf("FAIL fan with mirror editing: starts at vertices %d and %d\n", a, b);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    { /* uv.reset: the outline's points from the first corner on */
        plob_program *p;
        plob_result *r = run(PLANE "fan from: [1, -1, 0]\nuv.reset uv: [[0, 0], [0.25, 0], [0.5, 1], [0, 1]]\n", &p);
        plob_mesh m;
        plob_result_mesh(r, &m);
        if (!plob_result_ok(r) || m.nfaces != 1 || m.face_verts[0] != 1 || m.corner_uvs[0] != 0 || m.corner_uvs[2] != 0.25 ||
            m.corner_uvs[5] != 1 || !(m.face_flags[0] & PLOB_FACE_FAN)) {
            printf("FAIL uv.reset: first corner %d at %g, second at %g\n", m.face_verts[0], m.corner_uvs[0], m.corner_uvs[2]);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    expect_warning("a folded quad", PLANE "select.verts where: v => v.x > 0 and v.y > 0\nmove [0, 0, 1]\n", "non-planar");
    expect_no_warning("a folded quad as a fan", PLANE "fan\nselect.verts where: v => v.x > 0 and v.y > 0\nmove [0, 0, 1]\n", "non-planar");
    { /* snap: the numbers one would write, and mirror editing */
        plob_program *p;
        plob_result *r = run("plob3d 0.1\nadd.cube size: 0.64, tag: 'a'\nselect.all\nsnap 0.1\nadd.cube size: 1, at: [0, 0, 5]\nsymmetry 'x'\n"
                             "select.verts where: v => v.x > 0 and v.z > 4\nsnap 0.75\n", &p);
        plob_mesh m;
        plob_result_mesh(r, &m);
        if (!plob_result_ok(r) || m.positions[0] != -0.3 || m.positions[3 * 8] != -0.75 || m.positions[3 * 8 + 2] != 4.5) {
            printf("FAIL snap: %.17g, %.17g, %.17g\n", m.positions[0], m.positions[3 * 8], m.positions[3 * 8 + 2]);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    expect_ok("snap of decimal halves", "plob3d 0.1\nadd.face [[0.35, 0.45, 2.95], [-0.15, 0.55, -2.95], [1.25, -0.65, 0.85]]\nsnap 0.1\n"
                                        "select.verts near: [[0.4, 0.5, 3], [-0.2, 0.6, -3], [1.3, -0.7, 0.9]], expect: 3\n"
                                        "select.verts where: v => v.x == 0.4 and v.y == 0.5 and v.z == 3 or v.x == -0.2 and v.z == -3 or v.y == -0.7, expect: 3\n", 3, 1);
    expect_error("snap to no grid", PLANE "snap 0\n", "arguments", 3);
    expect_ok("add.face", "plob3d 0.1\nadd.face [[0, 0, 0], [2, 0, 0], [1, 1, 0.5]], at: [0, 0, 1], tag: 'card'\nselect.tagged 'card', expect: 1\n", 3, 1);
    expect_error("add.face of two points", "plob3d 0.1\nadd.face [[0, 0, 0], [2, 0, 0]]\n", "arguments", 2);
    expect_error("add.face of points in a line", "plob3d 0.1\nadd.face [[0, 0, 0], [1, 0, 0], [2, 0, 0]]\n", "zero-area", 2);
    expect_error("fan from a point that is no corner", PLANE "fan from: [0, 0, 0]\n", "arguments", 3);
    expect_error("fan false takes no from", PLANE "fan false, from: [1, 1, 0]\n", "arguments", 3);
    expect_error("fan false takes no corner", PLANE "fan false, corner: 1\n", "arguments", 3);
    expect_error("fan corner of too few", "plob3d 0.1\nadd.cube\nfan corner: [1, 2]\n", "arguments", 3);
    expect_error("fan corner and a half", PLANE "fan corner: 1.5\n", "arguments", 3);
    expect_error("fan along a side", PLANE "fan along: [[-1, -1, 0], [1, -1, 0]]\n", "arguments", 3);
    expect_error("fan by a line and a point", PLANE "fan along: [[-1, -1, 0], [1, 1, 0]], from: [1, 1, 0]\n", "arguments", 3);
    expect_error("fan by a point and a number", PLANE "fan from: [1, 1, 0], corner: 1\n", "arguments", 3);
    expect_error("fan without a selection", PLANE "select.none\nfan\n", "selection", 4);
    expect_error("uv.set fan on another polygon", PLANE "uv.set at: [[1, -1, 0], [1, 1, 0], [-1, 1, 0]], uv: [[0, 0], [1, 0], [1, 1]], fan: true\n",
                 "arguments", 3);
    expect_error("uv.reset with too few points", PLANE "uv.reset uv: [[0, 0], [1, 0], [1, 1]]\n", "arguments", 3);
    expect_error("uv.reset without an outline", PLANE "uv.reset fan: true\n", "arguments", 3);
    expect_error("uv.reset in pixels of no texture", PLANE "uv.reset pixels: [[0, 0], [1, 0], [1, 1], [0, 1]]\n", "arguments", 3);
#undef PLANE
#undef KITE
}

/* material.import: another model's materials, with their textures and animations, and no geometry */
static void test_material_import(void) {
    static const char *LIB = "plob3d 0.1\ntexture 'page', file: 'page.png', size: [16, 16]\nmaterial.define 'red', color: [1, 0, 0]\n"
                             "material.define 'glow', texture: 'page', alpha: 'add'\n"
                             "material.animate 'glow', frames: [{ duration: 0.1 }, { duration: 0.1, uv: 'second' }]\n";
    static const struct {
        const char *what, *src, *code;
    } errs[] = {
        {"a name it doesn't define", "plob3d 0.1\nmaterial.import 'lib.plob', names: ['red', 'blue']\n", "unknown-material"},
        {"no materials", "plob3d 0.1\nmaterial.import 'bare.plob'\n", "arguments"},
        {"defined otherwise here", "plob3d 0.1\nmaterial.define 'red', color: [0, 1, 0]\nmaterial.import 'lib.plob'\n", "redefined"},
        {"a missing model", "plob3d 0.1\nmaterial.import 'nope.plob'\n", "unresolved"},
    };
    plob_program *p;
    plob_result *r;
    int i, glow = -1, red = -1;
    memset(&FH, 0, sizeof FH);
    FH.names[0] = "lib.plob", FH.data[0] = LIB;
    FH.names[1] = "bare.plob", FH.data[1] = "plob3d 0.1\nadd.cube\n";
    for (i = 0; i < (int)(sizeof errs / sizeof errs[0]); i++) {
        r = run_files(errs[i].src, &p);
        if (strcmp(first_error_code(r), errs[i].code) != 0) {
            printf("FAIL material.import, %s: expected %s, got '%s'\n", errs[i].what, errs[i].code, first_error_code(r));
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    /* twice: the same definitions, so nothing clashes */
    r = run_files("plob3d 0.1\nmaterial.import 'lib.plob', prefix: 'fx_'\nmaterial.import 'lib.plob', names: 'fx_none'\n", &p);
    if (strcmp(first_error_code(r), "unknown-material") != 0) {
        printf("FAIL material.import: names are the model's own, not prefixed\n");
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
    r = run_files("plob3d 0.1\nmaterial.import 'lib.plob'\nmaterial.import 'lib.plob', names: 'glow'\nadd.cube\nmaterial 'glow'\n", &p);
    for (i = 0; i < plob_result_material_count(r); i++) {
        if (!strcmp(plob_result_material(r, i).name, "glow")) glow = i;
        if (!strcmp(plob_result_material(r, i).name, "red")) red = i;
    }
    if (!plob_result_ok(r) || glow < 0 || red < 0 || plob_result_material(r, glow).nframes != 2 || plob_result_material(r, glow).texture_index != 0 ||
        plob_result_material(r, glow).frames[1].uv_layer != 1 || plob_result_material(r, red).color[0] != 1 || plob_result_object_count(r) != 1) {
        printf("FAIL material.import: %s (glow %d, red %d)\n", first_error_code(r), glow, red);
        failures++;
    }
    if (plob_program_reference_count(p) != 2 || plob_program_reference(p, 0).kind != PLOB_REF_MODEL) {
        printf("FAIL material.import: %d references\n", plob_program_reference_count(p));
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
    /* where a material comes from: the file that defines it, through another's import and renamed */
    FH.names[2] = "mid.plob", FH.data[2] = "plob3d 0.1\nmaterial.import 'lib.plob', names: 'glow', prefix: 'a_'\nadd.cube material: 'a_glow'\n";
    r = run_files("plob3d 0.1\nmaterial.define 'own'\nobject 'x', import: 'mid.plob', prefix: 'b_'\n", &p);
    for (i = 0, glow = 0; i < plob_result_material_count(r); i++) {
        plob_material m = plob_result_material(r, i);
        if (!strcmp(m.name, "b_a_glow")) glow = m.origin && m.origin_name && !strcmp(m.origin, "lib.plob") && !strcmp(m.origin_name, "glow");
        else if (m.origin || m.origin_name) glow = -1;
    }
    if (!plob_result_ok(r) || glow != 1) {
        printf("FAIL an imported material's origin: %s (%d)\n", first_error_code(r), glow);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* mirror and uv.mirror without at: mirror editing's plane on the same axis, else 0 */
static void test_mirror_plane(void) {
    static const struct {
        const char *src;
        double maxx; /* the mesh's largest x after mirror */
    } cases[] = {
        {"add.cube size: 1, at: [-1, 0, 0]\nmirror 'x', selected: true\n", 1.5},
        {"symmetry 'x', at: 0.5\nadd.cube size: 1, at: [-1, 0, 0]\nmirror 'x', selected: true\n", 2.5},
        {"symmetry 'x', at: 0.5\nadd.cube size: 1, at: [-1, 0, 0]\nmirror 'x', at: 0, selected: true\n", 1.5},
        {"symmetry 'y', at: 0.5\nadd.cube size: 1, at: [-1, 0, 0]\nmirror 'x', selected: true\n", 1.5},
    };
    static const char *grid = "plob3d 0.1\nadd.grid size: 1, divisions: [2, 1], at: [0.5, 0, 0]\nuv.unwrap\nselect.faces where: f => f.x < 0.5\n";
    char src[400];
    int i, v;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        plob_program *p;
        plob_result *r;
        plob_mesh m;
        double maxx = -1e9;
        snprintf(src, sizeof src, "plob3d 0.1\n%s", cases[i].src);
        r = run(src, &p);
        plob_result_mesh(r, &m);
        for (v = 0; v < m.nverts; v++)
            if (m.positions[3 * v] > maxx) maxx = m.positions[3 * v];
        if (!plob_result_ok(r) || m.nfaces != 12 || maxx != cases[i].maxx) {
            printf("FAIL mirror's plane, case %d: %d faces, largest x %g, expected %g\n", i, m.nfaces, maxx, cases[i].maxx);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    /* the grid's halves mirror each other across x = 0.5, not 0 */
    snprintf(src, sizeof src, "%ssymmetry 'x', at: 0.5\nuv.mirror 'x'\n", grid);
    expect_ok("uv.mirror across the mirror editing plane", src, 6, 2);
    snprintf(src, sizeof src, "%suv.mirror 'x'\n", grid);
    expect_error("uv.mirror across x = 0", src, "topology", 5);
    snprintf(src, sizeof src, "%ssymmetry 'x', at: 0.5\nuv.mirror 'x', at: 0\n", grid);
    expect_error("uv.mirror with at: 0", src, "topology", 6);
}

/* symmetrize (spec/operations.md): how many faces have no mirror image across axis = at, corners reversed
 * and the same UVs, colors and material on it (but a face that is its own keeps its picture) */
static int faces_without_mirror_image(const plob_mesh *m, int axis, double at) {
    int f, h, k, j, i, missing = 0;
    for (f = 0; f < m->nfaces; f++) {
        int n = m->face_size[f], fs = m->face_start[f], found = 0;
        for (h = 0; h < m->nfaces && !found; h++)
            for (j = 0; j < n && !found && m->face_size[h] == n && m->face_material[h] == m->face_material[f]; j++) {
                int hs = m->face_start[h], same = 1;
                for (k = 0; k < n && same; k++) {
                    int cf = fs + k, ch = hs + (j + n - k) % n;
                    for (i = 0; i < 3; i++) {
                        double p = m->positions[3 * m->face_verts[cf] + i], q = m->positions[3 * m->face_verts[ch] + i];
                        same &= q == (i == axis ? at + (at - p) : p);
                    }
                    for (i = 0; i < 2 && h != f; i++) same &= m->corner_uvs[2 * cf + i] == m->corner_uvs[2 * ch + i];
                    for (i = 0; i < 4 && h != f; i++) same &= m->corner_colors[4 * cf + i] == m->corner_colors[4 * ch + i];
                }
                found = same;
            }
        missing += !found;
    }
    return missing;
}

static void test_symmetrize(void) {
    static const struct {
        const char *what, *src;
        int nfaces, axis;
        double at;
        int missing;
    } cases[] = {
        /* the top and the front are bent on the left: cut in the middle; the bottom and the back stay whole */
        {"symmetrize", "add.cube size: 2\nuv.box\npaint each: [0.1, 0.2, 0.3, 0.4, 0.5, 0.6]\ndrag [1, -1, 1], [1.5, -1, 1.4]\n"
                       "symmetrize\nexpect closed: true\n", 8, 0, 0, 0},
        {"symmetrize '+x'", "add.cube size: 2\nuv.box\npaint each: [0.1, 0.2, 0.3, 0.4, 0.5, 0.6]\ndrag [1, -1, 1], [1.5, -1, 1.4]\n"
                            "symmetrize '+x'\nexpect closed: true\n", 8, 0, 0, 0},
        /* the same shape on both sides, other pictures and shades: the faces across stay whole */
        {"symmetrize a symmetric shape", "add.cube size: 2\nuv.box\npaint each: [0.1, 0.2, 0.3, 0.4, 0.5, 0.6]\nsymmetrize\nexpect closed: true\n", 6, 0, 0, 0},
        {"symmetrize across another plane", "add.cube size: 2\nuv.box\nsubdivide cuts: 2\nrandomize 0.1, seed: 3\nsymmetrize '+y', at: 0.4\n"
                                            "expect closed: true\n", -1, 1, 0.4, 0},
        {"symmetrize across the mirror editing plane", "symmetry 'z', at: 0.5\nadd.cube size: 2\nsymmetrize '-z'\nexpect closed: true\n",
         10, 2, 0.5, 0},
        /* one part of two: the other isn't touched, and what lies in the plane stays as it is */
        {"symmetrize the selected parts", "add.cube size: 1, at: [2, 0, 0]\nadd.plane size: 1, rotate: [0, 90, 0]\nadd.cube size: 1, at: [-2, 0, 3]\n"
                                          "symmetrize selected: true\n", 6 + 1 + 12, 0, 0, 6 + 1},
        {"symmetrize a card in the plane", "add.plane size: 1, rotate: [0, 90, 0]\nadd.cube size: 1, at: [-2, 0, 3]\nsymmetrize\n", 1 + 12, 0, 0, 1},
        /* the vertices nearly on the plane are put on it, on either side of it */
        {"symmetrize, merging at the plane", "add.grid size: 2, divisions: [2, 1]\ndrag [0, -1, 0], [0.0004, -1, 0]\ndrag [0, 1, 0], [-0.0004, 1, 0]\nsymmetrize\n", 2, 0, 0, 0},
    };
    char src[700];
    int i, f, sharp = 0;
    plob_program *p;
    plob_result *r;
    plob_mesh m;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        int missing;
        snprintf(src, sizeof src, "plob3d 0.1\n%s", cases[i].src);
        r = run(src, &p);
        plob_result_mesh(r, &m);
        missing = faces_without_mirror_image(&m, cases[i].axis, cases[i].at);
        if (!plob_result_ok(r) || (cases[i].nfaces >= 0 && m.nfaces != cases[i].nfaces) || missing != cases[i].missing) {
            printf("FAIL %s: %s, %d faces (expected %d), %d without a mirror image (expected %d)\n", cases[i].what,
                   plob_result_ok(r) ? "ok" : first_error_code(r), m.nfaces, cases[i].nfaces, missing, cases[i].missing);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    /* a face across the plane keeps its picture; the marks of the side that goes go with it */
    r = run("plob3d 0.1\nadd.cube size: 2\nuv.box\nselect.edges where: e => e.a.x > 0 and e.b.x > 0, expect: 4\nmarkSharp\n"
            "select.edges where: e => e.a.x < 0 and e.b.x < 0 and e.a.z > 0 and e.b.z > 0, expect: 1\nmarkSharp\nsymmetrize\n"
            "select.edges where: e => e.sharp, expect: 2\nselect.faces normal: '+z', expect: 1\n", &p);
    plob_result_mesh(r, &m);
    for (f = 0; f < m.nfaces; f++)
        if (m.face_selected && m.face_selected[f]) {
            const double *uv = m.corner_uvs + 2 * m.face_start[f];
            sharp = m.face_size[f] == 4 && uv[0] != uv[2]; /* its u still runs from side to side */
        }
    if (!plob_result_ok(r) || !sharp) {
        printf("FAIL symmetrize: a face across the plane, and the marks: %s\n", plob_result_ok(r) ? "its picture changed" : first_error_code(r));
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
    expect_error("symmetrize with nothing on that side", "plob3d 0.1\nadd.cube size: 1, at: [2, 0, 0]\nsymmetrize\n", "topology", 3);
    expect_error("symmetrize merge", "plob3d 0.1\nadd.cube\nsymmetrize merge: -1\n", "arguments", 3);
    expect_error("symmetrize side", "plob3d 0.1\nadd.cube\nsymmetrize 'x'\n", "type", 3);
}

/* Mirror twins (spec/operations.md 2.22): two mirrored parts meeting at a corner on the plane, each
 * its own vertex there, are each other's mirror side at that corner too */
static void test_parts_meeting_on_plane(void) {
    static const char *parts = "plob3d 0.1\ntexture 't', size: [8, 8]\nmaterial.define 'm', texture: 't'\nsymmetry 'x'\n"
                               "add.plane size: [1, 1], at: [-0.7, 0, 0]\nmirror 'x', selected: true\n"
                               "select.verts where: v => v.x < 0 and v.x > -0.5 and v.y > 0, expect: 1\nalign x: 0\n"
                               "select.all\nmaterial 'm'\nselect.faces where: f => f.x < 0, expect: 1\n";
    char src[900];
    plob_program *p;
    plob_result *r;
    plob_mesh m;
    int v, at = 0;
    snprintf(src, sizeof src, "%suv.set at: [[-1.2, -0.5, 0], [-0.2, -0.5, 0], [0, 0.5, 0], [-1.2, 0.5, 0]], pixels: [[0, 0], [8, 0], [8, 8], [0, 8]]\n",
             parts);
    expect_no_warning("uv.set of a part meeting its mirror image on the plane", src, "asymmetric");
    /* moving the right part moves the left one, the corners on the plane together */
    snprintf(src, sizeof src, "%smove [0, 0.2, 0]\n", parts);
    r = run(src, &p);
    plob_result_mesh(r, &m);
    for (v = 0; v < m.nverts; v++) at += m.positions[3 * v] == 0 && m.positions[3 * v + 1] == 0.7;
    if (!plob_result_ok(r) || at != 2) {
        printf("FAIL a part meeting its mirror image on the plane: %d corners at (0, 0.7), expected 2\n", at);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* subdivide with edges selected (spec/operations.md): points cut into the edges, the faces around them
 * keeping them as corners, and the new points selected */
static void test_subdivide_edges(void) {
    static const char *cube = "plob3d 0.1\nadd.cube size: 3\n"
                              "select.edges where: e => e.a.z > 1 and e.b.z > 1 and e.a.y < -1 and e.b.y < -1, expect: 1\n";
    char src[600];
    plob_program *p;
    plob_result *r;
    plob_mesh m;
    int f, v, six = 0, sel = 0, at = 0;
    snprintf(src, sizeof src, "%ssubdivide 2\n", cube);
    r = run(src, &p);
    plob_result_mesh(r, &m);
    for (f = 0; f < m.nfaces; f++) six += m.face_size[f] == 6;
    for (v = 0; v < m.nverts; v++)
        if (m.selection_kind == PLOB_VERT && m.vert_selected[v]) {
            sel++;
            at += dm_abs_t(dm_abs_t(m.positions[3 * v]) - 0.5) < 1e-12 && m.positions[3 * v + 1] == -1.5 && m.positions[3 * v + 2] == 1.5;
        }
    if (!plob_result_ok(r) || m.nverts != 10 || m.nfaces != 6 || six != 2 || sel != 2 || at != 2) {
        printf("FAIL subdivide of an edge: %d vertices, %d faces (%d with 6 corners), %d selected (%d where cut)\n", m.nverts, m.nfaces, six,
               sel, at);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
    /* then connect splits a face at a new point */
    snprintf(src, sizeof src, "%ssubdivide\nselect.verts where: v => abs(v.x) < 0.01 or (v.x > 1 and v.y > 1 and v.z > 1), expect: 2\nconnect\n",
             cube);
    expect_ok("connect at a point cut into an edge", src, 9, 7);
    expect_ok("subdivide a triangle", "plob3d 0.1\nadd.face [[0, 0, 0], [3, 0, 0], [0, 3, 0]]\nsubdivide\nselect.faces '+z', where: f => abs(f.area - 4.5 / 4) < 0.001, expect: 4\n", 6, 4);
    expect_ok("subdivide two triangles", "plob3d 0.1\nadd.plane size: 2\ntriangulate\nsubdivide 3\nselect.faces '+z', where: f => abs(f.area - 2 / 16) < 0.001, expect: 32\n", 25, 32);
    expect_error("subdivide of a pentagon", "plob3d 0.1\nadd.face [[0, 0, 0], [2, 0, 0], [3, 1, 0], [1, 2, 0], [-1, 1, 0]]\nsubdivide\n", "topology", 3);
    expect_error("subdivide with no edges selected", "plob3d 0.1\nadd.cube\nselect.edges where: e => e.a.x > 5, allowEmpty: true\nsubdivide\n",
                 "selection", 4);
}

/* uv.flipbook layers: (spec/operations.md): named layers, shared by faces with different first outlines */
static void test_flipbook_layers(void) {
    static const char *head = "plob3d 0.1\ntexture 't', size: [64, 64]\nmaterial.define 'm', texture: 't'\n"
                              "add.grid size: 2, divisions: [2, 1]\nmaterial 'm'\n"
                              "select.faces where: f => f.x < 0, expect: 1\n"
                              "uv.set at: [[-1, -1, 0], [0, -1, 0], [0, 1, 0], [-1, 1, 0]], pixels: [[0, 10], [10, 10], [10, 0], [0, 0]]\n"
                              "select.faces where: f => f.x > 0, expect: 1\n"
                              "uv.set at: [[0, -1, 0], [1, -1, 0], [1, 1, 0], [0, 1, 0]], pixels: [[20, 10], [30, 10], [30, 0], [20, 0]]\n";
    static const struct {
        const char *what, *src, *code;
    } errs[] = {
        {"name and layers", "select.all\nuv.flipbook 'f', layers: ['a'], pixels: [[[0, 0], [10, 0], [10, 10], [0, 10]], [[40, 0], [50, 0], [50, 10], [40, 10]]]\n",
         "arguments"},
        {"neither", "select.all\nuv.flipbook pixels: [[[0, 0], [10, 0], [10, 10], [0, 10]], [[40, 0], [50, 0], [50, 10], [40, 10]]]\n", "arguments"},
        {"too few names", "select.all\nuv.flipbook layers: ['a'], pixels: [[[0, 0], [10, 0], [10, 10], [0, 10]], [[40, 0], [50, 0], [50, 10], [40, 10]], "
                          "[[40, 20], [50, 20], [50, 30], [40, 30]]]\n",
         "arguments"},
        {"empty name", "select.all\nuv.flipbook layers: [''], pixels: [[[0, 0], [10, 0], [10, 10], [0, 10]], [[40, 0], [50, 0], [50, 10], [40, 10]]]\n",
         "arguments"},
    };
    char src[1400];
    plob_program *p;
    plob_result *r;
    plob_mesh m;
    int i, ok = 0, layer = -1;
    for (i = 0; i < (int)(sizeof errs / sizeof errs[0]); i++) {
        snprintf(src, sizeof src, "%s%s", head, errs[i].src);
        p = plob_load(src, strlen(src), "t.plob");
        r = plob_run(p, PLOB_ALL_STEPS);
        if (strcmp(first_error_code(r), errs[i].code) != 0) {
            printf("FAIL uv.flipbook layers:, %s: expected %s, got '%s'\n", errs[i].what, errs[i].code, first_error_code(r));
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    /* each half from its own first outline into the same layer 'b': the left one's (0, 10) and the
     * right one's (20, 10), both their outline's point 0, go to (40, 0) */
    snprintf(src, sizeof src,
             "%sselect.faces where: f => f.x < 0, expect: 1\nuv.flipbook layers: ['b'], pixels: [[[0, 10], [10, 10], [10, 0], [0, 0]], "
             "[[40, 0], [50, 0], [50, 10], [40, 10]]]\nselect.faces where: f => f.x > 0, expect: 1\n"
             "uv.flipbook layers: ['b'], pixels: [[[20, 10], [30, 10], [30, 0], [20, 0]], [[40, 0], [50, 0], [50, 10], [40, 10]]]\n",
             head);
    p = plob_load(src, strlen(src), "t.plob");
    r = plob_run(p, PLOB_ALL_STEPS);
    plob_result_mesh(r, &m);
    for (i = 0; i < m.nuv_layers; i++)
        if (!strcmp(m.uv_layer_names[i], "b")) layer = i;
    if (plob_result_ok(r) && layer == 1 && m.nuv_layers == 2) {
        const double *uv = m.corner_uv_layers[layer];
        int f, k, hits = 0;
        ok = 1;
        for (f = 0; f < m.nfaces; f++) {
            ok = ok && (m.face_uv_layers[f] & 2);
            for (k = 0; k < m.face_size[f]; k++) {
                int cn = m.face_start[f] + k;
                double u = m.corner_uvs[2 * cn] * 64, v = m.corner_uvs[2 * cn + 1] * 64;
                if ((u == 0 || u == 20) && v == 10) { /* each face's point 0 */
                    ok = ok && uv[2 * cn] == 40.0 / 64 && uv[2 * cn + 1] == 0;
                    hits++;
                }
            }
        }
        ok = ok && hits == 2;
    }
    if (!ok) {
        printf("FAIL uv.flipbook layers: two faces' first outlines into one layer (%s, layer %d)\n", first_error_code(r), layer);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* material.animate (spec/operations.md): frames kept as UV-unit matrices, pixels converted */
/* range and map: a frame list built with them, and values checked through a material's frames */
static void test_range_map(void) {
    static const char *src = "plob3d 0.1\ntexture 't', size: [256, 256]\nmaterial.define 'm', texture: 't'\n"
                             "let xs = map(range(2, 5), (x, i) => x * 10 + i)\n"
                             "material.animate 'm', pixels: true, frames: map(range(len(xs) * 4), k => { duration: 0.08, offset: [0, 2 * k] })\n"
                             "material.define 'n', texture: 't'\nmaterial.animate 'n', pixels: true, scroll: [xs[2], len(range(0))]\nadd.plane\n";
    plob_program *p = plob_load(src, strlen(src), "t.plob");
    plob_result *r = plob_run(p, PLOB_ALL_STEPS);
    plob_material m = plob_result_material(r, 1), n = plob_result_material(r, 2);
    if (!plob_result_ok(r) || m.nframes != 12 || m.frames[11].matrix[5] != 22.0 / 256 || n.scroll[0] != 42.0 / 256 || n.scroll[1] != 0) {
        printf("FAIL range/map: %s, %d frames\n", first_error_code(r), m.nframes);
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
    expect_error("range of fractions", "plob3d 0.1\nlet a = range(1.5)\nadd.plane\n", "type", 2);
    expect_error("map of a number", "plob3d 0.1\nlet a = map(3, k => k)\nadd.plane\n", "type", 2);
    expect_error("concat of a number", "plob3d 0.1\nlet a = concat([1], 2)\nadd.plane\n", "type", 2);
    expect_error("concat too long", "plob3d 0.1\nlet a = range(40000)\nlet b = concat(a, a)\nadd.plane\n", "type", 3);
    expect_error("range too long", "plob3d 0.1\nlet a = range(100000)\nadd.plane\n", "type", 2);
}

/* UV layers: uv.layer writes another layer; a frame shows it; the default layer is untouched */
static void test_uv_layers(void) {
    static const char *src = "plob3d 0.1\ntexture 't', size: [64, 64]\nmaterial.define 'm', texture: 't'\n"
                             "material.animate 'm', pixels: true, frames: [{ duration: 0.1 }, { duration: 0.1, uv: 'frame 1' }]\n"
                             "add.plane\nmaterial 'm'\nuv.fit pixels: [0, 0, 32, 32]\nuv.layer 'frame 1'\nuv.fit pixels: [32, 32, 64, 64]\n"
                             "uv.layer 'default'\nselect.none\n";
    plob_program *p = plob_load(src, strlen(src), "t.plob");
    plob_result *r = plob_run(p, PLOB_ALL_STEPS);
    plob_mesh m;
    plob_tris t;
    plob_material mt;
    int ok, k;
    plob_result_mesh(r, &m);
    plob_result_tris(r, &t);
    mt = plob_result_material(r, 1);
    ok = plob_result_ok(r) && m.nuv_layers == 2 && !strcmp(m.uv_layer_names[1], "frame 1") && (m.face_uv_layers[0] & 2) &&
         (m.face_flags[0] & PLOB_FACE_HAS_UV) && mt.nframes == 2 && mt.frames[0].uv_layer == 0 && mt.frames[1].uv_layer == 1 &&
         t.nuv_layers == 2;
    for (k = 0; ok && k < 4; k++) /* layer 0 on the page's first quarter, layer 1 on the last */
        ok = m.corner_uvs[2 * k] <= 0.5 && m.corner_uvs[2 * k + 1] <= 0.5 && m.corner_uv_layers[1][2 * k] >= 0.5 &&
             m.corner_uv_layers[1][2 * k + 1] >= 0.5;
    for (k = 0; ok && k < t.nverts; k++) ok = t.layer_uvs[1][2 * k] >= 0.5 && t.layer_uvs[0][2 * k] <= 0.5;
    if (!ok) {
        printf("FAIL uv layers: %s\n", first_error_code(r));
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
    expect_error("uv.layer without a name", "plob3d 0.1\nadd.plane\nuv.layer ''\n", "arguments", 3);
    expect_error("frame uv not a name", "plob3d 0.1\ntexture 't', size: [8, 8]\nmaterial.define 'm', texture: 't'\n"
                 "material.animate 'm', frames: [{ duration: 1, uv: 3 }]\n", "arguments", 4);
}

static void test_material_animate(void) {
    static const char *head = "plob3d 0.1\ntexture 'page', size: [256, 128]\ntexture 'b', size: [256, 128]\nmaterial.define 'm', texture: 'page'\n";
    static const struct {
        const char *what, *src, *code;
    } errs[] = {
        {"undefined material", "material.animate 'x', scroll: [0, 1]\n", "arguments"},
        {"scroll and frames", "material.animate 'm', scroll: [0, 1], frames: [{ duration: 1 }]\n", "arguments"},
        {"neither", "material.animate 'm'\n", "arguments"},
        {"no duration", "material.animate 'm', frames: [{ offset: [0, 1] }]\n", "arguments"},
        {"zero duration", "material.animate 'm', frames: [{ duration: 0 }]\n", "arguments"},
        {"unknown key", "material.animate 'm', frames: [{ duration: 1, ofset: [0, 1] }]\n", "arguments"},
        {"matrix and offset", "material.animate 'm', frames: [{ duration: 1, offset: [0, 1], matrix: [[1, 0, 0], [0, 1, 0]] }]\n", "arguments"},
        {"unknown texture", "material.animate 'm', frames: [{ duration: 1, texture: 'nope' }]\n", "unknown-texture"},
        {"twice", "material.animate 'm', scroll: [0, 1]\nmaterial.animate 'm', scroll: [1, 0]\n", "redefined"},
        {"pixels without a size", "material.define 'n', color: [1, 0, 0]\nmaterial.animate 'n', pixels: true, scroll: [0, 1]\n", "arguments"},
        {"outline and matrix", "material.animate 'm', frames: [{ duration: 1, outline: [[0, 0], [1, 0], [0, 1]], matrix: [[1, 0, 0], [0, 1, 0]] }]\n",
         "arguments"},
        {"outline on frame 0 only", "material.animate 'm', frames: [{ duration: 1, outline: [[0, 0], [1, 0], [0, 1]] }, { duration: 1 }]\n",
         "arguments"},
        {"outline on a later frame only", "material.animate 'm', frames: [{ duration: 1 }, { duration: 1, outline: [[0, 0], [1, 0], [0, 1]] }]\n",
         "arguments"},
        {"outline of two points", "material.animate 'm', frames: [{ duration: 1, outline: [[0, 0], [1, 0]] }]\n", "arguments"},
        {"outline without area", "material.animate 'm', frames: [{ duration: 1, outline: [[0, 0], [1, 1], [2, 2]] }]\n", "arguments"},
        {"outlines of other sizes",
         "material.animate 'm', frames: [{ duration: 1, outline: [[0, 0], [1, 0], [0, 1]] }, { duration: 1, outline: [[0, 0], [1, 0], [1, 1], [0, 1]] }]\n",
         "arguments"},
        {"outline not an affine image",
         "material.animate 'm', frames: [{ duration: 1, outline: [[0, 0], [2, 0], [2, 2], [0, 2]] }, { duration: 1, outline: [[0, 0], [2, 0], [3, 3], [0, 2]] }]\n",
         "arguments"},
    };
    char src[1200];
    plob_program *p;
    plob_result *r;
    plob_material mt;
    int i;
    for (i = 0; i < (int)(sizeof errs / sizeof errs[0]); i++) {
        snprintf(src, sizeof src, "%s%s", head, errs[i].src);
        p = plob_load(src, strlen(src), "t.plob");
        r = plob_run(p, PLOB_ALL_STEPS);
        if (strcmp(first_error_code(r), errs[i].code) != 0) {
            printf("FAIL material.animate, %s: expected %s, got '%s'\n", errs[i].what, errs[i].code, first_error_code(r));
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    snprintf(src, sizeof src, "%smaterial.animate 'm', pixels: true, frames: [{ duration: 0.04 }, { duration: 0.04, offset: [0, 6] },\n"
                              "    { duration: 0.04, scale: 2, rotate: 90 }, { duration: 0.1, matrix: [[1, 0, 10], [0, 1, 20]], texture: 'b' }]\n"
                              "material.define 's', texture: 'b'\nmaterial.animate 's', pixels: true, scroll: [0, 64]\n",
             head);
    p = plob_load(src, strlen(src), "t.plob");
    r = plob_run(p, PLOB_ALL_STEPS);
    mt = plob_result_material(r, 1);
    if (!plob_result_ok(r) || mt.animation != PLOB_ANIM_FRAMES || mt.nframes != 4) {
        printf("FAIL material.animate: %s, %d frames\n", first_error_code(r), mt.nframes);
        failures++;
    } else {
        const plob_uv_frame *f = mt.frames;
        int ok = f[0].matrix[0] == 1 && f[0].matrix[4] == 1 && f[0].matrix[2] == 0 && f[0].texture_index == -1; /* identity */
        ok = ok && f[1].matrix[5] == 6.0 / 128 && f[1].matrix[2] == 0;                                         /* 6 px down */
        ok = ok && f[2].matrix[0] == 0 && f[2].matrix[1] == 1 && f[2].matrix[3] == -4 && f[2].matrix[4] == 0;  /* 90 deg x2 in px */
        ok = ok && f[3].matrix[2] == 10.0 / 256 && f[3].matrix[5] == 20.0 / 128 && f[3].texture_index == 1 && f[3].duration == 0.1;
        mt = plob_result_material(r, 2);
        ok = ok && mt.animation == PLOB_ANIM_SCROLL && mt.scroll[0] == 0 && mt.scroll[1] == 0.5;
        if (!ok) {
            printf("FAIL material.animate: the frames' matrices\n");
            failures++;
        }
    }
    plob_result_free(r);
    plob_program_free(p);
    /* outlines: a 20 px square turned a quarter round its middle (pixel to pixel u' = 50 - v, v' = u + 10), then moved */
    snprintf(src, sizeof src, "%smaterial.animate 'm', pixels: true, frames: [{ duration: 0.1, outline: [[10, 20], [30, 20], [30, 40], [10, 40]] },\n"
                              "    { duration: 0.1, outline: [[30, 20], [30, 40], [10, 40], [10, 20]] }, { duration: 0.1, outline: [[15, 25], [35, 25], [35, 45], [15, 45]] }]\n",
             head);
    p = plob_load(src, strlen(src), "t.plob");
    r = plob_run(p, PLOB_ALL_STEPS);
    mt = plob_result_material(r, 1);
    if (!plob_result_ok(r) || mt.animation != PLOB_ANIM_FRAMES || mt.nframes != 3) {
        printf("FAIL material.animate outlines: %s, %d frames\n", first_error_code(r), mt.nframes);
        failures++;
    } else {
        const plob_uv_frame *f = mt.frames;
        int ok = f[0].matrix[0] == 1 && f[0].matrix[1] == 0 && f[0].matrix[2] == 0 && f[0].matrix[3] == 0 && f[0].matrix[4] == 1 &&
                 f[0].matrix[5] == 0; /* identity */
        ok = ok && f[1].matrix[0] == 0 && f[1].matrix[1] == -0.5 && f[1].matrix[2] == 50.0 / 256 && f[1].matrix[3] == 2 &&
             f[1].matrix[4] == 0 && f[1].matrix[5] == 10.0 / 128;
        ok = ok && f[2].matrix[0] == 1 && f[2].matrix[1] == 0 && f[2].matrix[2] == 5.0 / 256 && f[2].matrix[3] == 0 &&
             f[2].matrix[4] == 1 && f[2].matrix[5] == 5.0 / 128;
        if (!ok) {
            printf("FAIL material.animate: the outlines' matrices\n");
            failures++;
        }
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* tangents (spec/output.md): along +u, perpendicular to the normal, w by the UV handedness */
static void test_tangents(void) {
    static const char *const srcs[2] = {"plob3d 0.1\nadd.cube size: 1\nuv.box\n",
                                        "plob3d 0.1\nadd.cube size: 1\nuv.box\nselect.faces normal: '-y'\nuv.scale [-1, 1]\n"};
    int pass;
    for (pass = 0; pass < 2; pass++) {
        plob_program *p = plob_load(srcs[pass], strlen(srcs[pass]), "t.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_tris t;
        int v, front = 0, bad = 0;
        plob_result_tris(r, &t);
        for (v = 0; v < t.nverts; v++) {
            const double *n = t.normals + 3 * v, *tg = t.tangents + 4 * v;
            double d = n[0] * tg[0] + n[1] * tg[1] + n[2] * tg[2], l = tg[0] * tg[0] + tg[1] * tg[1] + tg[2] * tg[2];
            if (d > 1e-12 || d < -1e-12 || l < 1 - 1e-12 || l > 1 + 1e-12 || (tg[3] != 1 && tg[3] != -1)) bad++;
            if (n[1] == -1) { /* the front: u along +x (along -x when flipped), v down */
                front++;
                if (pass == 0 && !(tg[0] == 1 && tg[3] == 1)) bad++;
                if (pass == 1 && !(tg[0] == -1 && tg[3] == -1)) bad++;
            }
        }
        if (!t.tangents || front != 4 || bad) {
            printf("FAIL tangents (pass %d): %d front vertices, %d bad\n", pass, front, bad);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
}

static void test_references(void) {
    const char *src = "plob3d 0.1\ntexture 'a', file: 'img/a.png'\ntexture 'b', file: '../shared/b.png', space: 'linear'\n"
                      "texture 'baked', size: [8, 8]\nadd.cube\n";
    plob_program *p = plob_load(src, strlen(src), "models/m.plob");
    mem_host mh;
    plob_host host;
    plob_result *r;
    const char *h1, *h2;
    char b1[17], err[256];
    memset(&mh, 0, sizeof mh);
    mh.names[0] = "img/a.png", mh.data[0] = "first image";
    mh.names[1] = "../shared/b.png", mh.data[1] = "second image";
    host = mem_host_of(&mh);
    if (plob_program_reference_count(p) != 2 || strcmp(plob_program_reference(p, 0).path, "img/a.png") ||
        plob_program_reference(p, 1).kind != PLOB_REF_IMAGE || plob_program_reference(p, 1).line != 3) {
        printf("FAIL references: %d listed\n", plob_program_reference_count(p));
        failures++;
    }
    r = plob_run_with(p, PLOB_ALL_STEPS, &host);
    if (mh.fetches != 0) { /* running needs no image */
        printf("FAIL references: the run fetched %d files\n", mh.fetches);
        failures++;
    }
    h1 = plob_result_build_hash(r, err, sizeof err);
    if (!h1 || plob_result_dependency_count(r) != 2 || strcmp(plob_result_dependency(r, 1).path, "../shared/b.png") ||
        !strstr(plob_result_dependency(r, 1).id, "models/m.plob")) {
        printf("FAIL build hash: %s\n", h1 ? "dependencies" : err);
        failures++;
    }
    snprintf(b1, sizeof b1, "%s", h1 ? h1 : "");
    plob_result_free(r);
    mh.data[1] = "second image, changed"; /* a referenced file changes: the build hash does, the result hash doesn't */
    r = plob_run_with(p, PLOB_ALL_STEPS, &host);
    h2 = plob_result_build_hash(r, err, sizeof err);
    if (!h2 || !strcmp(b1, h2)) {
        printf("FAIL build hash doesn't follow a referenced file\n");
        failures++;
    }
    plob_result_free(r);
    r = plob_run(p, PLOB_ALL_STEPS); /* no host: no build hash */
    if (plob_result_build_hash(r, err, sizeof err) != NULL || !strstr(err, "no host")) {
        printf("FAIL build hash without a host: %s\n", err);
        failures++;
    }
    if (strcmp(plob_result_texture(r, 1).space, "linear") || plob_result_texture(r, 0).key != -1) {
        printf("FAIL texture space and key\n");
        failures++;
    }
    plob_result_free(r);
    plob_program_free(p);
}

/* Warnings belong to the step that brings them, last while what they are about does, and are marked
 * once it's gone, whichever object they are in: {code, step, resolved, elements, object}. */
static void test_warnings(void) {
    static const struct {
        const char *what, *src;
        struct {
            const char *code;
            int step, transient, nelems, object;
        } d[4];
    } cases[] = {
        {"a plane on another", "add.plane size: 2\nadd.plane\n", {{"overlap", 2, 0, 2, 0}}},
        {"moved off again", "add.plane size: 2\nadd.plane\nmove z: 0.01\n", {{"overlap", 2, 1, 2, 0}}},
        {"closer than a tenth of a millimeter", "add.plane size: 2\nadd.plane at: [0, 0, 0.00005]\n", {{"overlap", 2, 0, 2, 0}}},
        {"beside it", "add.plane\nadd.plane at: [1, 0, 0]\n", {{0}}},
        {"a sliver of it", "add.plane\nadd.plane at: [0.99995, 0, 0]\n", {{0}}},
        {"facing the other way", "add.plane size: 2\nadd.plane\nflip\n", {{"overlap", 2, 1, 2, 0}}},
        {"the same triangles", "add.plane\nduplicate\n", {{0}}},
        {"a box flush in another's side", "add.cube size: 2\nadd.cube at: [0.5, 0, 0]\n", {{"overlap", 2, 0, 2, 0}}},
        {"cut, it is the same overlap", "add.plane size: 2\nadd.plane\nbisect x: 0.2\n", {{"overlap", 2, 0, 3, 0}}},
        {"another corner first, too", "add.plane size: 2\nadd.plane\nfan corner: 1\nfan corner: 2\n", {{"overlap", 2, 0, 2, 0}}},
        {"another object's", "object 'a'\nadd.plane size: 2\nobject 'b'\nadd.plane\nobject 'a'\nselect.none\n", {{"overlap", 4, 0, 1, 0}}},
        {"another object's, moved off", "object 'a'\nadd.plane size: 2\nobject 'b'\nadd.plane\nobject 'a'\nmove z: 1\n", {{"overlap", 4, 1, 1, 1}}},
        {"a bake source's", "object 'a'\nadd.plane size: 2\nobject 'b', export: false\nadd.plane\n", {{0}}},
        {"a helper's own, never drawn", "object 'a', export: false\nadd.plane size: 2\nadd.plane\n", {{0}}},
        {"boxes through each other are parts", "add.cube\nadd.cube at: [0.5, 0.5, 0.5]\n", {{0}}},
        {"a part through itself", "add.grid divisions: 3\nselect.faces near: [0.4, 0, 0]\nextrude [-0.6, 0, 0.3]\nselect.faces near: [-0.4, 0, 0]\nextrude [0.6, 0.1, 0.3]\n",
         {{"self-intersection", 5, 0, 6, 0}}},
        {"and taken away", "add.grid divisions: 3\nselect.faces near: [0.4, 0, 0]\nextrude [-0.6, 0, 0.3]\nselect.faces near: [-0.4, 0, 0]\nextrude [0.6, 0.1, 0.3]\nselect.all\ndelete\nadd.cube\n",
         {{"self-intersection", 5, 1, 6, 0}}},
        {"a fold in the first of two objects", "object 'a'\nadd.cube\ndrag [-0.5, -0.5, 0.5], [-0.5, -0.5, 1.5]\nobject 'b'\nadd.cube at: [5, 0, 0]\n", {{"non-planar", 3, 0, 1, 0}}},
        {"back at it, not told again", "object 'a'\nadd.cube\ndrag [-0.5, -0.5, 0.5], [-0.5, -0.5, 1.5]\nobject 'b'\nadd.cube at: [5, 0, 0]\nobject 'a'\nselect.none\n",
         {{"non-planar", 3, 0, 1, 0}}},
        {"a copy has it too", "object 'a'\nadd.cube\ndrag [-0.5, -0.5, 0.5], [-0.5, -0.5, 1.5]\nobject 'b', from: 'a'\nmove x: 5\n",
         {{"non-planar", 3, 0, 1, 0}, {"non-planar", 4, 1, 1, 1}, {"non-planar", 5, 0, 1, 1}}},
        {"allowed", "allow 'overlap'\nadd.plane size: 2\nadd.plane\n", {{0}}},
    };
    int i, k, n;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        char src[600];
        plob_program *p;
        plob_result *r;
        int bad;
        snprintf(src, sizeof src, "plob3d 0.1\n%s", cases[i].src);
        r = run(src, &p);
        bad = !plob_result_ok(r);
        for (k = n = 0; k < plob_result_diag_count(r); k++) {
            const plob_diag *d = plob_result_diag(r, k);
            if (d->severity != PLOB_WARNING) continue;
            if (n == 4 || !cases[i].d[n].code || strcmp(d->code, cases[i].d[n].code) != 0 || d->step != cases[i].d[n].step ||
                d->transient != cases[i].d[n].transient || d->nelems != cases[i].d[n].nelems || d->object != cases[i].d[n].object) {
                printf("  [%s] step %d, resolved %d, %d elements of object %d\n", d->code, d->step, d->transient, d->nelems, d->object);
                bad = 1;
            }
            if (n < 4) n++;
        }
        if (bad || (n < 4 && cases[i].d[n].code)) {
            printf("FAIL warnings, %s: ok %d, %d of them\n", cases[i].what, plob_result_ok(r), n);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
}

int main(void) {
    test_references();
    test_material_files();
    test_tangents();
    test_uv_set_ngon();
    test_mirror_plane();
    test_symmetrize();
    test_parts_meeting_on_plane();
    test_subdivide_edges();
    test_copy_objects();
    test_delete_uv_layers();
    test_dissolve();
    test_add_faces();
    test_each();
    test_cuts_keep_mapping();
    test_uv_shorthands();
    test_warnings();
    test_uv_snap();
    test_poke_uvs();
    test_primitive_material();
    test_marker_props();
    test_fan();
    test_material_import();
    test_flipbook_layers();
    test_material_animate();
    test_range_map();
    test_uv_layers();
    test_models_using_models();
    test_shared_references();
    expect_ok("near: picks coincident vertices", "plob3d 0.1\nadd.plane\nduplicate\nflip\nselect.verts near: [[0.5, 0.5, 0]], expect: 2\n", 8, 2);
    expect_error("paint out of range", "plob3d 0.1\nadd.plane\npaint [1.5, 0, 0]\n", "arguments", 3);
    expect_error("paint alpha out of range", "plob3d 0.1\nadd.plane\npaint [1, 0, 0], alpha: -0.1\n", "arguments", 3);
    expect_ok("connect near two corners", "plob3d 0.1\nadd.plane\nselect.none\nconnect near: [[-1, -1, 0], [1, 1, 0]]\n", 4, 2);
    expect_ok("connect: not across the hollow of an L", "plob3d 0.1\nadd.plane size: 4\nknife [[0, 2, 0], [0, 0, 0], [2, 0, 0]]\nconnect near: [[0, 2, 0], [2, 0, 0]]\n", 7, 3);
    expect_ok("connect near: the selected halves stay selected", "plob3d 0.1\nadd.plane\nadd.plane at: [5, 0, 0]\nconnect near: [[4, -1, 0], [6, 1, 0]]\ndelete\n", 4, 1);
    expect_error("connect near three points", "plob3d 0.1\nadd.plane\nconnect near: [[-1, -1, 0], [1, 1, 0], [1, -1, 0]]\n", "arguments", 3);
    expect_error("connect near one point", "plob3d 0.1\nadd.plane\nconnect near: [-1, -1, 0]\n", "arguments", 3);
    expect_error("connect near, only outside", "plob3d 0.1\nadd.plane size: 4\nknife [[0, 2, 0], [0, 0, 0], [2, 0, 0]]\nselect.faces near: [1, 1, 0]\ndelete\n"
                 "connect near: [[0, 2, 0], [2, 0, 0]]\n", "topology", 6);
    expect_error("connect, neighbours only", "plob3d 0.1\nadd.plane\nselect.verts where: v => v.y < 0, expect: 2\nconnect\n", "topology", 4);
    expect_error("connect, three corners", "plob3d 0.1\nadd.plane\nselect.verts where: v => v.y < 0 or v.x < 0, expect: 3\nconnect\n", "topology", 4);
    expect_ok("connect", "plob3d 0.1\nadd.circle segments: 6, fill: 'ngon'\nselect.verts where: v => abs(v.y) < 0.01, expect: 2\nconnect\n", 6, 2);
    expect_ok("split", "plob3d 0.1\nadd.grid divisions: 2\nselect.faces where: f => f.x > 0, expect: 2\nsplit\n", 12, 4);
    expect_error("split, nothing selected", "plob3d 0.1\nadd.plane\nselect.none\nsplit\n", "selection", 4);
    {
        const char *fb = "plob3d 0.1\ntexture 't', size: [64, 64]\nmaterial.define 'm', texture: 't'\nadd.plane\nmaterial 'm'\n"
                         "uv.set at: [[-0.5, -0.5, 0], [0.5, -0.5, 0], [0.5, 0.5, 0], [-0.5, 0.5, 0]], pixels: [[0, 8], [8, 8], [8, 0], [0, 0]]\n";
        char src[1024];
        snprintf(src, sizeof src, "%suv.flipbook 'f', pixels: [[[0, 0], [8, 0], [8, 8], [0, 8]], [[1, 0], [9, 0], [9, 8], [1, 8]]]\n", fb);
        expect_ok("uv.flipbook", src, 4, 1);
        snprintf(src, sizeof src, "%suv.flipbook 'f', pixels: [[[0, 0], [8, 0], [8, 8], [0, 8]], [[1, 0], [9, 0], [9, 8]]]\n", fb);
        expect_error("uv.flipbook, outlines of different sizes", src, "arguments", 7);
        snprintf(src, sizeof src, "%suv.flipbook 'f', pixels: [[[0, 0], [8, 0], [8, 8], [0, 9]], [[1, 0], [9, 0], [9, 8], [1, 8]]]\n", fb);
        expect_error("uv.flipbook, a corner not in the first outline", src, "arguments", 7);
        snprintf(src, sizeof src, "%suv.flipbook 'f', pixels: [[[0, 0], [8, 0], [8, 8], [0, 8]]]\n", fb);
        expect_error("uv.flipbook, one frame", src, "arguments", 7);
        snprintf(src, sizeof src, "%suv.layer 'f1'\nuv.flipbook 'f', pixels: [[[0, 0], [8, 0], [8, 8], [0, 8]], [[1, 0], [9, 0], [9, 8], [1, 8]]]\n", fb);
        expect_error("uv.flipbook into the layer it reads", src, "arguments", 8);
        expect_error("uv.flipbook, no UVs", "plob3d 0.1\ntexture 't', size: [64, 64]\nmaterial.define 'm', texture: 't'\nadd.plane\n"
                     "material 'm'\nuv.flipbook 'f', pixels: [[[0, 0]], [[1, 1]]]\n", "arguments", 6);
    }
    expect_ok("rotateEdge", "plob3d 0.1\nadd.grid divisions: 2\nselect.edges near: [[0, 0.25, 0]], expect: 1\nrotateEdge\n", 9, 4);
    expect_error("rotateEdge, nothing selected", "plob3d 0.1\nadd.plane\nselect.none\nrotateEdge\n", "selection", 4);
    expect_error("rotateEdge, a border edge", "plob3d 0.1\nadd.plane\nselect.edges near: [[0, 0.5, 0]], expect: 1\nrotateEdge\n",
                 "topology", 4);
    expect_error("rotateEdge onto an edge", "plob3d 0.1\nadd.cone segments: 3\nselect.edges where: e => e.a.z > 0 or e.b.z > 0\nrotateEdge\n",
                 "topology", 4);
    expect_error("absolute path", "plob3d 0.1\ntexture 't', file: '/tmp/t.png'\n", "path", 2);
    expect_error("backslash in a path", "plob3d 0.1\ntexture 't', file: 'a\\\\t.png'\n", "path", 2);
    expect_error("'#' in a path", "plob3d 0.1\ntexture 't', file: 'a#b.png'\n", "path", 2);
    expect_error("empty path segment", "plob3d 0.1\ntexture 't', file: 'a//t.png'\n", "path", 2);
    expect_error("'.' path segment", "plob3d 0.1\ntexture 't', file: './t.png'\n", "path", 2);
    expect_error("path from an expression", "plob3d 0.1\nlet f = 't.png'\ntexture 't', file: f\n", "path", 3);
    expect_error("key on a baked texture", "plob3d 0.1\ntexture 't', size: [4, 4], key: 0\n", "arguments", 2);
    {
        const char *src = "plob3d 0.1\nadd.cub\n";
        plob_program *p = plob_load(src, strlen(src), "named.plob");
        if (!plob_program_diag_count(p) || !plob_program_diag(p, 0)->file || strcmp(plob_program_diag(p, 0)->file, "named.plob")) {
            printf("FAIL diagnostics name their file\n");
            failures++;
        }
        plob_program_free(p);
    }
    /* version line */
    expect_error("no version", "add.cube\n", "version", 1);
    expect_error("unknown version", "plob3d 9.9\nadd.cube\n", "version", 1);
    expect_ok("version after comments", "# a cube\n\nplob3d 0.1\nadd.cube\n", 8, 6);

    /* syntax */
    expect_error("unknown op", "plob3d 0.1\nadd.cub\n", "syntax", 2);
    expect_error("loop keyword", "plob3d 0.1\nfor i in x\n", "syntax", 2);
    expect_error("if keyword", "plob3d 0.1\nif x\n", "syntax", 2);
    expect_error("trailing dot number", "plob3d 0.1\nadd.cube size: 1.\n", "syntax", 2);
    expect_error("leading dot number", "plob3d 0.1\nadd.cube size: .5\n", "syntax", 2);
    expect_error("too many digits", "plob3d 0.1\nadd.cube size: 0.1234567890123456\n", "syntax", 2);
    expect_error("exponent range", "plob3d 0.1\nadd.cube size: 1e-30\n", "syntax", 2);
    expect_error("unterminated string", "plob3d 0.1\nmaterial 'wood\n", "syntax", 2);
    expect_error("assignment in comparison", "plob3d 0.1\nadd.cube\nselect.faces where: f => f.z = 0\n", "syntax", 3);
    expect_error("chained comparison", "plob3d 0.1\nlet a = 1 < 2 < 3\nadd.cube\n", "syntax", 2);
    expect_error("positional after named", "plob3d 0.1\nadd.cube\nscale pivot: 'origin', 2\n", "syntax", 3);
    expect_error("let without =", "plob3d 0.1\nlet a: 3\n", "syntax", 2);
    expect_ok("continuation lines", "plob3d 0.1\nadd.cube size: [1,\n  2,\n  3],\n  at: [0, 0, 1]\nselect.faces where: f => f.z > 0 and\n  f.x > -1\n", 8, 6);
    expect_ok("and as option name", "plob3d 0.1\nadd.cube\nselect.faces '+z'\nselect.faces where: f => f.x > -1, and: true, expect: 1\n", 8, 6);

    /* binding and types */
    expect_error("unknown option", "plob3d 0.1\nadd.cube sise: 1\n", "unknown-option", 2);
    expect_error("missing required", "plob3d 0.1\nadd.cube\narray offset: [1, 0, 0]\n", "missing-option", 3);
    expect_error("uv.move by neither", "plob3d 0.1\nadd.plane\nuv.planar\nuv.move where: p => p.x > 0\n", "arguments", 4);
    expect_error("uv.move by pixels of nothing", "plob3d 0.1\nadd.plane\nuv.planar\nuv.move pixels: [1, 0]\n", "arguments", 4);
    expect_error("uv.fit near another number of points", "plob3d 0.1\ntexture 't', size: [8, 8]\nmaterial.define 'm', texture: 't'\nadd.cube material: 'm'\n"
                 "uv.fit near: [[0, 0, 1]], pixels: [[0, 0, 4, 4], [4, 0, 8, 4]]\n", "arguments", 5);
    expect_error("rotate by both", "plob3d 0.1\nadd.cube\nrotate 'z', 90, x: 10\n", "arguments", 3);
    expect_error("rotate without its degrees", "plob3d 0.1\nadd.cube\nrotate 'z'\n", "arguments", 3);
    expect_error("faces facing nowhere", "plob3d 0.1\nadd.cube\nselect.faces ['-z', 'up']\n", "type", 3);
    expect_error("wrong type", "plob3d 0.1\nadd.cube size: 'big'\n", "type", 2);
    expect_error("bad enum", "plob3d 0.1\nadd.cube\nextrude 1, mode: 'sideways'\n", "type", 3);
    expect_error("not an integer", "plob3d 0.1\nadd.cylinder segments: 3.5\n", "type", 2);
    expect_error("too many positional", "plob3d 0.1\nadd.cube 1\n", "arguments", 2);
    expect_error("option twice", "plob3d 0.1\nadd.cube size: 1, size: 2\n", "syntax", 2);
    expect_error("redefined", "plob3d 0.1\nlet a = 1\nlet a = 2\n", "redefined", 3);
    expect_error("builtin name", "plob3d 0.1\nlet sqrt = 1\n", "reserved", 2);
    expect_error("unknown name", "plob3d 0.1\nadd.cube size: W\n", "unknown-name", 2);
    expect_error("radian trig", "plob3d 0.1\nlet a = sin(1)\n", "unknown-name", 2);
    expect_error("let sees only above", "plob3d 0.1\nlet a = b\nlet b = 1\n", "unknown-name", 2);
    expect_error("division by zero", "plob3d 0.1\nlet a = 1 / 0\n", "domain", 2);
    expect_error("sqrt negative", "plob3d 0.1\nlet a = sqrt(-1)\n", "domain", 2);
    expect_error("list length mismatch", "plob3d 0.1\nlet a = [1, 2] + [1, 2, 3]\n", "type", 2);
    expect_error("record field", "plob3d 0.1\nlet r = { a: 1 }\nlet b = r.c\n", "type", 3);
    expect_ok("vector math", "plob3d 0.1\nlet P = [1, 2, 3] * 2 - [1, 1, 1] / 2\nadd.cube at: P + [0, 0, P.z]\n", 8, 6);

    /* run-time errors */
    expect_error("predicate type", "plob3d 0.1\nadd.cube\nselect.faces where: f => f.z\n", "type", 3);
    expect_error("predicate field", "plob3d 0.1\nadd.cube\nselect.faces where: f => f.height > 0\n", "type", 3);
    expect_error("expect count", "plob3d 0.1\nadd.cube\nselect.faces '+z', expect: 2\n", "expect", 3);
    expect_error("empty selection", "plob3d 0.1\nadd.cube\nselect.faces where: f => f.z > 5\n", "empty-selection", 3);
    expect_error("unknown tag", "plob3d 0.1\nadd.cube\nselect.tagged 'nope'\n", "unknown-tag", 3);
    /* select.last after steps that make nothing */
    expect_ok("select.last after a transform", "plob3d 0.1\nadd.plane\nextrude 1\nscale 0.5\nselect.last 'sides', expect: 4\npaint 0.5\nuv.box\nselect.last 'sides', expect: 4\n", 8, 5);
    expect_error("select.last after a cut", "plob3d 0.1\nadd.plane\nextrude 1\nknife [[-0.5, 0, 1], [0.5, 0, 1]]\nselect.last 'sides'\n", "unknown-group", 5);
    /* collapse: along the selected edges, not the ones between them */
    expect_ok("collapse two edges of a face", "plob3d 0.1\nadd.cube size: 2\nselect.edges axis: 'x', where: e => e.z > 0, expect: 2\ncollapse\nselect.verts near: [[0, -1, 1], [0, 1, 1]], expect: 2\n", 6, 5);
    expect_ok("collapse the vertices of a face", "plob3d 0.1\nadd.cube size: 2\nselect.verts where: v => v.z > 0, expect: 4\ncollapse\n", 5, 5);
    expect_ok("collapse a face", "plob3d 0.1\nadd.cube size: 2\nselect.faces '+z', expect: 1\ncollapse\n", 5, 5);
    /* knife: lines from point to point */
    expect_ok("knife across a quad", "plob3d 0.1\nadd.plane size: 2\nknife [[-1, 0, 0], [1, 0.5, 0]]\nexpect maxTris: 4\n", 6, 2);
    expect_ok("knife along the diagonal", "plob3d 0.1\nadd.plane size: 2\nknife [[-1, -1, 0], [1, 1, 0]]\n", 4, 2);
    expect_ok("knife through a point inside", "plob3d 0.1\nadd.plane size: 2\nknife [[-1, 0, 0], [0, 0.5, 0], [1, 0, 0]]\n", 7, 2);
    expect_ok("knife: out of a corner and back into its neighbour", "plob3d 0.1\nadd.plane size: 2\nknife [[-1, -1, 0], [0, 0, 0], [1, -1, 0]]\n", 5, 2);
    expect_ok("knife: a line from a point of the one before", "plob3d 0.1\nadd.plane size: 2\nknife [[-1, 0, 0], [0, 0.5, 0], [1, 0, 0]]\nknife [[0, 0.5, 0], [0, 1, 0]]\n", 8, 3);
    expect_ok("knife straight across a grid", "plob3d 0.1\nadd.grid size: 3, divisions: 3\nknife [[-1.5, -1, 0], [1.5, 1, 0]]\n", 22, 14);
    expect_ok("knife across a grid through a corner", "plob3d 0.1\nadd.grid size: 2, divisions: 2\nknife [[-1, -1, 0], [1, 1, 0]]\n", 9, 6);
    expect_ok("knife round a cube's corner", "plob3d 0.1\nadd.cube size: 2\nknife [[0, -1, 1], [1, -1, 0], [1, 0, 1], [0, -1, 1]]\n", 11, 9);
    expect_ok("knife: on from a wall to the roof laid on it", "plob3d 0.1\nadd.plane size: 2\nadd.plane size: 2, at: [0, 1, 1], rotate: [90, 0, 0]\nknife [[0, -1, 0], [0, 1, 0], [0, 1, 2]]\n", 12, 4);
    expect_ok("knife: both of two faces in one place", "plob3d 0.1\nadd.plane size: 2\nadd.plane size: 2\nflip\nknife [[-1, 0, 0], [0, 0.5, 0], [1, 0, 0]]\n", 14, 4);
    expect_ok("knife: not across the hollow of an L", "plob3d 0.1\nadd.plane size: 4\nknife [[0, 2, 0], [0, 0, 0], [2, 0, 0]]\nknife [[0, 2, 0], [2, 0, 0]]\n", 7, 3);
    expect_ok("knife: through a corner on the way", "plob3d 0.1\nadd.plane size: 4\nknife [[0, 2, 0], [0, 0, 0], [2, 0, 0]]\nknife [[-2, -2, 0], [2, 2, 0]]\n", 7, 4);
    expect_ok("knife: only the selected faces", "plob3d 0.1\nadd.plane size: 2\nadd.plane size: 2\nknife [[-1, 0, 0], [1, 0, 0]], selected: true\n", 10, 3);
    expect_ok("knife: the selected faces stay selected", "plob3d 0.1\nadd.plane size: 2\nadd.plane size: 2\nknife [[-1, 0, 0], [1, 0, 0]], selected: true\n"
              "knife [[0, 0, 0], [0, 1, 0]], selected: true\ndelete\n", 4, 1);
    expect_ok("knife: an outline inside a face, in two lines", "plob3d 0.1\nadd.plane size: 4\nknife [[-2, -2, 0], [-1, -1, 0], [1, -1, 0], [1, 1, 0], [2, 2, 0]]\n"
              "knife [[1, 1, 0], [-1, 1, 0], [-1, -1, 0]]\n", 8, 3);
    expect_ok("knife: lines that cross", "plob3d 0.1\nadd.plane size: 6\nknife [[-3, 0, 0], [0, 1, 0], [3, 0, 0]]\nknife [[-3, 1, 0], [0, 0, 0], [3, 1, 0]]\n", 12, 5);
    expect_ok("knife: an outline over a line", "plob3d 0.1\nadd.plane size: 6\nknife [[-3, 0, 0], [3, 0.5, 0]]\nknife [[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0], [-1, -1, 0]]\n", 12, 4);
    expect_ok("knife: an outline that starts on a line", "plob3d 0.1\nadd.plane size: 6\nknife [[-3, 0, 0], [3, 0, 0]]\nknife [[-1, -1, 0], [1, 0, 0], [-1, 1, 0], [-1, -1, 0]]\n", 10, 4);
    expect_ok("knife: a line from another's middle", "plob3d 0.1\nadd.plane size: 6\nknife [[-3, 0, 0], [-1, 1, 0], [1, 1, 0], [3, 0, 0]]\nknife [[0, 1, 0], [0.5, 2, 0], [0, 3, 0]]\n", 11, 3);
    expect_ok("knife: a line across itself, over a grid", "plob3d 0.1\nadd.grid size: 6, divisions: 2\nknife [[-3, -1, 0], [1, 1, 0], [1, -1, 0], [-3, 1, 0]]\n", 17, 10);
    expect_ok("knife: out of a hollow face and in again", "plob3d 0.1\nadd.plane size: 6\nknife [[-1, -3, 0], [0, 1, 0], [1, -3, 0]]\nknife [[-3, 0, 0], [-2, -1, 0], [2, -1, 0], [3, 0, 0]]\n", 13, 5);
    expect_error("knife: a list of lines", "plob3d 0.1\nadd.plane size: 2\nknife [[[-1, 0, 0], [1, 0, 0]], [[0, -1, 0], [0, 1, 0]]]\n", "type", 3);
    expect_error("knife: a line that crosses itself inside a face", "plob3d 0.1\nadd.plane size: 6\nknife [[-3, 0, 0], [1, 0, 0], [1, 2, 0], [-1, 2, 0], [-1, -3, 0]]\n", "topology", 3);
    expect_error("knife: a line that turns back", "plob3d 0.1\nadd.plane size: 6\nknife [[-3, 0, 0], [1, 0, 0], [0, 0, 0], [0, 3, 0]]\n", "topology", 3);
    expect_error("knife: out of a corner and back to it", "plob3d 0.1\nadd.plane size: 4\nknife [[-2, -2, 0], [1, -1, 0], [1, 1, 0], [-2, -2, 0]]\n", "topology", 3);
    expect_error("knife: an outline by itself", "plob3d 0.1\nadd.plane size: 4\nknife [[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, -1, 0]]\n", "topology", 3);
    expect_error("knife: a line from inside a face", "plob3d 0.1\nadd.plane size: 2\nknife [[0, 0, 0], [1, 0, 0]]\n", "topology", 3);
    expect_error("knife: a line that ends inside", "plob3d 0.1\nadd.plane size: 2\nknife [[-1, 0, 0], [0, 0, 0]]\n", "topology", 3);
    expect_error("knife off the faces", "plob3d 0.1\nadd.cube size: 2\nknife [[-1, -1, -1], [1, 1, 1]]\n", "topology", 3);
    expect_error("knife: a line of one point", "plob3d 0.1\nadd.plane size: 2\nknife [[-1, 0, 0]]\n", "type", 3);
    expect_error("unknown tag in a list", "plob3d 0.1\nadd.cube tag: 'a'\nselect.tagged ['a', 'nope']\n", "unknown-tag", 3);
    expect_error("an empty list of tags", "plob3d 0.1\nadd.cube tag: 'a'\nselect.tagged []\n", "empty-selection", 3);
    expect_error("a list with something else than tags", "plob3d 0.1\nadd.cube tag: 'a'\nselect.tagged ['a', 2]\n", "type", 3);
    expect_error("nothing selected", "plob3d 0.1\nadd.cube\nselect.none\nextrude 1\n", "selection", 4);
    expect_error("closed extrude", "plob3d 0.1\nadd.cube\nextrude 1\n", "topology", 3);
    expect_error("select.last unknown", "plob3d 0.1\nadd.cube\nselect.last 'sides'\n", "unknown-group", 3);
    expect_error("loopCut no crossing", "plob3d 0.1\nadd.cube\nloopCut x: 2\n", "topology", 3);
    expect_error("bridge counts", "plob3d 0.1\nadd.circle segments: 6\nadd.circle segments: 8, at: [0, 0, 1]\nselect.all 'edge'\nbridge\n", "topology", 5);
    expect_error("degenerate result", "plob3d 0.1\nadd.cube\nselect.faces '+z'\nscale [0, 1, 1]\n", "zero-area", 4);
    expect_error("flipped neighbour", "plob3d 0.1\nadd.cube\nselect.faces '+z'\nflip\n", "flipped", 4);
    expect_error("marker twice", "plob3d 0.1\nmarker 'a', at: [0, 0, 0]\nmarker 'a', at: [1, 0, 0]\n", "redefined", 3);

    /* warnings */
    expect_warning("open model with expect closed", "plob3d 0.1\nexpect closed: true\nadd.plane\n", "boundary");
    expect_warning("near: a vertex that isn't selected", "plob3d 0.1\nadd.cube size: 2\nselect.verts where: v => v.z > 0\nmove z: 1, near: [1, 1, -1]\n",
                   "near-unselected");
    expect_warning("near: a face that isn't selected", "plob3d 0.1\nadd.cube size: 2\nselect.faces '+z'\npaint 0.5, near: [0, 0, -1]\n", "near-unselected");
    expect_no_warning("near: a selected vertex", "plob3d 0.1\nadd.cube size: 2\nselect.verts where: v => v.z > 0\nmove z: 1, near: [1, 1, 1]\n",
                      "near-unselected");
    expect_no_warning("near: a vertex roughly there", "plob3d 0.1\nadd.cube size: 2\nselect.verts where: v => v.z > 0\nmove z: 1, near: [1, 1, -0.9]\n",
                      "near-unselected");
    expect_warning("budget", "plob3d 0.1\nexpect maxTris: 4\nadd.cube\n", "budget");
    expect_warning("loose edges", "plob3d 0.1\nadd.circle\n", "wire");
    expect_warning("inverted", "plob3d 0.1\nadd.cube\nflip\n", "inverted");

    /* steps and partial runs */
    {
        const char *src = "plob3d 0.1\nlet a = 1\nadd.cube size: a\nselect.faces '+z'\nextrude 0.5\n";
        plob_program *p = plob_load(src, strlen(src), "steps.plob");
        plob_result *r2 = plob_run(p, 1), *r3 = plob_run(p, PLOB_ALL_STEPS);
        plob_mesh m;
        plob_step_info si = plob_program_step(p, 3);
        if (plob_program_step_count(p) != 3 || strcmp(si.op, "extrude") != 0 || si.line != 5) {
            printf("FAIL step info\n");
            failures++;
        }
        plob_result_mesh(r2, &m);
        if (m.nverts != 8 || plob_result_steps_run(r2) != 1) {
            printf("FAIL partial run\n");
            failures++;
        }
        plob_result_mesh(r3, &m);
        if (m.nverts != 12 || m.nfaces != 10) {
            printf("FAIL full run\n");
            failures++;
        }
        plob_result_free(r2);
        plob_result_free(r3);
        plob_program_free(p);
    }

    /* exactness: loop cuts land exactly on their planes; 90 degree rotations are exact */
    {
        const char *src = "plob3d 0.1\nadd.cube size: [0.44, 0.42, 0.04]\nloopCut x: [-0.18, 0.18]\nadd.cube at: [1, 0, 0]\nrotate 'z', 90\n";
        plob_program *p = plob_load(src, strlen(src), "exact.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_mesh m;
        int i, n018 = 0, odd = 0;
        plob_result_mesh(r, &m);
        for (i = 0; i < m.nverts; i++) {
            double x = m.positions[3 * i];
            if (x == 0.18 || x == -0.18) n018++;
            if (i >= 16 && x != 0.5 && x != 1.5) odd++;
        }
        if (n018 != 8 || odd) {
            printf("FAIL exact cuts/rotation: %d on planes, %d off-grid\n", n018, odd);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }

    /* regressions found by the spec review */
    expect_ok("duplicate copies edge flags only from copied edges",
              "plob3d 0.1\nadd.cube\nmarkSharp\nselect.faces '+z'\nduplicate\nmove [0, 0, 2]\n", -1, -1);
    {
        const char *src = "plob3d 0.1\nadd.cube\nmarkSharp\nselect.faces '+z'\nduplicate\nmove [0, 0, 2]\n";
        plob_program *p = plob_load(src, strlen(src), "dup.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        int a0, b0, bogus = 0, sharp_copy = 0;
        plob_mesh m;
        plob_result_mesh(r, &m);
        for (a0 = 0; a0 < m.nverts; a0++)
            for (b0 = a0; b0 < m.nverts; b0++) {
                uint32_t fl = plob_result_edge_flags(r, a0, b0);
                if (fl && (a0 == b0 || (a0 < 8 && b0 >= 8))) bogus++;
                if (fl && a0 >= 8) sharp_copy++;
            }
        if (bogus || sharp_copy != 4) {
            printf("FAIL duplicate edge flags: %d bogus, %d copied (want 0, 4)\n", bogus, sharp_copy);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    expect_ok("bridge a free loop to a faced loop either way round",
              "plob3d 0.1\nadd.cylinder segments: 8, cap: 'none'\nadd.circle segments: 8, at: [0, 0, 1.5], spin: 10\n"
              "select.edges where: e => e.z > 0.4 and e.boundary or e.z > 1, expect: 16\nbridge\nexpect closed: false\n", -1, -1);
    {
        const char *src = "plob3d 0.1\nadd.cylinder segments: 8, cap: 'none'\nadd.circle segments: 8, at: [0, 0, 1.5], spin: 10\n"
                          "select.edges where: e => e.z > 0.4 and e.boundary or e.z > 1\nbridge\n";
        plob_program *p = plob_load(src, strlen(src), "br.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        int i, np = 0;
        for (i = 0; i < plob_result_diag_count(r); i++) np += !strcmp(plob_result_diag(r, i)->code, "non-planar");
        if (np) {
            printf("FAIL bridge twisted\n");
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        const char *src = "plob3d 0.1\nadd.cube at: [1, 0, 0]\narray count: 3, scale: [-1, 1, 1]\n";
        plob_program *p = plob_load(src, strlen(src), "arr.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        int i, inv = 0;
        for (i = 0; i < plob_result_diag_count(r); i++) inv += !strcmp(plob_result_diag(r, i)->code, "inverted");
        if (inv || !plob_result_ok(r)) {
            printf("FAIL mirrored array copies inside out\n");
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    expect_ok("bisect with many planes",
              "plob3d 0.1\nlet Z = [0.01, 0.02, 0.03, 0.04, 0.05, 0.06, 0.07, 0.08, 0.09, 0.1, 0.11, 0.12, 0.13, 0.14, 0.15, 0.16, 0.17, 0.18, 0.19, 0.2]\n"
              "add.cube\nbisect z: Z + 0, x: Z - 0.3, y: Z + 0.2, at: [0, 0, 0], normal: [1, 1, 1]\n", -1, -1);
    expect_error("array zero axis", "plob3d 0.1\nadd.cube\narray count: 2, rotate: { axis: [0, 0, 0], degrees: 60 }\n", "arguments", 3);
    expect_error("array axis not numbers", "plob3d 0.1\nadd.cube\narray count: 2, rotate: { axis: ['a', 'b', 'c'], degrees: 60 }\n", "arguments", 3);
    expect_error("array negative merge", "plob3d 0.1\nadd.cube\narray count: 2, merge: -1\n", "arguments", 3);
    expect_error("unknown material", "plob3d 0.1\nadd.cube\nselect.faces material: 'nope'\n", "unknown-material", 3);
    {
        const char *src = "plob3d 0.1\nadd.cube size: 0.7, divisions: 3\nadd.cylinder depth: 0.1, rings: 3, cap: 'fan', at: [2, 0, 0]\n";
        plob_program *p = plob_load(src, strlen(src), "lat.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_mesh m;
        int i, ok = 1;
        plob_result_mesh(r, &m);
        for (i = 0; i < m.nverts; i++) {
            double x = m.positions[3 * i], z = m.positions[3 * i + 2];
            if (i < 56 && dm_abs_t(x) > 0.3 && dm_abs_t(x) != 0.35) ok = 0;
            if (i >= 56 && dm_abs_t(z) > 0.04 && dm_abs_t(z) != 0.05) ok = 0;
        }
        if (!ok) {
            printf("FAIL lattice ends not exact\n");
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        /* edge attributes die with their edges */
        const char *src = "plob3d 0.1\nadd.grid divisions: 2\nmarkSharp\nselect.all\ndissolve\n";
        plob_program *p = plob_load(src, strlen(src), "ea.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_mesh m;
        int a0, b0, dangling = 0;
        plob_result_mesh(r, &m);
        for (a0 = 0; a0 < m.nverts; a0++)
            for (b0 = a0 + 1; b0 < m.nverts; b0++)
                if (plob_result_edge_flags(r, a0, b0)) {
                    int f, k, isedge = 0;
                    for (f = 0; f < m.nfaces; f++)
                        for (k = 0; k < m.face_size[f]; k++) {
                            int u = m.face_verts[m.face_start[f] + k], w = m.face_verts[m.face_start[f] + (k + 1) % m.face_size[f]];
                            if ((u == a0 && w == b0) || (u == b0 && w == a0)) isedge = 1;
                        }
                    dangling += !isedge;
                }
        if (dangling) {
            printf("FAIL %d edge attributes without an edge\n", dangling);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }

    /* textures and UVs */
    {
        const char *src =
            "plob3d 0.1\ntexture 'atlas', file: 'a.png', size: [256, 128]\nmaterial.define 'skin', texture: 'atlas'\n"
            "add.cube\nmaterial 'skin'\nselect.faces '+z'\nuv.fit pixels: [0, 0, 64, 128]\n";
        plob_program *p = plob_load(src, strlen(src), "fit.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_mesh m;
        int f, k, top = -1;
        double lo[2] = {9, 9}, hi[2] = {-9, -9};
        plob_result_mesh(r, &m);
        for (f = 0; f < m.nfaces; f++)
            if (m.face_selected[f]) top = f;
        {
            plob_tris t;
            int i, a;
            plob_result_tris(r, &t);
            for (i = 0; i < t.ntris; i++)
                if (t.tri_face[i] == top)
                    for (k = 0; k < 3; k++)
                        for (a = 0; a < 2; a++) {
                            double x = t.uvs[2 * t.indices[3 * i + k] + a];
                            if (x < lo[a]) lo[a] = x;
                            if (x > hi[a]) hi[a] = x;
                        }
        }
        if (!plob_result_ok(r) || top < 0 || lo[0] != 0 || lo[1] != 0 || hi[0] != 0.25 || hi[1] != 1) {
            printf("FAIL uv.fit pixels: got [%g %g %g %g]\n", lo[0], lo[1], hi[0], hi[1]);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        /* a wall facing -y: the top edge has the smaller v (v points down), u grows to the right */
        const char *src = "plob3d 0.1\nadd.plane size: [2, 1], rotate: [90, 0, 0], at: [0, 0, 0.5]\nuv.planar\n";
        plob_program *p = plob_load(src, strlen(src), "wall.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_tris t;
        int i, ok = 1;
        plob_result_tris(r, &t);
        for (i = 0; i < t.nverts; i++) {
            double x = t.positions[3 * i], z = t.positions[3 * i + 2], u = t.uvs[2 * i], v = t.uvs[2 * i + 1];
            if (u != x || v != -z) ok = 0;
        }
        if (!ok) {
            printf("FAIL uv.planar orientation on a front wall\n");
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        /* mirrored sharing survives packing: every left face has the UVs of its right twin */
        const char *src =
            "plob3d 0.1\ntexture 't', size: [128, 128]\nmaterial.define 'm', texture: 't'\n"
            "add.cube size: [1.6, 3, 1], divisions: [2, 3, 1]\nmaterial 'm'\n"
            "select.faces where: f => f.x > -0.01\nuv.unwrap\nselect.faces where: f => f.x < 0\nuv.mirror 'x'\n"
            "select.all\nuv.pack\n";
        plob_program *p = plob_load(src, strlen(src), "mir.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_mesh m;
        plob_tris t;
        int f, g, k, pairs = 0, bad = 0;
        plob_result_mesh(r, &m);
        plob_result_tris(r, &t);
        for (f = 0; f < m.nfaces; f++)
            for (g = 0; g < m.nfaces; g++) {
                /* g is f's mirror image when its vertices are f's with x negated */
                int all = m.face_size[f] == m.face_size[g], self = 1;
                for (k = 0; k < m.face_size[f] && all; k++) {
                    const double *pf = m.positions + 3 * m.face_verts[m.face_start[f] + k];
                    int j, hit = 0;
                    if (pf[0] != 0) self = 0;
                    for (j = 0; j < m.face_size[g]; j++) {
                        const double *pg = m.positions + 3 * m.face_verts[m.face_start[g] + j];
                        if (pg[0] == -pf[0] && pg[1] == pf[1] && pg[2] == pf[2]) hit = 1;
                    }
                    all = hit;
                }
                if (!all || self || f == g) continue;
                pairs++;
            }
        {
            /* via split vertices: corners at mirrored positions must carry equal UVs */
            int i, j;
            for (i = 0; i < t.nverts; i++)
                for (j = 0; j < t.nverts; j++) {
                    const double *a0 = t.positions + 3 * i, *b0 = t.positions + 3 * j;
                    if (a0[0] > 0 && b0[0] == -a0[0] && b0[1] == a0[1] && b0[2] == a0[2] &&
                        t.normals[3 * i] == -t.normals[3 * j] && t.normals[3 * i + 1] == t.normals[3 * j + 1] &&
                        t.normals[3 * i + 2] == t.normals[3 * j + 2] &&
                        (t.uvs[2 * i] != t.uvs[2 * j] || t.uvs[2 * i + 1] != t.uvs[2 * j + 1]))
                        bad++;
                }
        }
        if (!plob_result_ok(r) || pairs == 0 || bad) {
            printf("FAIL mirrored UV sharing: %d mirror pairs, %d corners differ\n", pairs, bad);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        /* uv.set: a trapezoid mapped onto a trapezoid of pixels, split by a loop cut; the cut's
         * vertices get the interpolation along the reference polygon's edges */
        const char *src =
            "plob3d 0.1\ntexture 'p', file: 'p.png', size: [256, 256]\nmaterial.define 'm', texture: 'p'\n"
            "add.plane size: [8.9, 1], rotate: [90, 0, -90], at: [-3.3, -1.55, -0.8]\nmaterial 'm'\n"
            "select.verts where: v => v.y < -5.9 and v.z < -1.2\nmove [0, 1.2, 0]\nloopCut y: -1\nselect.all\n"
            "uv.set at: [[-3.3, 2.9, -0.3], [-3.3, 2.9, -1.3], [-3.3, -4.8, -1.3], [-3.3, -6.0, -0.3]], "
            "pixels: [[19, 222], [26, 255], [110, 255], [121, 222]]\n";
        plob_program *p = plob_load(src, strlen(src), "uvset.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_tris t;
        int i, ok = plob_result_ok(r), seen = 0;
        plob_result_tris(r, &t);
        for (i = 0; i < t.nverts && ok; i++) {
            double y = t.positions[3 * i + 1], z = t.positions[3 * i + 2], px = t.uvs[2 * i] * 256, py = t.uvs[2 * i + 1] * 256;
            if (y == -1 && dm_abs_t(z + 1.3) < 1e-9) {
                seen++; /* 26 + (110 - 26) * 3.9 / 7.7 */
                if (dm_abs_t(px - (26 + 84 * (3.9 / 7.7))) > 1e-9 || py != 255) ok = 0;
            }
            if (y == -1 && dm_abs_t(z + 0.3) < 1e-9) {
                seen++; /* 19 + (121 - 19) * 3.9 / 8.9 */
                if (dm_abs_t(px - (19 + 102 * (3.9 / 8.9))) > 1e-9 || py != 222) ok = 0;
            }
            if (y > 2.8 && z < -1.2 && (px != 26 || py != 255)) ok = 0;
        }
        if (!ok || seen != 2) {
            printf("FAIL uv.set reference polygon interpolation\n");
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    expect_error("material with an undeclared texture", "plob3d 0.1\nmaterial.define 'm', texture: 'nope'\n", "unknown-texture", 2);
    expect_error("bake into a file texture",
                 "plob3d 0.1\ntexture 't', file: 'x.png', size: [8, 8]\nmaterial.define 'm', texture: 't'\nadd.cube\nmaterial 'm'\nuv.box\n"
                 "bake 't', from: 'main'\n", "arguments", 7);
    expect_error("bake from an unknown object",
                 "plob3d 0.1\ntexture 't', size: [8, 8]\nadd.cube\nuv.box\nbake 't', from: 'nope'\n", "unknown-object", 5);
    {
        /* a bake source in a textured material whose texture the bake can't apply */
        const char *head = "plob3d 0.1\ntexture 't', size: [8, 8]\ntexture 'img', file: 'img.png'\n"
                           "material.define 'm', texture: 't'\nmaterial.define 'i', texture: 'img'\nmaterial.define 'plain'\n";
        char src[1024];
        snprintf(src, sizeof src, "%sobject 'high', export: false\nadd.cube\nmaterial 'i'\nobject 'low'\nadd.cube\nuv.box\n"
                 "bake 't', from: 'high'\n", head);
        expect_warning("bake source without UVs", src, "bake-untextured");
        snprintf(src, sizeof src, "%sobject 'high', export: false\nadd.cube\nmaterial 'i'\nobject 'low'\nadd.cube\nuv.box\n"
                 "bake 't', from: 'high', map: 'ao'\n", head);
        expect_no_warning("ao bake ignores source materials", src, "bake-untextured");
        snprintf(src, sizeof src, "%sadd.cube\nmaterial 'm'\nuv.box\nobject 'high', from: 'main', export: false\n"
                 "object 'main'\nbake 't', from: 'high'\n", head);
        expect_warning("bake source copied with the target's material", src, "bake-untextured");
        snprintf(src, sizeof src, "%sadd.cube\nmaterial 'm'\nuv.box\nobject 'high', from: 'main', export: false\nselect.all\n"
                 "material 'plain'\nadd.cube at: [3, 0, 0]\nmaterial 'i'\nuv.box\nobject 'main'\nbake 't', from: 'high'\n", head);
        expect_no_warning("bake source with its own materials", src, "bake-untextured");
    }
    {
        /* symmetry: an edit of one side is mirrored onto the other; the plane's vertices stay on it */
        const char *src = "plob3d 0.1\nadd.cube size: [2, 2, 1], divisions: [2, 1, 1]\nsymmetry 'x'\n"
                          "select.verts where: v => v.x > 0.5 and v.z > 0, expect: 2\nalign x: 0.6\n"
                          "select.verts where: v => abs(v.x) < 0.01 and v.z > 0, expect: 2\nmove [0.3, 0, 0.4]\n"
                          "select.verts where: v => v.x > 0.5 and v.z < 0, expect: 2\nrotate 'y', 30\n";
        plob_program *p;
        plob_result *r = run(src, &p);
        plob_mesh m;
        int i, j, ok = plob_result_ok(r), pairs = 0;
        plob_result_mesh(r, &m);
        for (i = 0; ok && i < m.nverts; i++) {
            const double *a = m.positions + 3 * i;
            if (a[0] == 0) {
                if (a[2] > 0 && a[2] != 0.9) ok = 0; /* moved up, kept on the plane */
                continue;
            }
            for (j = 0; j < m.nverts; j++) {
                const double *b = m.positions + 3 * j;
                if (b[0] == -a[0] && b[1] == a[1] && b[2] == a[2]) break;
            }
            if (j == m.nverts) ok = 0;
            else pairs++;
        }
        if (!ok || pairs != 8) {
            printf("FAIL symmetry: the result isn't mirror-symmetric (%d mirrored vertices)\n", pairs);
            failures++;
        }
        {
            int axis = -2;
            double at = 1;
            if (!plob_result_symmetry(r, &axis, &at) || axis != 0 || at != 0) {
                printf("FAIL symmetry: plob_result_symmetry gives %d (axis %d, at %g)\n", plob_result_symmetry(r, NULL, NULL), axis, at);
                failures++;
            }
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        /* off again: an edit of one side stays on that side */
        const char *src = "plob3d 0.1\nadd.cube\nsymmetry 'x'\nsymmetry 'none'\nselect.verts where: v => v.x > 0\n"
                          "move [0.5, 0, 0]\n";
        plob_program *p;
        plob_result *r = run(src, &p);
        plob_mesh m;
        int i, left_moved = 0;
        plob_result_mesh(r, &m);
        for (i = 0; i < m.nverts; i++)
            if (m.positions[3 * i] < 0 && m.positions[3 * i] != -0.5) left_moved = 1;
        if (left_moved || plob_result_symmetry(r, NULL, NULL)) {
            printf("FAIL symmetry 'none' still mirrors\n");
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        /* mirror twins stay in their own part: box b sits on box a (coincident vertices at z 0.5,
         * a's lower-numbered); moving b's right side must move b's left side, not a's */
        const char *src = "plob3d 0.1\nadd.cube size: [2, 1, 1], tag: 'a'\nadd.cube size: [2, 1, 1], at: [0, 0, 1], tag: 'b'\n"
                          "symmetry 'x'\nselect.verts where: v => v.has('b') and v.x > 0 and v.z < 0.6, expect: 2\n"
                          "move [0.2, 0, 0]\n";
        plob_program *p;
        plob_result *r = run(src, &p);
        plob_mesh m;
        int i, a_left = 0, b_left = 0;
        plob_result_mesh(r, &m);
        for (i = 0; i < m.nverts; i++) {
            const double *q = m.positions + 3 * i;
            if (q[2] == 0.5 && q[0] == -1) a_left++;
            if (q[2] == 0.5 && q[0] == -1.2) b_left++;
        }
        if (!plob_result_ok(r) || a_left != 2 || b_left != 2) {
            printf("FAIL mirror twins across touching parts: %d of a's and %d of b's left vertices where expected\n", a_left, b_left);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        /* mirror editing maps UVs too: fitting the +x face maps the -x face, mirrored */
        const char *src = "plob3d 0.1\nadd.cube size: [2, 3, 1]\nsymmetry 'x'\nselect.faces normal: '+x', expect: 1\n"
                          "uv.fit rect: [0.1, 0.2, 0.4, 0.6]\n";
        plob_program *p;
        plob_result *r = run(src, &p);
        plob_mesh m;
        int f, k, j, checked = 0, ok = 1;
        plob_result_mesh(r, &m);
        if (!m.corner_uvs) ok = 0;
        for (f = 0; ok && f < m.nfaces; f++) { /* every corner of the -x face has the UV of its twin on the +x face */
            const double *a0 = m.positions + 3 * m.face_verts[m.face_start[f]];
            if (a0[0] != -1 || !(m.face_flags[f] & PLOB_FACE_HAS_UV)) continue;
            for (k = 0; k < m.face_size[f]; k++) {
                int v = m.face_verts[m.face_start[f] + k], g, found = 0;
                const double *pv = m.positions + 3 * v;
                for (g = 0; g < m.nfaces && !found; g++)
                    for (j = 0; j < m.face_size[g]; j++) {
                        const double *q = m.positions + 3 * m.face_verts[m.face_start[g] + j];
                        if (q[0] == 1 && q[1] == pv[1] && q[2] == pv[2] && (m.face_flags[g] & PLOB_FACE_HAS_UV) &&
                            m.corner_uvs[2 * (m.face_start[g] + j)] == m.corner_uvs[2 * (m.face_start[f] + k)] &&
                            m.corner_uvs[2 * (m.face_start[g] + j) + 1] == m.corner_uvs[2 * (m.face_start[f] + k) + 1])
                            found = 1;
                    }
                if (!found) ok = 0;
                checked++;
            }
        }
        if (!plob_result_ok(r) || !ok || checked != 4) {
            printf("FAIL symmetry maps UVs: %d corners of the -x face checked, ok %d\n", checked, ok);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        /* mirror editing assigns materials too: the +x face's goes on the -x face; off, it doesn't */
        const char *src = "plob3d 0.1\nadd.cube\nsymmetry 'x'\nselect.faces normal: '+x', expect: 1\nmaterial 'side'\n"
                          "symmetry 'none'\nselect.faces normal: '+y', expect: 1\nmaterial 'back'\n";
        plob_program *p;
        plob_result *r = run(src, &p);
        plob_mesh m;
        int f, side = 0, back = 0;
        plob_result_mesh(r, &m);
        for (f = 0; f < m.nfaces; f++) {
            const char *name = m.face_material[f] >= 0 ? m.materials[m.face_material[f]] : "";
            side += strcmp(name, "side") == 0;
            back += strcmp(name, "back") == 0;
        }
        if (!plob_result_ok(r) || side != 2 || back != 1) {
            printf("FAIL symmetry assigns materials: %d faces 'side' (want 2), %d 'back' (want 1)\n", side, back);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    {
        /* and shading and edge marks: smoothing the +x face smooths the -x face; a seam on an edge
         * of the +x face marks its mirror edge */
        const char *src = "plob3d 0.1\nadd.cube\nsymmetry 'x'\nselect.faces normal: '+x', expect: 1\nsmooth\n"
                          "select.edges where: e => e.a.x > 0.4 and e.b.x > 0.4 and e.a.z > 0.4 and e.b.z > 0.4, expect: 1\n"
                          "markSeam true\n";
        plob_program *p;
        plob_result *r = run(src, &p);
        plob_mesh m;
        int f, k, smooth = 0, seams = 0, seam_left = 0;
        plob_result_mesh(r, &m);
        for (f = 0; f < m.nfaces; f++) {
            smooth += (m.face_flags[f] & PLOB_FACE_SMOOTH) != 0;
            for (k = 0; k < m.face_size[f]; k++) { /* each edge is seen from its two faces */
                int a0 = m.face_verts[m.face_start[f] + k], b0 = m.face_verts[m.face_start[f] + (k + 1) % m.face_size[f]];
                if (plob_result_edge_flags(r, a0, b0) & PLOB_EDGE_SEAM) {
                    seams++;
                    if (m.positions[3 * a0] < 0 && m.positions[3 * b0] < 0) seam_left++;
                }
            }
        }
        if (!plob_result_ok(r) || smooth != 2 || seams != 4 || seam_left != 2) {
            printf("FAIL symmetry shades and marks: %d smooth faces (want 2), %d seam sides (want 4), %d on the left (want 2)\n",
                   smooth, seams, seam_left);
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    expect_warning("symmetric UV mapping on an asymmetric mesh",
                   "plob3d 0.1\nadd.cube at: [0.3, 0, 0]\nsymmetry 'x'\nselect.faces normal: '+x'\nuv.planar\n", "asymmetric");
    expect_warning("symmetry on an asymmetric mesh",
                   "plob3d 0.1\nadd.cube at: [0.3, 0, 0]\nsymmetry 'x'\nselect.verts where: v => v.x > 0.5\nmove [0.1, 0, 0]\n",
                   "asymmetric");
    expect_no_warning("symmetry on a symmetric mesh",
                      "plob3d 0.1\nadd.cube\nsymmetry 'x'\nselect.verts where: v => v.x > 0\nmove [0.1, 0, 0]\n", "asymmetric");
    expect_error("mirroring scale with symmetry",
                 "plob3d 0.1\nadd.cube\nsymmetry 'x'\nselect.verts where: v => v.x > 0\nscale [-1, 1, 1]\n", "arguments", 5);
    expect_error("uv.mirror without a twin", "plob3d 0.1\nadd.cube at: [1, 0, 0]\nuv.box\nuv.mirror 'x'\n", "topology", 4);
    {
        const char *src = "plob3d 0.1\nadd.cube\nobject 'b'\nadd.cylinder at: [3, 0, 0]\nobject 'empty'\nobject 'c', from: 'b', export: false\n";
        plob_program *p = plob_load(src, strlen(src), "objs.plob");
        plob_result *r = plob_run(p, PLOB_ALL_STEPS);
        plob_mesh m;
        if (plob_result_object_count(r) != 3 || strcmp(plob_result_object(r, 2).name, "c") || plob_result_object(r, 2).exported ||
            plob_result_current_object(r) != 2) {
            printf("FAIL objects: %d objects\n", plob_result_object_count(r));
            failures++;
        }
        plob_result_object_mesh(r, 0, &m);
        if (m.nverts != 8) {
            printf("FAIL object mesh\n");
            failures++;
        }
        plob_result_free(r);
        plob_program_free(p);
    }

    /* the vocabulary is introspectable */
    if (plob_op_count() < 60 || strcmp(plob_op(0).name, "expect") != 0) {
        printf("FAIL op table\n");
        failures++;
    }

    printf("test_lang: %s (%d failure%s)\n", failures ? "FAILED" : "ok", failures, failures == 1 ? "" : "s");
    return failures != 0;
}
