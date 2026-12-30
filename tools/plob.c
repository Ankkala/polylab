/* plob: command-line tools for PLOB3D files, made for agents and people.
 *
 *   plob check FILE...          run, print diagnostics and a summary (exit 1 on errors)
 *   plob render FILE [opts]     PNG contact sheet with the selection highlighted
 *   plob steps FILE             one line per step: what it changed
 *   plob unused FILE...         the steps the model would be the same without (tools/unused.c)
 *   plob hash FILE...           canonical result hash (conformance)
 *   plob deps FILE...           the files a model uses, their hashes, and the build hash
 *   plob dump FILE              canonical text dump of the result
 *   plob export FILE -o OUT     .obj or .glb, with textures
 *   plob uv FILE [opts]         UV layout sheet: textures, face UVs, pixel rulers
 *   plob bake FILE [opts]       compute the file's bakes into out/bake/ (tools/paths.c)
 *   plob mat check|export|hash|render  material files (.plobmat): diagnostics, channel maps, hashes,
 *                               a contact sheet (tools/matview.c)
 *   plob ops [NAME]             the operations and their options
 *   plob watch FILE [opts]      re-render whenever the file changes
 */
#include "plob3d.h"
#include "plob_tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ files */

char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (char *)malloc((size_t)n + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        return NULL;
    }
    buf[n] = 0;
    fclose(f);
    *len = (size_t)n;
    return buf;
}

plob_program *load_program(const char *path) {
    size_t len;
    char *src = read_file(path, &len);
    plob_program *p;
    if (!src) {
        fprintf(stderr, "plob: can't read %s\n", path);
        return NULL;
    }
    p = plob_load(src, len, path);
    free(src);
    return p;
}

/* ------------------------------------------------------------------ diagnostics */

static void print_json_string(FILE *o, const char *s) {
    fputc('"', o);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fprintf(o, "\\%c", *s);
        else if (*s == '\n') fputs("\\n", o);
        else if ((unsigned char)*s < 32) fprintf(o, "\\u%04x", *s);
        else fputc(*s, o);
    }
    fputc('"', o);
}

void print_diag(FILE *o, const char *file, const plob_diag *d, const plob_program *p) {
    if (d->line) fprintf(o, "%s:%d:%d: ", file, d->line, d->col);
    else fprintf(o, "%s: ", file);
    fprintf(o, "%s [%s] %s", plob_severity_name(d->severity), d->code, d->message);
    if (d->step) {
        plob_step_info si = plob_program_step(p, d->step);
        fprintf(o, " (step %d, %s)", d->step, si.op ? si.op : "?");
    }
    if (d->transient) fprintf(o, " (resolved later)");
    if (d->has_at) fprintf(o, " near [%.4g, %.4g, %.4g]", d->at[0], d->at[1], d->at[2]);
    fputc('\n', o);
}

static int count_tris(const plob_mesh *m) {
    int i, t = 0;
    for (i = 0; i < m->nfaces; i++) t += m->face_size[i] - 2;
    return t;
}

/* A property's value as the language writes it. */
static void print_value(FILE *o, const plob_value *v) {
    int i;
    switch (v->kind) {
    case PLOB_VALUE_NUMBER: fprintf(o, "%.6g", v->number); break;
    case PLOB_VALUE_BOOL: fprintf(o, "%s", v->number != 0 ? "true" : "false"); break;
    case PLOB_VALUE_STRING: fprintf(o, "'%s'", v->string); break;
    default:
        fprintf(o, v->keys ? "{ " : "[");
        for (i = 0; i < v->count; i++) {
            if (i) fprintf(o, ", ");
            if (v->keys) fprintf(o, "%s: ", v->keys[i]);
            print_value(o, &v->items[i]);
        }
        fprintf(o, v->keys ? " }" : "]");
    }
}

