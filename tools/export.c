/* plob export: Wavefront OBJ (+ MTL) and binary glTF (.glb) of the exported objects (objects made
 * with `export: false`, such as bake sources, are left out). Both are converted to Y up
 * (x, y, z) -> (x, z, -y) unless --zup is given. Markers become empty nodes in glTF.
 *
 * Textures: UVs go out as TEXCOORD_0 / vt; a textured material's base color is its texture (the
 * material color is not multiplied in). glTF embeds the image bytes (file textures from the
 * model's directory, baked ones from out/bake/, tools/paths.c); OBJ's MTL points at the files
 * with map_Kd. Faces of a textured
 * material that have no UVs get an untextured variant of the material. Materials with alpha
 * 'cutout' / 'blend' get glTF alphaMode MASK (cutoff 0.5) / BLEND. A palette PNG whose texture
 * declares a transparent index (`key:`) is embedded re-encoded as RGBA with that index transparent. */
#if !defined(_WIN32)
#define _DEFAULT_SOURCE 1 /* realpath under -std=c11 */
#define _DARWIN_C_SOURCE 1
#endif
#include "plob_tools.h"

#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static int zup = 0;

static void conv(const double *p, double *o) {
    if (zup) {
        o[0] = p[0];
        o[1] = p[1];
        o[2] = p[2];
    } else {
        o[0] = p[0];
        o[1] = p[2];
        o[2] = -p[1] + 0.0; /* no negative zero in the file */
    }
}

static int no_uv(const plob_mesh *m, int f) { return (m->face_flags[f] & PLOB_FACE_HAS_UV) ? 0 : 1; }

static void color_of(const plob_result *r, int mat, double *c) {
    uint32_t col = face_base_color(r, mat);
    plob_material mt = plob_result_material(r, mat);
    if (mt.defined) {
        c[0] = mt.color[0];
        c[1] = mt.color[1];
        c[2] = mt.color[2];
    } else {
        c[0] = ((col >> 16) & 255) / 255.0;
        c[1] = ((col >> 8) & 255) / 255.0;
        c[2] = (col & 255) / 255.0;
    }
}

/* The file a texture's pixels are in (file textures relative to the model, baked ones where
 * `plob bake` writes them), and whether it exists. */
