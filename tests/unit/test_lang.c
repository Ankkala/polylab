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

int main(void) {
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

    /* the vocabulary is introspectable */
    if (plob_op_count() < 60 || strcmp(plob_op(0).name, "expect") != 0) {
        printf("FAIL op table\n");
        failures++;
    }

    printf("test_lang: %s (%d failure%s)\n", failures ? "FAILED" : "ok", failures, failures == 1 ? "" : "s");
    return failures != 0;
}