static void summary(FILE *o, plob_result *r, const plob_program *p) {
    plob_mesh m;
    int i;
    plob_result_mesh(r, &m);
    fprintf(o, "steps %d/%d, %d vertices, %d faces, %d triangles", plob_result_steps_run(r), plob_program_step_count(p),
            m.nverts, m.nfaces, count_tris(&m));
    if (m.nloose) fprintf(o, ", %d loose edges", m.nloose);
    fprintf(o, "\n");
    if (m.nmaterials > 1) {
        fprintf(o, "materials:");
        for (i = 0; i < m.nmaterials; i++) {
            int k, n = 0;
            for (k = 0; k < m.nfaces; k++) n += m.face_material[k] == i;
            if (n) fprintf(o, " %s (%d)", m.materials[i], n);
        }
        fprintf(o, "\n");
    }
    if (plob_result_tag_count(r)) {
        fprintf(o, "tags:");
        for (i = 0; i < plob_result_tag_count(r); i++) {
            int k, n = 0;
            for (k = 0; k < m.nfaces; k++) n += plob_result_face_has_tag(r, k, i);
            fprintf(o, " %s (%d)", plob_result_tag_name(r, i), n);
        }
        fprintf(o, "\n");
    }
    for (i = 0; i < plob_result_object_count(r); i++) { /* placed models */
        plob_object ob = plob_result_object(r, i);
        plob_instance in;
        if (ob.kind != PLOB_OBJECT_INSTANCE) continue;
        in = plob_result_instance(r, i);
        fprintf(o, "instance %s of %s at [%.4g, %.4g, %.4g]%s\n", ob.name, in.path, ob.transform[3], ob.transform[7], ob.transform[11],
                ob.mirrored ? " (mirrored)" : "");
    }
    for (i = 0; i < plob_result_marker_count(r); i++) {
        plob_marker mk = plob_result_marker(r, i);
        if (plob_result_object_count(r) > 1 && mk.object >= 0)
            fprintf(o, "marker %s (%s) at [%.4g, %.4g, %.4g]", mk.name, plob_result_object(r, mk.object).name, mk.at[0], mk.at[1], mk.at[2]);
        else fprintf(o, "marker %s at [%.4g, %.4g, %.4g]", mk.name, mk.at[0], mk.at[1], mk.at[2]);
        if (mk.props) {
            fprintf(o, " ");
            print_value(o, mk.props);
        }
        fprintf(o, "\n");
    }
}

/* What is wrong with the finished model: a warning that a later step resolved isn't, and is listed
 * only when asked for (--resolved). */
static int cmd_check(int argc, char **argv) {
    int i, json = 0, resolved = 0, bad = 0, nfiles = 0;
    for (i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--json")) json = 1;
        if (!strcmp(argv[i], "--resolved")) resolved = 1;
    }
    if (json) printf("[");
    for (i = 0; i < argc; i++) {
        plob_program *p;
        plob_result *r;
        int k, listed = 0;
        if (argv[i][0] == '-') continue;
        p = load_program(argv[i]);
        if (!p) {
            bad = 1;
            continue;
        }
        r = tools_run(p, PLOB_ALL_STEPS);
        if (json) {
            plob_mesh m;
            plob_result_mesh(r, &m);
            printf("%s{\"file\":", nfiles ? "," : "");
            print_json_string(stdout, argv[i]);
            printf(",\"ok\":%s,\"steps\":%d,\"stepsRun\":%d,\"vertices\":%d,\"faces\":%d,\"triangles\":%d,\"hash\":\"%s\",\"diagnostics\":[",
                   plob_result_ok(r) ? "true" : "false", plob_program_step_count(p), plob_result_steps_run(r), m.nverts, m.nfaces,
                   count_tris(&m), plob_result_ok(r) ? plob_result_hash(r) : "");
            for (k = 0; k < plob_result_diag_count(r); k++) {
                const plob_diag *d = plob_result_diag(r, k);
                if (d->transient && !resolved) continue;
                printf("%s{\"severity\":\"%s\",\"code\":", listed++ ? "," : "", plob_severity_name(d->severity));
                print_json_string(stdout, d->code);
                printf(",\"message\":");
                print_json_string(stdout, d->message);
                printf(",\"line\":%d,\"col\":%d,\"step\":%d,\"transient\":%s", d->line, d->col, d->step, d->transient ? "true" : "false");
                if (d->has_at) printf(",\"at\":[%.17g,%.17g,%.17g]", d->at[0], d->at[1], d->at[2]);
                printf("}");
            }
            printf("]}");
        } else {
            for (k = 0; k < plob_result_diag_count(r); k++)
                if (resolved || !plob_result_diag(r, k)->transient) print_diag(stdout, argv[i], plob_result_diag(r, k), p);
            printf("%s: %s, ", argv[i], plob_result_ok(r) ? "ok" : "FAILED");
            summary(stdout, r, p);
        }
        if (!plob_result_ok(r)) bad = 1;
        nfiles++;
        plob_result_free(r);
        plob_program_free(p);
    }
    if (json) printf("]\n");
    return bad;
}