static int texture_source(const char *model, const plob_texture *t, char *path, size_t n) {
    FILE *f;
    if (t->file) texture_file_path(t->origin ? t->origin : model, t->file, path, n);
    else if (t->origin) baked_texture_path(t->origin, NULL, t->origin_name, path, n);
    else baked_texture_path(model, NULL, t->name, path, n);
    f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static void warn_texture(const char *model, const plob_texture *t, const char *path) {
    if (t->file) fprintf(stderr, "plob: texture '%s': %s is missing; exported without it\n", t->name, path);
    else fprintf(stderr, "plob: texture '%s' is not baked yet (%s is missing; run plob bake %s); exported without it\n", t->name, path, model);
}

/* ------------------------------------------------------------------ OBJ */

static void abs_path(const char *p, char *out, size_t n) {
#if defined(_WIN32)
    if (!_fullpath(out, p, n)) snprintf(out, n, "%s", p);
#else
    char buf[PATH_MAX];
    if (realpath(p, buf)) snprintf(out, n, "%s", buf);
    else snprintf(out, n, "%s", p);
#endif
}

/* `target` relative to directory `dir` when both resolve, else target's absolute path. */
static void relative_path(const char *dir, const char *target, char *out, size_t n) {
    char a[PATH_MAX], b[PATH_MAX];
    size_t i = 0, common = 0, o = 0;
    abs_path(dir, a, sizeof a);
    abs_path(target, b, sizeof b);
    if (a[0] != '/' || b[0] != '/') {
        snprintf(out, n, "%s", b);
        return;
    }
    while (a[i] && b[i] && a[i] == b[i]) {
        if (a[i] == '/') common = i;
        i++;
    }
    if (!a[i] && b[i] == '/') common = i; /* dir is a prefix of target */
    out[0] = 0;
    for (i = common; a[i]; i++)
        if (a[i] == '/' && a[i + 1] && o + 4 < n) o += (size_t)snprintf(out + o, n - o, "../");
    snprintf(out + o, n - o, "%s", b + common + 1);
}

static int mat_cap = 2048; /* material files: their reference grid, at most this on the long side */

/* A material file for OBJ: its maps as PNGs next to the .obj (OUT.MATERIAL.CHANNEL.png), named in
 * the MTL with the common PBR extensions (map_Pr roughness, map_Pm metallic, norm). */
static void obj_material_file(FILE *fm, plob_result *r, int mat, const plob_material *mt, const char *objpath, const char *dir) {
    static const int chans[] = {PLOB_CH_BASECOLOR, PLOB_CH_NORMAL, PLOB_CH_ROUGHNESS, PLOB_CH_METALLIC, PLOB_CH_AO};
    static const char *const keys[] = {"map_Kd", "norm", "map_Pr", "map_Pm", "# ao"};
    const plob_mat *m = plob_result_material_file(r, mat);
    plob_mat_info info = plob_mat_get_info(m);
    plob_host host = tools_host();
    plob_mat_eval *e;
    int w = info.ref_width, h = info.ref_height, k;
    char err[400], png[PATH_MAX], rel[PATH_MAX], stem[PATH_MAX];
    size_t n = strlen(objpath);
    if (w > mat_cap || h > mat_cap) {
        double s = (double)mat_cap / (w > h ? w : h);
        w = (int)(w * s + 0.5) > 0 ? (int)(w * s + 0.5) : 1;
        h = (int)(h * s + 0.5) > 0 ? (int)(h * s + 0.5) : 1;
    }
    snprintf(stem, sizeof stem, "%.*s", (int)(n > 4 ? n - 4 : n), objpath);
    e = plob_mat_begin(m, w, h, (1u << PLOB_CH_COUNT) - 1, &host, err, sizeof err);
    if (!e) {
        fprintf(stderr, "plob: material '%s' (%s): %s; exported with a gray color\n", mt->name, mt->file, err);
        fprintf(fm, "Kd 0.8 0.8 0.8\n");
        return;
    }
    mat_eval_threads(e, h, mat_cpus());
    fprintf(fm, "Kd 1 1 1\n");
    for (k = 0; k < 5; k++) {
        int nc = plob_channel_components(chans[k]);
        uint8_t *px;
        if (chans[k] == PLOB_CH_METALLIC && !plob_mat_channel_given(m, PLOB_CH_METALLIC)) continue;
        px = (uint8_t *)malloc((size_t)w * (size_t)h * (size_t)nc);
        if (!px) continue;
        plob_mat_encode(e, chans[k], 8, px);
        snprintf(png, sizeof png, "%s.%s.%s.png", stem, mt->name, plob_channel_name(chans[k]));
        if (rn_png_write_px(png, px, w, h, nc, 8) == 0) {
            relative_path(dir, png, rel, sizeof rel);
            fprintf(fm, "%s %s\n", keys[k], rel);
        } else fprintf(stderr, "plob: can't write %s\n", png);
        free(px);
    }
    plob_mat_end(e);
}

static int write_obj(plob_result *r, const char *model, const char *path) {
    char mtl[1024], dir[1024];
    const char *base;
    FILE *f, *fm;
    int obj, i, k, mat, nobj = plob_result_object_count(r), voff = 0, vtoff = 0, vnoff = 0, nmat = 0;
    uint8_t *used = NULL;
    snprintf(mtl, sizeof mtl, "%.*s.mtl", (int)(strrchr(path, '.') ? strrchr(path, '.') - path : (long)strlen(path)), path);
    base = base_name(mtl);
    model_dir(path, dir, sizeof dir);
    f = fopen(path, "w");
    fm = fopen(mtl, "w");
    if (!f || !fm) {
        if (f) fclose(f);
        if (fm) fclose(fm);
        return 1;
    }
    fprintf(f, "# PLOB3D export\nmtllib %s\n", base);
    for (obj = 0; obj < nobj; obj++) {
        plob_mesh m;
        plob_tris t;
        const double *cn;
        double *cuv;
        int nc = 0;
        if (!plob_result_object(r, obj).exported) continue;
        plob_result_object_mesh(r, obj, &m);
        plob_result_object_tris(r, obj, &t);
        cn = plob_result_object_corner_normals(r, obj);
        cuv = face_corner_uvs(&m, &t);
        if (!used) {
            nmat = m.nmaterials;
            used = (uint8_t *)calloc((size_t)nmat + 1, 2);
        }
        fprintf(f, "o %s\n", plob_result_object(r, obj).name);
        for (i = 0; i < m.nverts; i++) {
            double p[3];
            conv(m.positions + 3 * i, p);
            fprintf(f, "v %.9g %.9g %.9g\n", p[0], p[1], p[2]);
        }
        for (i = 0; i < m.nfaces; i++)
            for (k = 0; k < m.face_size[i]; k++) {
                double n[3];
                conv(cn + 3 * (m.face_start[i] + k), n);
                fprintf(f, "vn %.6f %.6f %.6f\n", n[0], n[1], n[2]);
            }
        for (i = 0; i < m.nfaces; i++) /* vt per corner (v up in OBJ) */
            for (k = 0; k < m.face_size[i]; k++) {
                const double *uv = cuv + 2 * (m.face_start[i] + k);
                fprintf(f, "vt %.9g %.9g\n", uv[0] + 0.0, 1.0 - uv[1] + 0.0);
                nc++;
            }
        for (mat = 0; mat < m.nmaterials; mat++) {
            int pass;
            plob_material mt = plob_result_material(r, mat);
            for (pass = 0; pass < 2; pass++) { /* with UVs, then without */
                int any = 0;
                for (i = 0; i < m.nfaces; i++) any |= m.face_material[i] == mat && no_uv(&m, i) == pass;
                if (!any) continue;
                if (pass && (mt.texture_index >= 0 || mt.file)) fprintf(f, "usemtl %s.untextured\n", m.materials[mat]);
                else fprintf(f, "usemtl %s\n", m.materials[mat]);
                used[2 * mat + (pass && (mt.texture_index >= 0 || mt.file))] = 1;
                for (i = 0; i < m.nfaces; i++) {
                    if (m.face_material[i] != mat || no_uv(&m, i) != pass) continue;
                    fprintf(f, "f");
                    for (k = 0; k < m.face_size[i]; k++) {
                        int v = m.face_verts[m.face_start[i] + k] + 1 + voff, c = m.face_start[i] + k + 1;
                        if (pass) fprintf(f, " %d//%d", v, c + vnoff);
                        else fprintf(f, " %d/%d/%d", v, c + vtoff, c + vnoff);
                    }
                    fprintf(f, "\n");
                }
            }
        }
        voff += m.nverts;
        vnoff += nc;
        vtoff += nc;
        free(cuv);
    }
    for (mat = 0; mat < nmat; mat++) {
        plob_material mt = plob_result_material(r, mat);
        double c[3];
        int var;
        color_of(r, mat, c);
        for (var = 0; var < 2; var++) {
            if (!used[2 * mat + var]) continue;
            fprintf(fm, "newmtl %s%s\n", mt.name, var ? ".untextured" : "");
            if (mt.file && !var) obj_material_file(fm, r, mat, &mt, path, dir);
            else if (mt.texture_index >= 0 && !var) {
                plob_texture tx = plob_result_texture(r, mt.texture_index);
                char src[1200], rel[PATH_MAX];
                if (!texture_source(model, &tx, src, sizeof src)) warn_texture(model, &tx, src);
                relative_path(dir, src, rel, sizeof rel);
                fprintf(fm, "Kd 1 1 1\nmap_Kd %s\n", rel);
                if (material_see_through(&mt)) /* OBJ has no alpha test; say what the texture means */
                    fprintf(fm, "# alpha %s: texels with alpha < 0.5 are holes%s\n", mt.alpha, tx.key >= 0 ? " (and the palette index the texture's key: names)" : "");
            } else fprintf(fm, "Kd %.4f %.4f %.4f\n", c[0], c[1], c[2]);
            if (mt.emit[0] > 0 || mt.emit[1] > 0 || mt.emit[2] > 0) fprintf(fm, "Ke %.4f %.4f %.4f\n", mt.emit[0], mt.emit[1], mt.emit[2]);
            fprintf(fm, "\n");
        }
    }
    free(used);
    fclose(f);
    fclose(fm);
    printf("wrote %s and %s\n", path, mtl);
    return 0;
}

/* ------------------------------------------------------------------ glTF binary */

typedef struct buf {
    unsigned char *d;
    size_t n, cap;
} buf;

static void put(buf *b, const void *p, size_t n) {
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 1024;
        b->d = (unsigned char *)realloc(b->d, b->cap);
    }
    memcpy(b->d + b->n, p, n);
    b->n += n;
}

