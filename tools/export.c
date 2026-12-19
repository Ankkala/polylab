/* plob export: Wavefront OBJ (+ MTL) and binary glTF (.glb). Both are converted to Y up
 * (x, y, z) -> (x, z, -y) unless --zup is given. Markers become empty nodes in glTF. */
#include "plob_tools.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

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

static int write_obj(plob_result *r, const char *path) {
    plob_mesh m;
    const double *cn = plob_result_corner_normals(r);
    char mtl[1024];
    const char *base;
    FILE *f, *fm;
    int i, k, mat;
    plob_result_mesh(r, &m);
    snprintf(mtl, sizeof mtl, "%.*s.mtl", (int)(strrchr(path, '.') ? strrchr(path, '.') - path : (long)strlen(path)), path);
    base = strrchr(mtl, '/') ? strrchr(mtl, '/') + 1 : mtl;
    f = fopen(path, "w");
    fm = fopen(mtl, "w");
    if (!f || !fm) {
        if (f) fclose(f);
        if (fm) fclose(fm);
        return 1;
    }
    fprintf(f, "# PLOB3D export\nmtllib %s\n", base);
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
    for (mat = 0; mat < m.nmaterials; mat++) {
        int any = 0;
        uint32_t col = material_color(mat);
        for (i = 0; i < m.nfaces; i++) any |= m.face_material[i] == mat;
        if (!any) continue;
        fprintf(fm, "newmtl %s\nKd %.4f %.4f %.4f\n\n", m.materials[mat], ((col >> 16) & 255) / 255.0, ((col >> 8) & 255) / 255.0,
                (col & 255) / 255.0);
        fprintf(f, "usemtl %s\n", m.materials[mat]);
        for (i = 0; i < m.nfaces; i++) {
            if (m.face_material[i] != mat) continue;
            fprintf(f, "f");
            for (k = 0; k < m.face_size[i]; k++) fprintf(f, " %d//%d", m.face_verts[m.face_start[i] + k] + 1, m.face_start[i] + k + 1);
            fprintf(f, "\n");
        }
    }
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
    put(b, tmp, (size_t)n);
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

static int write_glb(plob_result *r, const char *path) {
    plob_mesh m;
    plob_tris t;
    buf bin = {0, 0, 0}, js = {0, 0, 0}, out = {0, 0, 0};
    int i, mat, nprim = 0, nacc = 0, nview = 0;
    double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    size_t off_pos, off_nor, off_idx;
    FILE *f;
    plob_result_mesh(r, &m);
    plob_result_tris(r, &t);
    /* vertex data */
    off_pos = bin.n;
    for (i = 0; i < t.nverts; i++) {
        double p[3];
        int k;
        conv(t.positions + 3 * i, p);
        for (k = 0; k < 3; k++) {
            double x = (double)(float)p[k];
            if (!i || x < lo[k]) lo[k] = x;
            if (!i || x > hi[k]) hi[k] = x;
            put_f32(&bin, p[k]);
        }
    }
    off_nor = bin.n;
    for (i = 0; i < t.nverts; i++) {
        double n[3];
        conv(t.normals + 3 * i, n);
        put_f32(&bin, n[0]);
        put_f32(&bin, n[1]);
        put_f32(&bin, n[2]);
    }
    off_idx = bin.n;
    putf(&js, "{\"asset\":{\"version\":\"2.0\",\"generator\":\"plob (PLOB3D)\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],");
    putf(&js, "\"nodes\":[{\"name\":\"model\",\"mesh\":0");
    if (plob_result_marker_count(r)) {
        putf(&js, ",\"children\":[");
        for (i = 0; i < plob_result_marker_count(r); i++) putf(&js, "%s%d", i ? "," : "", i + 1);
        putf(&js, "]");
    }
    putf(&js, "}");
    for (i = 0; i < plob_result_marker_count(r); i++) {
        plob_marker mk = plob_result_marker(r, i);
        double p[3];
        conv(mk.at, p);
        putf(&js, ",{\"name\":\"%s\",\"translation\":[%.9g,%.9g,%.9g]}", mk.name, p[0], p[1], p[2]);
    }
    putf(&js, "],\"meshes\":[{\"primitives\":[");
    /* accessors: 0 position, 1 normal, then one index accessor per material */
    {
        buf acc = {0, 0, 0}, views = {0, 0, 0}, mats = {0, 0, 0};
        putf(&views, "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu,\"target\":34962}", off_pos, off_nor - off_pos);
        putf(&views, ",{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu,\"target\":34962}", off_nor, off_idx - off_nor);
        nview = 2;
        putf(&acc, "{\"bufferView\":0,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\",\"min\":[%.9g,%.9g,%.9g],\"max\":[%.9g,%.9g,%.9g]}",
             t.nverts, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
        putf(&acc, ",{\"bufferView\":1,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\"}", t.nverts);
        nacc = 2;
        for (mat = 0; mat < m.nmaterials; mat++) {
            size_t start = bin.n;
            int cnt = 0;
            uint32_t col = material_color(mat);
            for (i = 0; i < t.ntris; i++)
                if (m.face_material[t.tri_face[i]] == mat) {
                    put_u32(&bin, (uint32_t)t.indices[3 * i]);
                    put_u32(&bin, (uint32_t)t.indices[3 * i + 1]);
                    put_u32(&bin, (uint32_t)t.indices[3 * i + 2]);
                    cnt += 3;
                }
            if (!cnt) continue;
            putf(&views, ",{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu,\"target\":34963}", start, bin.n - start);
            putf(&acc, ",{\"bufferView\":%d,\"componentType\":5125,\"count\":%d,\"type\":\"SCALAR\"}", nview, cnt);
            putf(&js, "%s{\"attributes\":{\"POSITION\":0,\"NORMAL\":1},\"indices\":%d,\"material\":%d}", nprim ? "," : "", nacc, nprim);
            {
                plob_material mt = plob_result_material(r, mat);
                double cr = mt.defined ? mt.color[0] : ((col >> 16) & 255) / 255.0, cg = mt.defined ? mt.color[1] : ((col >> 8) & 255) / 255.0;
                double cb = mt.defined ? mt.color[2] : (col & 255) / 255.0;
                putf(&mats, "%s{\"name\":\"%s\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[%.4f,%.4f,%.4f,1],\"metallicFactor\":%.4f,\"roughnessFactor\":%.4f}",
                     nprim ? "," : "", m.materials[mat], cr, cg, cb, mt.metallic, mt.roughness);
                if (mt.emit[0] > 0 || mt.emit[1] > 0 || mt.emit[2] > 0) putf(&mats, ",\"emissiveFactor\":[%.4f,%.4f,%.4f]", mt.emit[0], mt.emit[1], mt.emit[2]);
                if (mt.texture) putf(&mats, ",\"extras\":{\"texture\":\"%s\"}", mt.texture);
                putf(&mats, "}");
            }
            nview++;
            nacc++;
            nprim++;
        }
        putf(&js, "]}],\"materials\":[");
        put(&js, mats.d, mats.n);
        putf(&js, "],\"accessors\":[");
        put(&js, acc.d, acc.n);
        putf(&js, "],\"bufferViews\":[");
        put(&js, views.d, views.n);
        putf(&js, "],\"buffers\":[{\"byteLength\":%zu}]}", bin.n);
        free(acc.d);
        free(views.d);
        free(mats.d);
    }
    pad4(&js, ' ');
    pad4(&bin, 0);
    put_u32(&out, 0x46546C67u); /* glTF */
    put_u32(&out, 2);
    put_u32(&out, (uint32_t)(12 + 8 + js.n + 8 + bin.n));
    put_u32(&out, (uint32_t)js.n);
    put_u32(&out, 0x4E4F534Au); /* JSON */
    put(&out, js.d, js.n);
    put_u32(&out, (uint32_t)bin.n);
    put_u32(&out, 0x004E4942u); /* BIN */
    put(&out, bin.d, bin.n);
    f = fopen(path, "wb");
    if (!f || fwrite(out.d, 1, out.n, f) != out.n) {
        if (f) fclose(f);
        return 1;
    }
    fclose(f);
    free(bin.d);
    free(js.d);
    free(out.d);
    printf("wrote %s\n", path);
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
        else file = argv[i];
    }
    if (!file || !out) {
        fprintf(stderr, "usage: plob export FILE -o OUT.obj|OUT.glb [--zup]\n");
        return 2;
    }
    p = load_program(file);
    if (!p) return 1;
    r = plob_run(p, PLOB_ALL_STEPS);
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
        if (n > 4 && !strcmp(out + n - 4, ".obj")) rc = write_obj(r, out);
        else if (n > 4 && !strcmp(out + n - 4, ".glb")) rc = write_glb(r, out);
        else {
            fprintf(stderr, "plob: export to .obj or .glb\n");
            rc = 2;
        }
    }
    plob_result_free(r);
    plob_program_free(p);
    return rc;
}