static int cmd_hash(int argc, char **argv) {
    int i, bad = 0;
    for (i = 0; i < argc; i++) {
        plob_program *p = load_program(argv[i]);
        plob_result *r;
        if (!p) {
            bad = 1;
            continue;
        }
        r = tools_run(p, PLOB_ALL_STEPS);
        if (plob_result_ok(r)) printf("%s  %s\n", plob_result_hash(r), argv[i]);
        else {
            printf("%-16s  %s\n", "error", argv[i]);
            bad = 1;
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    return bad;
}

/* The files a model uses (spec/files.md): each reference, the file it resolves to, its content
 * hash, and the build hash, for build scripts and engine importers. */
static int cmd_deps(int argc, char **argv) {
    int i, bad = 0;
    for (i = 0; i < argc; i++) {
        plob_program *p = load_program(argv[i]);
        plob_host host = tools_host();
        plob_result *r;
        const char *bh;
        char err[600];
        int k;
        if (!p) {
            bad = 1;
            continue;
        }
        r = plob_run_with(p, PLOB_ALL_STEPS, &host);
        if (!plob_result_ok(r)) {
            printf("%s: error (run plob check)\n", argv[i]);
            bad = 1;
        } else if (!(bh = plob_result_build_hash(r, err, sizeof err))) {
            printf("%s: %s\n", argv[i], err);
            bad = 1;
        } else {
            printf("%s  build %s  result %s\n", argv[i], bh, plob_result_hash(r));
            for (k = 0; k < plob_result_dependency_count(r); k++) {
                plob_dependency d = plob_result_dependency(r, k);
                int depth = 0, j;
                /* nested: a file used by an earlier one (a material's images) is indented under it */
                for (j = k - 1; j >= 0; j--)
                    if (!strcmp(plob_result_dependency(r, j).id, d.from)) {
                        const char *f = plob_result_dependency(r, j).from;
                        int q;
                        depth = 1;
                        for (q = j - 1; q >= 0; q--)
                            if (!strcmp(plob_result_dependency(r, q).id, f)) depth++, f = plob_result_dependency(r, q).from;
                        break;
                    }
                printf("  %s  %*s%-8s %s -> %s\n", d.hash, 2 * depth, "", d.kind == PLOB_REF_MATERIAL ? "material" : d.kind == PLOB_REF_MODEL ? "model" : "image",
                       d.path, d.id);
            }
        }
        plob_result_free(r);
        plob_program_free(p);
    }
    return bad;
}

/* Canonical text dump: every number printed exactly (%a would be exact but unreadable; %.17g
 * round-trips). */
static int cmd_dump(int argc, char **argv) {
    plob_program *p;
    plob_result *r;
    plob_mesh m;
    int i, k, at = PLOB_ALL_STEPS, show_uv = 0;
    if (argc < 1) return 2;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--at") && i + 1 < argc) at = atoi(argv[i + 1]);
        if (!strcmp(argv[i], "--uv")) show_uv = 1;
    }
    p = load_program(argv[0]);
    if (!p) return 1;
    r = tools_run(p, at);
    for (k = 0; k < plob_result_diag_count(r); k++) print_diag(stderr, argv[0], plob_result_diag(r, k), p);
    plob_result_mesh(r, &m);
    printf("plob3d-dump %s\nvertices %d\n", plob_program_version(p), m.nverts);
    for (i = 0; i < m.nverts; i++)
        printf("v %d %.17g %.17g %.17g\n", i, m.positions[3 * i], m.positions[3 * i + 1], m.positions[3 * i + 2]);
    printf("faces %d\n", m.nfaces);
    for (i = 0; i < m.nfaces; i++) {
        int t;
        printf("f %d", i);
        for (k = 0; k < m.face_size[i]; k++) printf(" %d", m.face_verts[m.face_start[i] + k]);
        printf(" mat=%s%s%s", m.materials[m.face_material[i]], m.face_flags[i] & PLOB_FACE_SMOOTH ? " smooth" : "",
               m.face_flags[i] & PLOB_FACE_FAN ? " fan" : "");
        for (t = 0; t < plob_result_tag_count(r); t++)
            if (plob_result_face_has_tag(r, i, t)) { /* a name with spaces quoted, so the line still splits on them */
                const char *tn = plob_result_tag_name(r, t);
                printf(strchr(tn, ' ') ? " #'%s'" : " #%s", tn);
            }
        printf("\n");
        if (show_uv) { /* the corners' UVs in every layer and their colors, a line each */
            int c0 = m.face_start[i], l;
            if (m.face_flags[i] & PLOB_FACE_HAS_UV) {
                printf("  uv");
                for (k = 0; k < m.face_size[i]; k++) printf(" %.9g,%.9g", m.corner_uvs[2 * (c0 + k)], m.corner_uvs[2 * (c0 + k) + 1]);
                printf("\n");
            }
            for (l = 1; l < m.nuv_layers; l++)
                if (m.face_uv_layers[i] & (1u << l)) {
                    printf("  uv %s", m.uv_layer_names[l]);
                    for (k = 0; k < m.face_size[i]; k++)
                        printf(" %.9g,%.9g", m.corner_uv_layers[l][2 * (c0 + k)], m.corner_uv_layers[l][2 * (c0 + k) + 1]);
                    printf("\n");
                }
            if (m.face_flags[i] & PLOB_FACE_HAS_COLOR) {
                printf("  color");
                for (k = 0; k < m.face_size[i]; k++)
                    printf(" %.6g,%.6g,%.6g,%.6g", m.corner_colors[4 * (c0 + k)], m.corner_colors[4 * (c0 + k) + 1],
                           m.corner_colors[4 * (c0 + k) + 2], m.corner_colors[4 * (c0 + k) + 3]);
                printf("\n");
            }
        }
    }
    for (i = 0; i < m.nloose; i++) printf("w %d %d\n", m.loose_edges[2 * i], m.loose_edges[2 * i + 1]);
    k = plob_result_ok(r) ? 0 : 1;
    plob_result_free(r);
    plob_program_free(p);
    return k;
}

static int cmd_steps(int argc, char **argv) {
    plob_program *p;
    int s, n, pv = 0, pf = 0;
    if (argc < 1) return 2;
    p = load_program(argv[0]);
    if (!p) return 1;
    if (!plob_program_ok(p)) {
        int k;
        for (k = 0; k < plob_program_diag_count(p); k++) print_diag(stdout, argv[0], plob_program_diag(p, k), p);
        plob_program_free(p);
        return 1;
    }
    n = plob_program_step_count(p);
    for (s = 1; s <= n; s++) {
        plob_result *r = tools_run(p, s);
        plob_step_info si = plob_program_step(p, s);
        plob_mesh m;
        int sel = 0, i;
        plob_result_mesh(r, &m);
        if (m.selection_kind == PLOB_FACE)
            for (i = 0; i < m.nfaces; i++) sel += m.face_selected[i] != 0;
        else if (m.selection_kind == PLOB_VERT)
            for (i = 0; i < m.nverts; i++) sel += m.vert_selected[i] != 0;
        else sel = m.nselected_edges;
        printf("%3d  line %-4d %-18s verts %5d (%+d)  faces %5d (%+d)  selected %d %s%s\n", s, si.line, si.op, m.nverts,
               m.nverts - pv, m.nfaces, m.nfaces - pf, sel,
               m.selection_kind == PLOB_FACE ? "faces" : m.selection_kind == PLOB_EDGE ? "edges" : "verts",
               plob_result_ok(r) ? "" : "  ERROR");
        pv = m.nverts;
        pf = m.nfaces;
        if (!plob_result_ok(r)) {
            int k;
            for (k = 0; k < plob_result_diag_count(r); k++)
                if (plob_result_diag(r, k)->severity == PLOB_ERROR) print_diag(stdout, argv[0], plob_result_diag(r, k), p);
            plob_result_free(r);
            break;
        }
        plob_result_free(r);
    }
    plob_program_free(p);
    return 0;
}

static int usage(void) {
    fprintf(stderr,
            "usage: plob COMMAND ...\n"
            "  check FILE... [--json]     run, print diagnostics and a summary (exit 1 on errors)\n"
            "        [--resolved]         also the warnings that a later step resolved\n"
            "  render FILE [-o OUT.png] [--at STEP] [--focus] [--all] [--untextured] [--size WxH]\n"
            "                             contact sheet: front/right/top with coordinate grids and three\n"
            "                             perspective views; the selection is red; textures drawn from their\n"
            "                             files (baked ones from out/bake/); --all adds the other\n"
            "                             exported objects to the current one\n"
            "  uv FILE [-o OUT.png] [--at STEP]\n"
            "                             UV layout of the current object over its textures, with pixel\n"
            "                             rulers (out/NAME.uv.png) and pixel rectangles per UV island\n"
            "  bake FILE [--threads N] [-o DIR]\n"
            "                             run the file's bakes; texture T goes to DIR/NAME.T.png (default\n"
            "                             DIR: out/bake/ at the top of the model's repository, then the\n"
            "                             model's own path, e.g. out/bake/models/car.carTex.png)\n"
            "  steps FILE                 one line per step: counts and selection after it\n"
            "  unused FILE...             the steps the model would be the same without: painted over later,\n"
            "                             already so, selections nothing uses\n"
            "  hash FILE...               canonical result hash\n"
            "  deps FILE...               the files a model uses (resolved, with content hashes) and the build\n"
            "                             hash: the cache key for anything built from the model\n"
            "  dump FILE [--at STEP] [--uv] canonical text dump of the mesh (--uv: with UVs and colors)\n"
            "  export FILE -o OUT [--zup] .obj (with .mtl) or .glb (binary glTF, textures embedded); the\n"
            "                             exported objects; Y up unless --zup\n"
            "  mat check FILE...          a material file (.plobmat): diagnostics, channels, params, nodes\n"
            "  mat export FILE [-r N | --size WxH] [--node NAME] [-o DIR]\n"
            "                             its channel maps at the reference grid (or N texels on the long\n"
            "                             side) to DIR/NAME.CHANNEL.png (default DIR: out/mat); --node: one let\n"
            "  mat hash FILE...           the hash of a material's channels (conformance)\n"
            "  mat render FILE [-o OUT.png] [--node NAME] [--view NAME] [--param NAME=VALUE]... [--size WxH] [-r N]\n"
            "                             contact sheet (out/mat/NAME.png): a cube, a sphere under sun and sky,\n"
            "                             2 x 2 tiles, raking light, a floor to the horizon and the maps, at\n"
            "                             world scale; --node shows a `let` (to out/mat/NAME.node.LET.png);\n"
            "                             --view cube|sphere|tiles|raking|grazing|maps draws that one, larger;\n"
            "                             --param sets a parameter (a number, true, false or r,g,b); --size\n"
            "                             is the cell size (480x400); -r caps the evaluated grid's long side\n"
            "                             (1024)\n"
            "  ops [NAME]                 the operations and their options\n"
            "  watch FILE [render options] re-render on every change\n");
    return 2;
}

int main(int argc, char **argv) {
    if (argc < 2) return usage();
    if (!strcmp(argv[1], "check")) return cmd_check(argc - 2, argv + 2);
    if (!strcmp(argv[1], "hash")) return cmd_hash(argc - 2, argv + 2);
    if (!strcmp(argv[1], "deps")) return cmd_deps(argc - 2, argv + 2);
    if (!strcmp(argv[1], "dump")) return cmd_dump(argc - 2, argv + 2);
    if (!strcmp(argv[1], "steps")) return cmd_steps(argc - 2, argv + 2);
    if (!strcmp(argv[1], "unused")) return cmd_unused(argc - 2, argv + 2);
    if (!strcmp(argv[1], "ops")) return cmd_ops(argc - 2, argv + 2);
    if (!strcmp(argv[1], "render")) return cmd_render(argc - 2, argv + 2);
    if (!strcmp(argv[1], "watch")) return cmd_watch(argc - 2, argv + 2);
    if (!strcmp(argv[1], "export")) return cmd_export(argc - 2, argv + 2);
    if (!strcmp(argv[1], "uv")) return cmd_uv(argc - 2, argv + 2);
    if (!strcmp(argv[1], "bake")) return cmd_bake(argc - 2, argv + 2);
    if (!strcmp(argv[1], "mat")) return cmd_mat(argc - 2, argv + 2);
    return usage();
}

/* ------------------------------------------------------------------ ops reference */

int cmd_ops(int argc, char **argv) {
    int i, k, n = plob_op_count(), shown = 0;
    for (i = 0; i < n; i++) {
        plob_op_info op = plob_op(i);
        if (argc > 0 && strcmp(argv[0], op.name) != 0 && strncmp(op.name, argv[0], strlen(argv[0])) != 0) continue;
        shown++;
        printf("%s", op.name);
        for (k = 0; k < op.nparams; k++)
            if (op.params[k].positional) printf(" %s%s%s", op.params[k].required ? "" : "[", op.params[k].name, op.params[k].required ? "" : "]");
        printf("  -- %s\n", op.summary);
        for (k = 0; k < op.nparams; k++)
            printf("    %-12s %s%s\n", op.params[k].name, op.params[k].type,
                   op.params[k].required ? "  (required)" : op.params[k].positional ? "  (positional)" : "");
    }
    if (!shown) {
        fprintf(stderr, "plob: no operation '%s'\n", argc > 0 ? argv[0] : "");
        return 1;
    }
    return 0;
}