static void putf(buf *b, const char *fmt, ...) {
    char tmp[2048];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof tmp) n = (int)sizeof tmp - 1;
    put(b, tmp, (size_t)n);
}

/* A JSON string (names come from the model and may hold any character). */
static void put_str(buf *b, const char *s) {
    put(b, "\"", 1);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            put(b, "\\", 1);
            put(b, s, 1);
        } else if (c < 32) putf(b, "\\u%04x", c);
        else put(b, s, 1);
    }
    put(b, "\"", 1);
}

static void pad4(buf *b, unsigned char c) {
    while (b->n % 4) put(b, &c, 1);
}

static void put_u32(buf *b, uint32_t x) {
    unsigned char c[4];
    c[0] = (unsigned char)x;
    c[1] = (unsigned char)(x >> 8);
    c[2] = (unsigned char)(x >> 16);
    c[3] = (unsigned char)(x >> 24);
    put(b, c, 4);
}

static void put_f32(buf *b, double x) {
    float f = (float)x;
    uint32_t u;
    memcpy(&u, &f, 4);
    put_u32(b, u);
}

typedef struct glb {
    buf bin, views, acc, meshes, mats, images, textures;
    int nview, nacc, nmesh, nmat, nimage;
} glb;

/* A palette PNG (a texture's `key:` names a transparent palette index). */
static int png_is_palette(const char *d, size_t n) {
    const unsigned char *p = (const unsigned char *)d;
    return n >= 8 + 8 + 13 && !memcmp(p + 12, "IHDR", 4) && p[8 + 8 + 9] == 3;
}

static int add_view(glb *g, size_t off, size_t len, int target) {
    putf(&g->views, "%s{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu", g->nview ? "," : "", off, len);
    if (target) putf(&g->views, ",\"target\":%d", target);
    putf(&g->views, "}");
    return g->nview++;
}

/* Embed PNG bytes as an image and a texture; the texture's index. */
static int embed_png(glb *g, const char *name, const uint8_t *png, size_t len) {
    size_t off;
    int view;
    pad4(&g->bin, 0);
    off = g->bin.n;
    put(&g->bin, png, len);
    pad4(&g->bin, 0);
    view = add_view(g, off, len, 0);
    putf(&g->images, "%s{\"name\":", g->nimage ? "," : "");
    put_str(&g->images, name);
    putf(&g->images, ",\"bufferView\":%d,\"mimeType\":\"image/png\"}", view);
    putf(&g->textures, "%s{\"sampler\":0,\"source\":%d}", g->nimage ? "," : "", g->nimage);
    return g->nimage++;
}

/* Encode channels of an evaluated material into one 8-bit PNG and embed it: comps[k] is
 * (channel << 2 | component) for output component k, or -1 for 255. */
static int embed_channels(glb *g, plob_mat_eval *e, int w, int h, const char *name, const int *comps, int n) {
    uint8_t *px = (uint8_t *)malloc((size_t)w * (size_t)h * (size_t)n), *png = NULL, *ch[PLOB_CH_COUNT];
    int k, nc[PLOB_CH_COUNT], tex = -1;
    size_t q, plen;
    memset(ch, 0, sizeof ch);
    for (k = 0; px && k < n; k++) {
        int c = comps[k] >> 2;
        if (comps[k] < 0 || ch[c]) continue;
        nc[c] = plob_channel_components(c);
        ch[c] = (uint8_t *)malloc((size_t)w * (size_t)h * (size_t)nc[c]);
        if (ch[c]) plob_mat_encode(e, c, 8, ch[c]);
    }
    for (q = 0; px && q < (size_t)w * (size_t)h; q++)
        for (k = 0; k < n; k++)
            px[q * (size_t)n + (size_t)k] = comps[k] < 0 || !ch[comps[k] >> 2] ? 255 : ch[comps[k] >> 2][q * (size_t)nc[comps[k] >> 2] + (size_t)(comps[k] & 3)];
    if (px && rn_png_encode_px(px, w, h, n, 8, &png, &plen) == 0) {
        tex = embed_png(g, name, png, plen);
        free(png);
    }
    for (k = 0; k < PLOB_CH_COUNT; k++) free(ch[k]);
    free(px);
    return tex;
}

/* A material file as a glTF PBR material: base color (with opacity as alpha when see-through),
 * a normal map, occlusion-roughness-metallic in one image, and emission when it has some. */
static void gl_material_file(glb *g, plob_result *r, int mat, const plob_material *mt) {
    const plob_mat *m = plob_result_material_file(r, mat);
    plob_mat_info info = plob_mat_get_info(m);
    plob_host host = tools_host();
    plob_mat_eval *e;
    int w = info.ref_width, h = info.ref_height, see = material_see_through(mt), base, nrm, orm, emi = -1;
    int cbase[4] = {PLOB_CH_BASECOLOR << 2, PLOB_CH_BASECOLOR << 2 | 1, PLOB_CH_BASECOLOR << 2 | 2, PLOB_CH_OPACITY << 2};
    int cnrm[3] = {PLOB_CH_NORMAL << 2, PLOB_CH_NORMAL << 2 | 1, PLOB_CH_NORMAL << 2 | 2};
    int corm[3] = {PLOB_CH_AO << 2, PLOB_CH_ROUGHNESS << 2, PLOB_CH_METALLIC << 2};
    int cemi[3] = {PLOB_CH_EMISSION << 2, PLOB_CH_EMISSION << 2 | 1, PLOB_CH_EMISSION << 2 | 2};
    char err[400], name[300];
    if (w > mat_cap || h > mat_cap) {
        double s = (double)mat_cap / (w > h ? w : h);
        w = (int)(w * s + 0.5);
        h = (int)(h * s + 0.5);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
    }
    e = plob_mat_begin(m, w, h, (1u << PLOB_CH_COUNT) - 1, &host, err, sizeof err);
    if (!e) {
        fprintf(stderr, "plob: material '%s' (%s): %s; exported with its default color\n", mt->name, mt->file, err);
        putf(&g->mats, ",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.8,0.8,1]}");
        return;
    }
    mat_eval_threads(e, h, mat_cpus());
    snprintf(name, sizeof name, "%s.baseColor", mt->name);
    base = embed_channels(g, e, w, h, name, cbase, see ? 4 : 3);
    snprintf(name, sizeof name, "%s.normal", mt->name);
    nrm = embed_channels(g, e, w, h, name, cnrm, 3);
    snprintf(name, sizeof name, "%s.orm", mt->name);
    orm = embed_channels(g, e, w, h, name, corm, 3);
    if (plob_mat_channel_given(m, PLOB_CH_EMISSION)) {
        snprintf(name, sizeof name, "%s.emission", mt->name);
        emi = embed_channels(g, e, w, h, name, cemi, 3);
    }
    plob_mat_end(e);
    putf(&g->mats, ",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":%d},\"metallicRoughnessTexture\":{\"index\":%d},"
                   "\"metallicFactor\":1,\"roughnessFactor\":1}", base, orm);
    putf(&g->mats, ",\"normalTexture\":{\"index\":%d},\"occlusionTexture\":{\"index\":%d}", nrm, orm);
    if (emi >= 0) putf(&g->mats, ",\"emissiveTexture\":{\"index\":%d},\"emissiveFactor\":[1,1,1]", emi);
    if (see && !strcmp(mt->alpha, "cutout")) putf(&g->mats, ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5,\"doubleSided\":true");
    else if (see) putf(&g->mats, ",\"alphaMode\":\"BLEND\",\"doubleSided\":true");
}

/* glTF material for (material, textured variant); -1 entries are created on first use. */
static int gl_material(glb *g, plob_result *r, const char *model, int mat, int untextured, int *matmap, int *imgmap) {
    plob_material mt = plob_result_material(r, mat);
    int key = 2 * mat + untextured, tex = -1;
    double c[3];
    if (matmap[key] >= 0) return matmap[key];
    if (mt.file && !untextured) {
        putf(&g->mats, "%s{\"name\":", g->nmat ? "," : "");
        put_str(&g->mats, mt.name);
        gl_material_file(g, r, mat, &mt);
        putf(&g->mats, "}");
        matmap[key] = g->nmat++;
        return matmap[key];
    }
    color_of(r, mat, c);
    if (mt.texture_index >= 0 && !untextured) {
        int ti = mt.texture_index;
        if (imgmap[ti] == -1) { /* embed the image */
            plob_texture tx = plob_result_texture(r, ti);
            char src[1200];
            size_t len = 0;
            char *data = NULL;
            imgmap[ti] = -2;
            if (texture_source(model, &tx, src, sizeof src)) data = read_file(src, &len);
            if (!data) warn_texture(model, &tx, src);
            else if (len >= 8 && (!memcmp(data, "\x89PNG", 4) || ((unsigned char)data[0] == 0xFF && (unsigned char)data[1] == 0xD8))) {
                size_t off;
                int view;
                if (tx.key >= 0 && data[0] == (char)0x89 && png_is_palette(data, len)) { /* the declared transparent index */
                    rn_rgba img;
                    uint8_t *png;
                    size_t plen;
                    char err[200];
                    if (rn_png_decode_ex((const uint8_t *)data, len, tx.key, &img, err, sizeof err) == 0 &&
                        rn_png_encode_rgba(&img, &png, &plen) == 0) {
                        free(data);
                        data = (char *)png;
                        len = plen;
                    }
                    rn_rgba_free(&img);
                }
                pad4(&g->bin, 0);
                off = g->bin.n;
                put(&g->bin, data, len);
                pad4(&g->bin, 0); /* the next accessor's data stays 4-byte aligned */
                view = add_view(g, off, len, 0);
                putf(&g->images, "%s{\"name\":", g->nimage ? "," : "");
                put_str(&g->images, tx.name);
                putf(&g->images, ",\"bufferView\":%d,\"mimeType\":\"%s\"}", view, data[0] == (char)0x89 ? "image/png" : "image/jpeg");
                putf(&g->textures, "%s{\"sampler\":0,\"source\":%d}", g->nimage ? "," : "", g->nimage);
                imgmap[ti] = g->nimage++;
            } else fprintf(stderr, "plob: texture '%s': %s is not a PNG or JPEG; exported without it\n", tx.name, src);
            free(data);
        }
        tex = imgmap[ti] >= 0 ? imgmap[ti] : -1;
    }
    putf(&g->mats, "%s{\"name\":", g->nmat ? "," : "");
    {
        char name[600];
        snprintf(name, sizeof name, "%s%s", mt.name, untextured && (mt.texture_index >= 0 || mt.file) ? ".untextured" : "");
        put_str(&g->mats, name);
    }
    if (tex >= 0)
        putf(&g->mats, ",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":%d},\"metallicFactor\":%.4f,\"roughnessFactor\":%.4f}", tex, mt.metallic,
             mt.roughness);
    else
        putf(&g->mats, ",\"pbrMetallicRoughness\":{\"baseColorFactor\":[%.4f,%.4f,%.4f,1],\"metallicFactor\":%.4f,\"roughnessFactor\":%.4f}", c[0], c[1], c[2],
             mt.metallic, mt.roughness);
    if (mt.emit[0] > 0 || mt.emit[1] > 0 || mt.emit[2] > 0) putf(&g->mats, ",\"emissiveFactor\":[%.4f,%.4f,%.4f]", mt.emit[0], mt.emit[1], mt.emit[2]);
    if (tex >= 0 && mt.alpha && !strcmp(mt.alpha, "cutout")) putf(&g->mats, ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5,\"doubleSided\":true");
    else if (tex >= 0 && mt.alpha && !strcmp(mt.alpha, "blend")) putf(&g->mats, ",\"alphaMode\":\"BLEND\",\"doubleSided\":true");
    putf(&g->mats, "}");
    matmap[key] = g->nmat++;
    return matmap[key];
}

/* One glTF mesh: positions, normals, UVs (when a face has them), an index list per material. */
static void gl_mesh(glb *g, plob_result *r, const char *model, int obj, int *matmap, int *imgmap) {
    plob_mesh m;
    plob_tris t;
    int i, mat, nprim = 0, pos_acc, nor_acc, uv_acc = -1, tan_acc = -1, any_uv = 0, pass;
    double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    size_t off;
    plob_result_object_mesh(r, obj, &m);
    plob_result_object_tris(r, obj, &t);
    for (i = 0; i < m.nfaces; i++) any_uv |= (m.face_flags[i] & PLOB_FACE_HAS_UV) != 0;
    pad4(&g->bin, 0);
    off = g->bin.n;
    for (i = 0; i < t.nverts; i++) {
        double p[3];
        int k;
        conv(t.positions + 3 * i, p);
        for (k = 0; k < 3; k++) {
            double x = (double)(float)p[k];
            if (!i || x < lo[k]) lo[k] = x;
            if (!i || x > hi[k]) hi[k] = x;
            put_f32(&g->bin, p[k]);
        }
    }
    putf(&g->acc, "%s{\"bufferView\":%d,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\",\"min\":[%.9g,%.9g,%.9g],\"max\":[%.9g,%.9g,%.9g]}",
         g->nacc ? "," : "", add_view(g, off, g->bin.n - off, 34962), t.nverts, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
    pos_acc = g->nacc++;
    off = g->bin.n;
    for (i = 0; i < t.nverts; i++) {
        double n[3];
        conv(t.normals + 3 * i, n);
        put_f32(&g->bin, n[0]);
        put_f32(&g->bin, n[1]);
        put_f32(&g->bin, n[2]);
    }
    putf(&g->acc, ",{\"bufferView\":%d,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\"}", add_view(g, off, g->bin.n - off, 34962), t.nverts);
    nor_acc = g->nacc++;
    if (any_uv) { /* glTF UVs have (0, 0) at the image's top-left, v down: the same as PLOB3D's */
        off = g->bin.n;
        for (i = 0; i < t.nverts; i++) {
            put_f32(&g->bin, t.uvs[2 * i]);
            put_f32(&g->bin, t.uvs[2 * i + 1]);
        }
        putf(&g->acc, ",{\"bufferView\":%d,\"componentType\":5126,\"count\":%d,\"type\":\"VEC2\"}", add_view(g, off, g->bin.n - off, 34962), t.nverts);
        uv_acc = g->nacc++;
        off = g->bin.n; /* the library's tangents, the frame its normal maps and bakes use */
        for (i = 0; i < t.nverts; i++) {
            double tg[3];
            conv(t.tangents + 4 * i, tg);
            put_f32(&g->bin, tg[0]);
            put_f32(&g->bin, tg[1]);
            put_f32(&g->bin, tg[2]);
            put_f32(&g->bin, t.tangents[4 * i + 3]);
        }
        putf(&g->acc, ",{\"bufferView\":%d,\"componentType\":5126,\"count\":%d,\"type\":\"VEC4\"}", add_view(g, off, g->bin.n - off, 34962), t.nverts);
        tan_acc = g->nacc++;
    }
    putf(&g->meshes, "%s{\"name\":", g->nmesh ? "," : "");
    put_str(&g->meshes, plob_result_object(r, obj).name);
    putf(&g->meshes, ",\"primitives\":[");
    for (mat = 0; mat < m.nmaterials; mat++)
        for (pass = 0; pass < 2; pass++) { /* faces with UVs, then without */
            plob_material mt = plob_result_material(r, mat);
            int cnt = 0, untex = pass && (mt.texture_index >= 0 || mt.file), gm;
            off = g->bin.n;
            for (i = 0; i < t.ntris; i++) {
                int f = t.tri_face[i];
                if (m.face_material[f] != mat || no_uv(&m, f) != pass) continue;
                put_u32(&g->bin, (uint32_t)t.indices[3 * i]);
                put_u32(&g->bin, (uint32_t)t.indices[3 * i + 1]);
                put_u32(&g->bin, (uint32_t)t.indices[3 * i + 2]);
                cnt += 3;
            }
            if (!cnt) continue;
            putf(&g->acc, ",{\"bufferView\":%d,\"componentType\":5125,\"count\":%d,\"type\":\"SCALAR\"}", add_view(g, off, g->bin.n - off, 34963), cnt);
            gm = gl_material(g, r, model, mat, untex, matmap, imgmap);
            putf(&g->meshes, "%s{\"attributes\":{\"POSITION\":%d,\"NORMAL\":%d", nprim ? "," : "", pos_acc, nor_acc);
            if (uv_acc >= 0 && !pass) putf(&g->meshes, ",\"TEXCOORD_0\":%d,\"TANGENT\":%d", uv_acc, tan_acc);
            putf(&g->meshes, "},\"indices\":%d,\"material\":%d}", g->nacc++, gm);
            nprim++;
        }
    putf(&g->meshes, "]}");
    g->nmesh++;
}

/* glTF nodes: a tree built as models are walked, written at the end. */
typedef struct gnode {
    char name[256];
    int mesh;              /* -1: none */
    int has_matrix;
    double m[16];          /* column-major */
    int has_t;
    double t[3];
    int *kids, nkids, capkids;
} gnode;

/* A model whose objects are exported once (an instanced model is shared by every node placing it). */
typedef struct gmodel {
    plob_result *r;
    const char *model;     /* its path or id, for resolving its textures */
    int *matmap, *imgmap, *mesh_of;
} gmodel;

typedef struct gtree {
    gnode *n;
    int nn, capn;
    gmodel *m;
    int nm, capm;
} gtree;

static int gt_node(gtree *T, const char *name) {
    if (T->nn == T->capn) {
        T->capn = T->capn * 2 + 16;
        T->n = (gnode *)realloc(T->n, sizeof(gnode) * (size_t)T->capn);
    }
    memset(&T->n[T->nn], 0, sizeof(gnode));
    snprintf(T->n[T->nn].name, sizeof T->n[T->nn].name, "%s", name);
    T->n[T->nn].mesh = -1;
    return T->nn++;
}

static void gt_kid(gtree *T, int parent, int kid) {
    gnode *p = &T->n[parent];
    if (p->nkids == p->capkids) {
        p->capkids = p->capkids * 2 + 4;
        p->kids = (int *)realloc(p->kids, sizeof(int) * (size_t)p->capkids);
    }
    p->kids[p->nkids++] = kid;
}

static gmodel *gt_model(gtree *T, plob_result *r, const char *model) {
    int i, n;
    plob_mesh m0;
    for (i = 0; i < T->nm; i++)
        if (T->m[i].r == r) return &T->m[i];
    if (T->nm == T->capm) {
        T->capm = T->capm * 2 + 4;
        T->m = (gmodel *)realloc(T->m, sizeof(gmodel) * (size_t)T->capm);
    }
    memset(&T->m[T->nm], 0, sizeof(gmodel));
    T->m[T->nm].r = r;
    T->m[T->nm].model = model;
    memset(&m0, 0, sizeof m0);
    if (plob_result_object_count(r)) plob_result_object_mesh(r, 0, &m0);
    n = 2 * (plob_result_material_count(r) + 1);
    T->m[T->nm].matmap = (int *)malloc(sizeof(int) * (size_t)n);
    for (i = 0; i < n; i++) T->m[T->nm].matmap[i] = -1;
    n = plob_result_texture_count(r) + 1;
    T->m[T->nm].imgmap = (int *)malloc(sizeof(int) * (size_t)n);
    for (i = 0; i < n; i++) T->m[T->nm].imgmap[i] = -1;
    n = plob_result_object_count(r) + 1;
    T->m[T->nm].mesh_of = (int *)malloc(sizeof(int) * (size_t)n);
    for (i = 0; i < n; i++) T->m[T->nm].mesh_of[i] = -1;
    return &T->m[T->nm++];
}

/* A 3x4 PLOB3D transform as a glTF matrix (column-major), Y up unless --zup: C·M·C^-1 with
 * C (x, y, z) -> (x, z, -y). */
static void gl_matrix(const double *M, double *out) {
    double A[16] = {M[0], M[1], M[2], M[3], M[4], M[5], M[6], M[7], M[8], M[9], M[10], M[11], 0, 0, 0, 1}, B[16];
    int i, j;
    if (zup) memcpy(B, A, sizeof B);
    else {
        static const int row[4] = {0, 2, 1, 3};      /* C·A·C^T: rows and columns reordered, y negated */
        static const double sgn[4] = {1, 1, -1, 1};
        for (i = 0; i < 4; i++)
            for (j = 0; j < 4; j++) B[4 * i + j] = sgn[i] * sgn[j] * A[4 * row[i] + row[j]];
    }
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++) out[4 * j + i] = B[4 * i + j];
}

/* The nodes of a model's exported objects under parent: meshes (written once per model), and
 * instances as nodes with their matrix over the nodes of the model they place. Markers of
 * placed models come along (the root's are added by write_glb). */
static void gl_model_nodes(glb *g, gtree *T, plob_result *r, const char *model, int parent, int with_markers) {
    gmodel *gm = gt_model(T, r, model);
    int i, nobj = plob_result_object_count(r);
    for (i = 0; i < nobj; i++) {
        plob_object o = plob_result_object(r, i);
        int nd;
        if (!o.exported) continue;
        nd = gt_node(T, o.name);
        gt_kid(T, parent, nd);
        if (o.kind == PLOB_OBJECT_INSTANCE) {
            plob_instance in = plob_result_instance(r, i);
            T->n[nd].has_matrix = 1;
            gl_matrix(o.transform, T->n[nd].m);
            gl_model_nodes(g, T, plob_result_instance_result(r, i), in.id, nd, 1);
            gm = gt_model(T, r, model); /* (the model table may have moved) */
            continue;
        }
        if (gm->mesh_of[i] < 0) {
            gl_mesh(g, r, gm->model, i, gm->matmap, gm->imgmap);
            gm->mesh_of[i] = g->nmesh - 1;
        }
        T->n[nd].mesh = gm->mesh_of[i];
    }
    for (i = 0; with_markers && i < plob_result_marker_count(r); i++) {
        plob_marker mk = plob_result_marker(r, i);
        int nd = gt_node(T, mk.name);
        T->n[nd].has_t = 1;
        conv(mk.at, T->n[nd].t);
        gt_kid(T, parent, nd);
    }
}

static int write_glb(plob_result *r, const char *model, const char *path) {
    glb g;
    gtree T;
    buf js = {0, 0, 0}, out = {0, 0, 0};
    int i, k, nm = plob_result_marker_count(r), root, nobjects = 0, ninst = 0;
    FILE *f;
    memset(&g, 0, sizeof g);
    memset(&T, 0, sizeof T);
    root = gt_node(&T, "model");
    gl_model_nodes(&g, &T, r, model, root, 0);
    for (i = 0; i < nm; i++) { /* this file's markers, children of the model */
        plob_marker mk = plob_result_marker(r, i);
        int nd = gt_node(&T, mk.name);
        T.n[nd].has_t = 1;
        conv(mk.at, T.n[nd].t);
        gt_kid(&T, root, nd);
    }
    for (i = 0; i < plob_result_object_count(r); i++) {
        plob_object o = plob_result_object(r, i);
        if (!o.exported) continue;
        if (o.kind == PLOB_OBJECT_INSTANCE) ninst++;
        else nobjects++;
    }
    putf(&js, "{\"asset\":{\"version\":\"2.0\",\"generator\":\"plob (PLOB3D)\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[");
    for (i = 0; i < T.nn; i++) {
        gnode *n = &T.n[i];
        putf(&js, "%s{\"name\":", i ? "," : "");
        put_str(&js, n->name);
        if (n->mesh >= 0) putf(&js, ",\"mesh\":%d", n->mesh);
        if (n->has_matrix) {
            putf(&js, ",\"matrix\":[");
            for (k = 0; k < 16; k++) putf(&js, "%s%.9g", k ? "," : "", n->m[k]);
            putf(&js, "]");
        }
        if (n->has_t) putf(&js, ",\"translation\":[%.9g,%.9g,%.9g]", n->t[0], n->t[1], n->t[2]);
        if (n->nkids) {
            putf(&js, ",\"children\":[");
            for (k = 0; k < n->nkids; k++) putf(&js, "%s%d", k ? "," : "", n->kids[k]);
            putf(&js, "]");
        }
        putf(&js, "}");
    }
    putf(&js, "],\"meshes\":[");
    if (g.meshes.n) put(&js, g.meshes.d, g.meshes.n);
    putf(&js, "],\"materials\":[");
    if (g.mats.n) put(&js, g.mats.d, g.mats.n);
    putf(&js, "]");
    if (g.nimage) {
        putf(&js, ",\"samplers\":[{\"magFilter\":9729,\"minFilter\":9987,\"wrapS\":10497,\"wrapT\":10497}],\"images\":[");
        put(&js, g.images.d, g.images.n);
        putf(&js, "],\"textures\":[");
        put(&js, g.textures.d, g.textures.n);
        putf(&js, "]");
    }
    pad4(&g.bin, 0);
    putf(&js, ",\"accessors\":[");
    if (g.acc.n) put(&js, g.acc.d, g.acc.n);
    putf(&js, "],\"bufferViews\":[");
    if (g.views.n) put(&js, g.views.d, g.views.n);
    putf(&js, "],\"buffers\":[{\"byteLength\":%zu}]}", g.bin.n);
    pad4(&js, ' ');
    put_u32(&out, 0x46546C67u); /* glTF */
    put_u32(&out, 2);
    put_u32(&out, (uint32_t)(12 + 8 + js.n + 8 + g.bin.n));
    put_u32(&out, (uint32_t)js.n);
    put_u32(&out, 0x4E4F534Au); /* JSON */
    put(&out, js.d, js.n);
    put_u32(&out, (uint32_t)g.bin.n);
    put_u32(&out, 0x004E4942u); /* BIN */
    if (g.bin.n) put(&out, g.bin.d, g.bin.n);
    f = fopen(path, "wb");
    i = !f || fwrite(out.d, 1, out.n, f) != out.n;
    if (f && fclose(f) != 0) i = 1;
    free(g.bin.d);
    free(g.views.d);
    free(g.acc.d);
    free(g.meshes.d);
    free(g.mats.d);
    free(g.images.d);
    free(g.textures.d);
    free(js.d);
    free(out.d);
    for (k = 0; k < T.nn; k++) free(T.n[k].kids);
    for (k = 0; k < T.nm; k++) {
        free(T.m[k].matmap);
        free(T.m[k].imgmap);
        free(T.m[k].mesh_of);
    }
    free(T.n);
    free(T.m);
    if (i) return 1;
    printf("wrote %s (%d object%s, %d instance%s, %d mesh%s, %d material%s, %d image%s)\n", path, nobjects, nobjects == 1 ? "" : "s", ninst,
           ninst == 1 ? "" : "s", g.nmesh, g.nmesh == 1 ? "" : "es", g.nmat, g.nmat == 1 ? "" : "s", g.nimage, g.nimage == 1 ? "" : "s");
    return 0;
}

int cmd_export(int argc, char **argv) {
    const char *file = NULL, *out = NULL;
    plob_program *p;
    plob_result *r;
    int i, rc;
    for (i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--zup")) zup = 1;
        else if (!strcmp(argv[i], "--mat-size") && i + 1 < argc) {
            int n = atoi(argv[++i]);
            if (n > 0) mat_cap = n;
        }
        else file = argv[i];
    }
    if (!file || !out) {
        fprintf(stderr, "usage: plob export FILE -o OUT.obj|OUT.glb [--zup] [--mat-size N]\n");
        return 2;
    }
    p = load_program(file);
    if (!p) return 1;
    r = tools_run(p, PLOB_ALL_STEPS);
    for (i = 0; i < plob_result_diag_count(r); i++)
        if (plob_result_diag(r, i)->severity == PLOB_ERROR) print_diag(stderr, file, plob_result_diag(r, i), p);
    if (!plob_result_ok(r)) {
        fprintf(stderr, "plob: %s has errors; not exported\n", file);
        plob_result_free(r);
        plob_program_free(p);
        return 1;
    }
    {
        size_t n = strlen(out);
        if (n > 4 && !strcmp(out + n - 4, ".obj")) rc = write_obj(r, file, out);
        else if (n > 4 && !strcmp(out + n - 4, ".glb")) rc = write_glb(r, file, out);
        else {
            fprintf(stderr, "plob: export to .obj or .glb\n");
            rc = 2;
        }
    }
    if (rc == 1) fprintf(stderr, "plob: can't write %s\n", out);
    plob_result_free(r);
    plob_program_free(p);
    return rc;
}
