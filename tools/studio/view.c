/* The 3D viewport: an orbit camera (Z up), three small shaders (lit, optionally textured surfaces
 * with a back-face tint, screen-space thick lines, round points), GPU meshes for one snapshot (the
 * surface split by texture, the other objects as they are or as a ghost), the ground grid, the axis gizmo and
 * markers. Everything is drawn straight into the window's framebuffer with
 * the viewport restricted to the 3D area, so MSAA applies. */
#include "studio.h"

#include "raymath.h"
#include "rlgl.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FOVY 36.0f

/* ------------------------------------------------------------------ shaders */

/* Surfaces: texcoord = the texture coordinates, texcoord2.x = 1 on selected faces. */
static const char *SURF_VS =
    "#version 330\n"
    "in vec3 vertexPosition;\n"
    "in vec3 vertexNormal;\n"
    "in vec2 vertexTexCoord;\n"
    "in vec2 vertexTexCoord2;\n"
    "in vec4 vertexColor;\n"
    "uniform mat4 mvp;\n"
    "uniform float depthBias;\n"
    "uniform vec3 uvRow0;\n"
    "uniform vec3 uvRow1;\n"
    "out vec3 vNormal;\n"
    "out vec4 vColor;\n"
    "out vec2 vUV;\n"
    "out float vSel;\n"
    "void main() {\n"
    "    vNormal = vertexNormal;\n"
    "    vColor = vertexColor;\n"
    "    vUV = vec2(dot(uvRow0, vec3(vertexTexCoord, 1.0)), dot(uvRow1, vec3(vertexTexCoord, 1.0)));\n"
    "    vSel = vertexTexCoord2.x;\n"
    "    gl_Position = mvp * vec4(vertexPosition, 1.0);\n"
    "    gl_Position.z += depthBias * gl_Position.w;\n"
    "}\n";

/* Textured faces take their base color from the texture and are lit like the others. alphaMode
 * says what the texture's alpha does: 0 nothing (opaque materials), 1 cut out below 0.5 (cutout),
 * 2 and 3 the two passes of a blend material (the opaque texels, then the translucent ones), 4
 * additive (unlit, added to what is behind with the blend mode, last).
 * Selected textured faces keep their texture under a tint, crossed by solid stripes of the
 * selection color, so the selection reads on any image. Ghosts (the other objects) are a pale,
 * translucent gray, pushed back in depth (depthBias in SURF_VS) so they lose ties to the shown
 * object: a detail object made from a copy of it lies in the same planes. Back faces lose depth ties to front faces (backBias), so a two-sided card
 * made of two faces back to back shows its front face from either side. */
static const char *SURF_FS =
    "#version 330\n"
    "in vec3 vNormal;\n"
    "in vec4 vColor;\n"
    "in vec2 vUV;\n"
    "in float vSel;\n"
    "uniform sampler2D texture0;\n"
    "uniform vec4 colDiffuse;\n"
    "uniform vec3 keyDir;\n"
    "uniform vec3 fillDir;\n"
    "uniform vec3 viewDir;\n"
    "uniform vec3 selColor;\n"
    "uniform vec3 backColor;\n"
    "uniform vec4 flatColor;\n"
    "uniform float alpha;\n"
    "uniform float useTex;\n"
    "uniform float ghost;\n"
    "uniform float stripe;\n"
    "uniform float alphaMode;\n"
    "uniform float backBias;\n"
    "out vec4 finalColor;\n"
    "void main() {\n"
    "    gl_FragDepth = gl_FragCoord.z + (gl_FrontFacing ? 0.0 : backBias);\n"
    "    if (flatColor.a > 0.0) { finalColor = flatColor; return; }\n"
    "    vec3 n = normalize(vNormal);\n"
    "    bool back = !gl_FrontFacing;\n"
    "    if (back) n = -n;\n"
    "    float key = max(dot(n, keyDir), 0.0);\n"
    "    float fill = max(dot(n, fillDir), 0.0);\n"
    "    float sky = 0.5 + 0.5 * n.z;\n"
    "    float spec = pow(max(dot(n, normalize(keyDir + viewDir)), 0.0), 40.0);\n"
    "    float light = 0.26 + 0.16 * sky + 0.58 * key + 0.14 * fill;\n"
    "    vec3 c;\n"
    "    if (ghost > 0.5) {\n"
    "        c = vec3(0.78, 0.82, 0.88) * (0.5 + 0.5 * light);\n"
    "        finalColor = vec4(min(c, vec3(1.0)), alpha);\n"
    "        return;\n"
    "    }\n"
    "    vec3 base = vColor.rgb * colDiffuse.rgb;\n"
    "    float a = 1.0;\n"
    "    if (useTex > 0.5) {\n"
    "        vec4 t = texture(texture0, vUV);\n"
    "        if (alphaMode > 0.5 && alphaMode < 1.5 && t.a < 0.5) discard;\n"
    "        if (alphaMode > 1.5 && alphaMode < 2.5 && t.a < 0.996) discard;\n"
    "        if (alphaMode > 2.5 && alphaMode < 3.5 && (t.a >= 0.996 || t.a < 0.004)) discard;\n"
    "        if (alphaMode > 2.5 && alphaMode < 3.5) a = t.a;\n"
    "        if (alphaMode > 3.5) { finalColor = vec4(t.rgb * base * alpha, 1.0); return; }\n"
    "        base = t.rgb * base;\n"
    "    }\n"
    "    if (vSel > 0.5) {\n"
    "        vec3 sc = selColor * (0.62 + 0.42 * key + 0.08 * fill) + vec3(0.10) * spec;\n"
    "        if (useTex > 0.5) {\n"
    "            float s = mod(gl_FragCoord.x + gl_FragCoord.y, stripe);\n"
    "            c = s < stripe * 0.28 ? sc : mix(base * light, sc, 0.42);\n"
    "        } else c = sc;\n"
    "        if (back) c = mix(c, backColor, 0.35);\n"
    "    } else {\n"
    "        c = base * light + vec3(0.07) * spec;\n"
    "        if (back) c = mix(c, backColor * (0.55 + 0.45 * key), 0.68);\n"
    "    }\n"
    "    finalColor = vec4(min(c, vec3(1.0)), alpha * a);\n"
    "}\n";

/* Thick lines: each segment is a quad of six vertices. The vertex's own end is vertexPosition,
 * the other end vertexNormal; texcoord.x is the side (-1/+1), texcoord.y which end (0 = a). The
 * quad is widened in screen space, so widths are in framebuffer pixels at any distance. */
static const char *LINE_VS =
    "#version 330\n"
    "in vec3 vertexPosition;\n"
    "in vec3 vertexNormal;\n"
    "in vec2 vertexTexCoord;\n"
    "in vec4 vertexColor;\n"
    "uniform mat4 mvp;\n"
    "uniform vec2 viewport;\n"
    "uniform float width;\n"
    "uniform float depthBias;\n"
    "uniform float caps;\n"
    "out vec4 vColor;\n"
    "out float vDist;\n"
    "void main() {\n"
    "    vec4 p = mvp * vec4(vertexPosition, 1.0);\n"
    "    vec4 q = mvp * vec4(vertexNormal, 1.0);\n"
    "    const float eps = 1e-5;\n"
    "    if (p.w < eps) {\n"
    "        if (q.w < eps) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); vColor = vec4(0.0); vDist = 0.0; return; }\n"
    "        p = mix(p, q, (eps - p.w) / (q.w - p.w));\n"
    "    } else if (q.w < eps) {\n"
    "        q = mix(q, p, (eps - q.w) / (p.w - q.w));\n"
    "    }\n"
    "    vec2 ps = p.xy / p.w * viewport * 0.5;\n"
    "    vec2 qs = q.xy / q.w * viewport * 0.5;\n"
    "    vec2 d = vertexTexCoord.y < 0.5 ? qs - ps : ps - qs;\n"
    "    float len = length(d);\n"
    "    vec2 dir = len > 1e-4 ? d / len : vec2(1.0, 0.0);\n"
    "    vec2 nrm = vec2(-dir.y, dir.x);\n"
    "    float hw = width * 0.5 + 1.0;\n"
    "    vec2 off = nrm * vertexTexCoord.x * hw + dir * (vertexTexCoord.y < 0.5 ? -1.0 : 1.0) * caps * width * 0.5;\n"
    "    p.xy += off / (viewport * 0.5) * p.w;\n"
    "    p.z -= depthBias * p.w;\n"
    "    gl_Position = p;\n"
    "    vColor = vertexColor;\n"
    "    vDist = vertexTexCoord.x * hw;\n"
    "}\n";

static const char *LINE_FS =
    "#version 330\n"
    "in vec4 vColor;\n"
    "in float vDist;\n"
    "uniform vec4 colDiffuse;\n"
    "uniform float width;\n"
    "out vec4 finalColor;\n"
    "void main() {\n"
    "    float a = clamp(width * 0.5 + 0.5 - abs(vDist), 0.0, 1.0);\n"
    "    finalColor = vec4(vColor.rgb * colDiffuse.rgb, vColor.a * colDiffuse.a * a);\n"
    "}\n";

/* Round dots with a dark rim: a screen-space quad per point (texcoord = corner, -1..1). */
static const char *POINT_VS =
    "#version 330\n"
    "in vec3 vertexPosition;\n"
    "in vec2 vertexTexCoord;\n"
    "in vec4 vertexColor;\n"
    "uniform mat4 mvp;\n"
    "uniform vec2 viewport;\n"
    "uniform float size;\n"
    "uniform float depthBias;\n"
    "out vec2 vCorner;\n"
    "out vec4 vColor;\n"
    "void main() {\n"
    "    vec4 p = mvp * vec4(vertexPosition, 1.0);\n"
    "    float r = size * 0.5 + 1.0;\n"
    "    if (p.w <= 1e-5) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); vCorner = vec2(0.0); vColor = vec4(0.0); return; }\n"
    "    p.xy += vertexTexCoord * r / (viewport * 0.5) * p.w;\n"
    "    p.z -= depthBias * p.w;\n"
    "    gl_Position = p;\n"
    "    vCorner = vertexTexCoord * r;\n"
    "    vColor = vertexColor;\n"
    "}\n";

static const char *POINT_FS =
    "#version 330\n"
    "in vec2 vCorner;\n"
    "in vec4 vColor;\n"
    "uniform vec4 colDiffuse;\n"
    "uniform float size;\n"
    "uniform float rim;\n"
    "out vec4 finalColor;\n"
    "void main() {\n"
    "    float r = length(vCorner);\n"
    "    float R = size * 0.5;\n"
    "    float a = clamp(R + 0.5 - r, 0.0, 1.0);\n"
    "    if (a <= 0.0) discard;\n"
    "    float t = clamp(r - (R - rim) + 0.5, 0.0, 1.0);\n"
    "    vec3 c = mix(vColor.rgb * colDiffuse.rgb, vec3(0.08, 0.05, 0.03), t);\n"
    "    finalColor = vec4(c, a * colDiffuse.a);\n"
    "}\n";

static struct {
    int ok;
    Material surf, line, point;
    Texture2D white_tex; /* the material's default diffuse map */
    int s_key, s_fill, s_view, s_sel, s_back, s_flat, s_alpha, s_tex, s_ghost, s_stripe, s_amode, s_bbias, s_dbias, s_uv0, s_uv1;
    int l_viewport, l_width, l_bias, l_caps;
    int p_viewport, p_size, p_bias, p_rim;
} V;

static Material make_material(const char *vs, const char *fs) {
    Material m = LoadMaterialDefault();
    m.shader = LoadShaderFromMemory(vs, fs);
    return m;
}

void view_init(void) {
    V.surf = make_material(SURF_VS, SURF_FS);
    V.line = make_material(LINE_VS, LINE_FS);
    V.point = make_material(POINT_VS, POINT_FS);
    V.s_key = GetShaderLocation(V.surf.shader, "keyDir");
    V.s_fill = GetShaderLocation(V.surf.shader, "fillDir");
    V.s_view = GetShaderLocation(V.surf.shader, "viewDir");
    V.s_sel = GetShaderLocation(V.surf.shader, "selColor");
    V.s_back = GetShaderLocation(V.surf.shader, "backColor");
    V.s_flat = GetShaderLocation(V.surf.shader, "flatColor");
    V.s_alpha = GetShaderLocation(V.surf.shader, "alpha");
    V.s_tex = GetShaderLocation(V.surf.shader, "useTex");
    V.s_ghost = GetShaderLocation(V.surf.shader, "ghost");
    V.s_stripe = GetShaderLocation(V.surf.shader, "stripe");
    V.s_amode = GetShaderLocation(V.surf.shader, "alphaMode");
    V.s_bbias = GetShaderLocation(V.surf.shader, "backBias");
    V.s_dbias = GetShaderLocation(V.surf.shader, "depthBias");
    V.s_uv0 = GetShaderLocation(V.surf.shader, "uvRow0");
    V.s_uv1 = GetShaderLocation(V.surf.shader, "uvRow1");
    V.white_tex = V.surf.maps[MATERIAL_MAP_DIFFUSE].texture;
    V.l_viewport = GetShaderLocation(V.line.shader, "viewport");
    V.l_width = GetShaderLocation(V.line.shader, "width");
    V.l_bias = GetShaderLocation(V.line.shader, "depthBias");
    V.l_caps = GetShaderLocation(V.line.shader, "caps");
    V.p_viewport = GetShaderLocation(V.point.shader, "viewport");
    V.p_size = GetShaderLocation(V.point.shader, "size");
    V.p_bias = GetShaderLocation(V.point.shader, "depthBias");
    V.p_rim = GetShaderLocation(V.point.shader, "rim");
    V.ok = V.surf.shader.id > 0 && V.line.shader.id > 0 && V.point.shader.id > 0 &&
           V.surf.shader.id != rlGetShaderIdDefault() && V.line.shader.id != rlGetShaderIdDefault();
    if (!V.ok) TraceLog(LOG_ERROR, "plob-studio: shaders failed to compile");
}

void view_shutdown(void) {
    V.surf.maps[MATERIAL_MAP_DIFFUSE].texture = V.white_tex;
    UnloadMaterial(V.surf);
    UnloadMaterial(V.line);
    UnloadMaterial(V.point);
}

/* ------------------------------------------------------------------ camera */

void cam_reset(vcam *c) {
    memset(c, 0, sizeof *c);
    c->target = (Vector3){0, 0, 0.4f};
    c->yaw = -58;
    c->pitch = 22;
    c->dist = 3;
}

static void cam_basis(const vcam *c, Vector3 *to_eye, Vector3 *up) {
    float y = c->yaw * DEG2RAD, p = c->pitch * DEG2RAD;
    *to_eye = (Vector3){cosf(p) * cosf(y), cosf(p) * sinf(y), sinf(p)};
    *up = (Vector3){-sinf(p) * cosf(y), -sinf(p) * sinf(y), cosf(p)};
}

void cam_frame(vcam *c, const float bmin[3], const float bmax[3], float aspect, float min_r) {
    Vector3 lo = {bmin[0], bmin[1], bmin[2]}, hi = {bmax[0], bmax[1], bmax[2]};
    float r = Vector3Distance(lo, hi) * 0.5f, half = FOVY * 0.5f * DEG2RAD;
    if (r < min_r) r = min_r;
    if (r < 0.02f) r = 0.02f;
    if (aspect < 1) half = atanf(tanf(half) * aspect);
    c->target = Vector3Scale(Vector3Add(lo, hi), 0.5f);
    c->dist = r / sinf(half) * 1.06f;
}

void cam_axis_view(vcam *c, int which) {
    c->pitch = 0;
    switch (which) {
    case 1: c->yaw = -90; c->name = "Front"; break;
    case -1: c->yaw = 90; c->name = "Back"; break;
    case 3: c->yaw = 0; c->name = "Right"; break;
    case -3: c->yaw = 180; c->name = "Left"; break;
    case 7: c->yaw = -90; c->pitch = 90; c->name = "Top"; break;
    case -7: c->yaw = -90; c->pitch = -90; c->name = "Bottom"; break;
    default: return;
    }
    if (!c->ortho) {
        c->ortho = 1;
        c->auto_ortho = 1;
    }
}

void cam_orbit(vcam *c, float dx, float dy) {
    c->yaw -= dx * 0.35f;
    c->pitch += dy * 0.35f;
    if (c->pitch > 90) c->pitch = 90;
    if (c->pitch < -90) c->pitch = -90;
    while (c->yaw > 180) c->yaw -= 360;
    while (c->yaw <= -180) c->yaw += 360;
    c->name = NULL;
    if (c->auto_ortho) {
        c->ortho = 0;
        c->auto_ortho = 0;
    }
}

void cam_pan(vcam *c, const vframe *f, float dx, float dy) {
    float k = 2.0f * f->half_h / (f->rect.height > 1 ? f->rect.height : 1);
    c->target = Vector3Add(c->target, Vector3Add(Vector3Scale(f->right, -dx * k), Vector3Scale(f->up, dy * k)));
}

void cam_zoom(vcam *c, const vframe *f, float steps, Vector2 mouse) {
    float s = powf(0.87f, steps), nx, ny;
    Vector3 p;
    if (c->dist * s < 1e-3f) s = 1e-3f / c->dist;
    if (c->dist * s > 1e4f) s = 1e4f / c->dist;
    nx = (mouse.x - f->rect.x) / f->rect.width * 2 - 1;
    ny = 1 - (mouse.y - f->rect.y) / f->rect.height * 2;
    p = Vector3Add(c->target, Vector3Add(Vector3Scale(f->right, nx * f->half_h * f->aspect), Vector3Scale(f->up, ny * f->half_h)));
    c->target = Vector3Add(p, Vector3Scale(Vector3Subtract(c->target, p), s));
    c->dist *= s;
}

/* Bounds of everything drawn: the shown object and the other objects. */
static int all_bounds(const snapshot *s, float lo[3], float hi[3]) {
    int k, has = 0;
    if (!s) return 0;
    if (s->has_bounds) {
        memcpy(lo, s->bmin, sizeof(float) * 3);
        memcpy(hi, s->bmax, sizeof(float) * 3);
        has = 1;
    }
    if (s->has_ghost_bounds)
        for (k = 0; k < 3; k++) {
            if (!has || s->gmin[k] < lo[k]) lo[k] = s->gmin[k];
            if (!has || s->gmax[k] > hi[k]) hi[k] = s->gmax[k];
        }
    return has || s->has_ghost_bounds;
}

static float scene_extent(const vcam *c, const snapshot *s) {
    float e = 2, bl[3], bh[3];
    if (all_bounds(s, bl, bh)) {
        Vector3 lo = {bl[0], bl[1], bl[2]}, hi = {bh[0], bh[1], bh[2]};
        Vector3 mid = Vector3Scale(Vector3Add(lo, hi), 0.5f);
        e = Vector3Distance(lo, hi) * 0.5f + Vector3Distance(mid, c->target) + 1;
    }
    return e;
}

vframe cam_resolve(const vcam *c, Rectangle rect, const snapshot *s) {
    vframe f;
    Vector3 to_eye, up;
    float ext = scene_extent(c, s), near, far;
    memset(&f, 0, sizeof f);
    f.rect = rect;
    f.aspect = rect.height > 1 ? rect.width / rect.height : 1;
    cam_basis(c, &to_eye, &up);
    f.fwd = Vector3Negate(to_eye);
    f.up = up;
    f.right = Vector3Normalize(Vector3CrossProduct(f.fwd, up));
    f.half_h = c->dist * tanf(FOVY * 0.5f * DEG2RAD);
    if (!c->ortho) {
        f.eye = Vector3Add(c->target, Vector3Scale(to_eye, c->dist));
        near = c->dist * 0.01f;
        far = c->dist * 3 + ext * 4 + 100;
        f.znear = near;
        f.zfar = far;
        f.proj = MatrixPerspective(FOVY * DEG2RAD, f.aspect, near, far);
    } else {
        float back = c->dist + ext * 2 + 10;
        f.eye = Vector3Add(c->target, Vector3Scale(to_eye, back));
        near = 0.01f;
        far = back + ext * 4 + 10;
        f.znear = near;
        f.zfar = far;
        f.proj = MatrixOrtho(-f.half_h * f.aspect, f.half_h * f.aspect, -f.half_h, f.half_h, near, far);
    }
    f.view = MatrixLookAt(f.eye, c->target, up);
    return f;
}

static Vector4 xform(Matrix m, Vector4 v) {
    Vector4 o;
    o.x = m.m0 * v.x + m.m4 * v.y + m.m8 * v.z + m.m12 * v.w;
    o.y = m.m1 * v.x + m.m5 * v.y + m.m9 * v.z + m.m13 * v.w;
    o.z = m.m2 * v.x + m.m6 * v.y + m.m10 * v.z + m.m14 * v.w;
    o.w = m.m3 * v.x + m.m7 * v.y + m.m11 * v.z + m.m15 * v.w;
    return o;
}

Vector2 vframe_project(const vframe *f, Vector3 p, int *visible) {
    Vector4 c = xform(f->proj, xform(f->view, (Vector4){p.x, p.y, p.z, 1}));
    Vector2 o = {0, 0};
    *visible = 0;
    if (c.w <= 1e-6f) return o;
    c.x /= c.w;
    c.y /= c.w;
    c.z /= c.w;
    o.x = f->rect.x + (c.x * 0.5f + 0.5f) * f->rect.width;
    o.y = f->rect.y + (0.5f - c.y * 0.5f) * f->rect.height;
    *visible = c.z >= -1 && c.z <= 1;
    return o;
}

/* World units per logical pixel at a point. */
static float world_per_px(const vframe *f, const vcam *c, Vector3 p) {
    float h = f->half_h;
    if (!c->ortho) {
        float d = Vector3DotProduct(Vector3Subtract(p, f->eye), f->fwd);
        h = (d > 1e-4f ? d : 1e-4f) * tanf(FOVY * 0.5f * DEG2RAD);
    }
    return 2 * h / (f->rect.height > 1 ? f->rect.height : 1);
}

/* ------------------------------------------------------------------ GPU meshes */

static Mesh upload(int nv, float *pos, float *nrm, float *tc, float *tc2, unsigned char *col) {
    Mesh m;
    memset(&m, 0, sizeof m);
    m.vertexCount = nv;
    m.triangleCount = nv / 3;
    m.vertices = pos;
    m.normals = nrm;
    m.texcoords = tc;
    m.texcoords2 = tc2;
    m.colors = col;
    UploadMesh(&m, false);
    /* the GPU has the data now; the CPU arrays are ours to free */
    m.vertices = NULL;
    m.normals = NULL;
    m.texcoords = NULL;
    m.texcoords2 = NULL;
    m.colors = NULL;
    return m;
}

static unsigned char *white(int nv) {
    unsigned char *c = (unsigned char *)malloc((size_t)nv * 4 + 1);
    memset(c, 255, (size_t)nv * 4);
    return c;
}

static Mesh mesh_tris(const float *pos, const float *nrm, const float *sel, const float *uv, const unsigned char *col, int nv,
                      int selected) {
    float *p = (float *)malloc(sizeof(float) * 3 * (size_t)nv + 1);
    float *n = (float *)calloc((size_t)nv * 3 + 1, sizeof(float));
    float *t = (float *)calloc((size_t)nv * 2 + 1, sizeof(float));
    float *t2 = (float *)calloc((size_t)nv * 2 + 1, sizeof(float));
    unsigned char *c = col ? (unsigned char *)malloc((size_t)nv * 4 + 1) : white(nv);
    Mesh m;
    int i;
    memcpy(p, pos, sizeof(float) * 3 * (size_t)nv);
    if (nrm) memcpy(n, nrm, sizeof(float) * 3 * (size_t)nv);
    if (uv) memcpy(t, uv, sizeof(float) * 2 * (size_t)nv);
    if (sel) memcpy(t2, sel, sizeof(float) * 2 * (size_t)nv);
    else if (selected)
        for (i = 0; i < nv; i++) t2[2 * i] = 1;
    if (col) memcpy(c, col, (size_t)nv * 4);
    m = upload(nv, p, n, t, t2, c);
    free(p);
    free(n);
    free(t);
    free(t2);
    free(c);
    return m;
}

static Mesh mesh_lines(const float *seg, int nseg) {
    static const float corner[6][2] = {{-1, 0}, {-1, 1}, {1, 1}, {-1, 0}, {1, 1}, {1, 0}};
    int nv = nseg * 6, i, k;
    float *p = (float *)malloc(sizeof(float) * 3 * (size_t)nv + 1);
    float *o = (float *)malloc(sizeof(float) * 3 * (size_t)nv + 1);
    float *t = (float *)malloc(sizeof(float) * 2 * (size_t)nv + 1);
    unsigned char *c = white(nv);
    Mesh m;
    for (i = 0; i < nseg; i++) {
        const float *a = seg + 6 * i, *b = a + 3;
        for (k = 0; k < 6; k++) {
            int v = 6 * i + k, end = corner[k][1] > 0.5f;
            memcpy(p + 3 * v, end ? b : a, sizeof(float) * 3);
            memcpy(o + 3 * v, end ? a : b, sizeof(float) * 3);
            t[2 * v] = corner[k][0];
            t[2 * v + 1] = corner[k][1];
        }
    }
    m = upload(nv, p, o, t, NULL, c);
    free(p);
    free(o);
    free(t);
    free(c);
    return m;
}

static Mesh mesh_points(const float *pts, int npts) {
    static const float corner[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    int nv = npts * 6, i, k;
    float *p = (float *)malloc(sizeof(float) * 3 * (size_t)nv + 1);
    float *t = (float *)malloc(sizeof(float) * 2 * (size_t)nv + 1);
    float *n = (float *)calloc((size_t)nv * 3 + 1, sizeof(float));
    unsigned char *c = white(nv);
    Mesh m;
    for (i = 0; i < npts; i++)
        for (k = 0; k < 6; k++) {
            int v = 6 * i + k;
            memcpy(p + 3 * v, pts + 3 * i, sizeof(float) * 3);
            t[2 * v] = corner[k][0];
            t[2 * v + 1] = corner[k][1];
        }
    m = upload(nv, p, n, t, NULL, c);
    free(p);
    free(t);
    free(n);
    free(c);
    return m;
}

enum { G_SEL_SURF, G_DIAG_SURF, G_EDGE, G_WIRE, G_LOOSE, G_SEL_EDGE, G_SEL_FEDGE, G_DIAG_EDGE, G_SEL_VERT, G_DIAG_VERT, G_GHOST,
       G_GHOST_EDGE, G_HELPER, G_HELPER_EDGE };

void gpu_scene_free(gpu_scene *g) {
    Mesh *all[] = {&g->sel_surf, &g->diag_surf, &g->edge, &g->wire, &g->loose, &g->sel_edge, &g->sel_fedge,
                   &g->diag_edge, &g->sel_vert, &g->diag_vert, &g->ghost, &g->ghost_edge, &g->helper, &g->helper_edge};
    int i;
    for (i = 0; i < (int)(sizeof all / sizeof all[0]); i++)
        if (g->has[i]) UnloadMesh(*all[i]);
    for (i = 0; i < g->ngroups; i++) {
        UnloadMesh(g->group[i]);
        if (g->group_ftex) free(g->group_ftex[i]);
    }
    free(g->group_ftex);
    free(g->group_layer);
    free(g->group);
    free(g->group_tex);
    free(g->group_alpha);
    memset(g, 0, sizeof *g);
}

void gpu_scene_upload(gpu_scene *g, const snapshot *s) {
    int i, n = s->ngroups + s->nogroups;
    gpu_scene_free(g);
    g->valid = 1;
    g->gen = s->gen;
    g->step = s->step;
    g->group = (Mesh *)calloc((size_t)n + 1, sizeof(Mesh));
    g->group_tex = (int *)calloc((size_t)n + 1, sizeof(int));
    g->group_alpha = (int *)calloc((size_t)n + 1, sizeof(int));
    g->group_ftex = (int **)calloc((size_t)n + 1, sizeof(int *));
    g->group_layer = (int *)calloc((size_t)n + 1, sizeof(int));
    if (!g->group || !g->group_tex || !g->group_alpha || !g->group_ftex || !g->group_layer) abort();
    for (i = 0; i < n; i++) {
        const sgroup *G = &s->groups[i];
        const stex *tx = G->tex >= 0 && G->tex < s->ntex ? &s->texs[G->tex] : NULL;
        g->group[i] = mesh_tris(s->tpos + 3 * G->first, s->tnrm + 3 * G->first, s->tsel + 2 * G->first, s->tuv + 2 * G->first,
                                s->tcol + 4 * G->first, G->count, 0);
        g->group_tex[i] = tx ? tex_acquire(tx->path, tx->baked, tx->alpha != STEX_OPAQUE, tx->key) : -1;
        g->group_alpha[i] = tx ? tx->alpha : STEX_OPAQUE;
        if (tx && tx->nframes) {
            int k;
            g->group_ftex[i] = (int *)malloc(sizeof(int) * (size_t)tx->nframes);
            if (!g->group_ftex[i]) abort();
            for (k = 0; k < tx->nframes; k++)
                g->group_ftex[i][k] = tx->frames[k].path ? tex_acquire(tx->frames[k].path, tx->frames[k].baked, tx->alpha != STEX_OPAQUE, tx->frames[k].key) : -1;
        }
    }
    g->ngroups = n;
    g->nown = s->ngroups;
    if ((g->has[G_SEL_SURF] = s->nsel_tv > 0)) g->sel_surf = mesh_tris(s->sel_tpos, s->sel_tnrm, NULL, NULL, NULL, s->nsel_tv, 1);
    if ((g->has[G_DIAG_SURF] = s->ndiag_face_tv > 0)) g->diag_surf = mesh_tris(s->diag_tpos, NULL, NULL, NULL, NULL, s->ndiag_face_tv, 0);
    if ((g->has[G_EDGE] = s->nedge > 0)) g->edge = mesh_lines(s->edge, s->nedge);
    if ((g->has[G_WIRE] = s->nwire > 0)) g->wire = mesh_lines(s->wire, s->nwire);
    if ((g->has[G_LOOSE] = s->nloose > 0)) g->loose = mesh_lines(s->loose, s->nloose);
    if ((g->has[G_SEL_EDGE] = s->nsel_edge > 0)) g->sel_edge = mesh_lines(s->sel_edge, s->nsel_edge);
    if ((g->has[G_SEL_FEDGE] = s->nsel_fedge > 0)) g->sel_fedge = mesh_lines(s->sel_fedge, s->nsel_fedge);
    if ((g->has[G_DIAG_EDGE] = s->ndiag_edge > 0)) g->diag_edge = mesh_lines(s->diag_edge, s->ndiag_edge);
    if ((g->has[G_SEL_VERT] = s->nsel_vert > 0)) g->sel_vert = mesh_points(s->sel_vert, s->nsel_vert);
    if ((g->has[G_DIAG_VERT] = s->ndiag_vert > 0)) g->diag_vert = mesh_points(s->diag_vert, s->ndiag_vert);
    if ((g->has[G_GHOST] = s->nsolid_tv > 0)) g->ghost = mesh_tris(s->ghost_tpos, s->ghost_tnrm, NULL, NULL, NULL, s->nsolid_tv, 0);
    if ((g->has[G_GHOST_EDGE] = s->nsolid_edge > 0)) g->ghost_edge = mesh_lines(s->ghost_edge, s->nsolid_edge);
    if ((g->has[G_HELPER] = s->nghost_tv > s->nsolid_tv))
        g->helper = mesh_tris(s->ghost_tpos + 3 * s->nsolid_tv, s->ghost_tnrm + 3 * s->nsolid_tv, NULL, NULL, NULL, s->nghost_tv - s->nsolid_tv, 0);
    if ((g->has[G_HELPER_EDGE] = s->nghost_edge > s->nsolid_edge))
        g->helper_edge = mesh_lines(s->ghost_edge + 6 * s->nsolid_edge, s->nghost_edge - s->nsolid_edge);
}

/* ------------------------------------------------------------------ drawing */

static void set_vec3(Shader sh, int loc, Vector3 v) { SetShaderValue(sh, loc, &v, SHADER_UNIFORM_VEC3); }
static void set_float(Shader sh, int loc, float v) { SetShaderValue(sh, loc, &v, SHADER_UNIFORM_FLOAT); }

static Vector3 color3(Color c) { return (Vector3){c.r / 255.0f, c.g / 255.0f, c.b / 255.0f}; }

/* tex_slot >= 0: textured with that cache slot's image, its alpha used as amode says (0 not at
 * all, see SURF_FS); ghost: the other objects' look. */
static void draw_surface_ex(Mesh m, float alpha, Vector4 flat, int tex_slot, int amode, int ghost) {
    set_float(V.surf.shader, V.s_alpha, alpha);
    set_float(V.surf.shader, V.s_amode, tex_slot >= 0 ? (float)amode : 0.0f);
    set_float(V.surf.shader, V.s_tex, tex_slot >= 0 ? 1.0f : 0.0f);
    set_float(V.surf.shader, V.s_ghost, ghost ? 1.0f : 0.0f);
    SetShaderValue(V.surf.shader, V.s_flat, &flat, SHADER_UNIFORM_VEC4);
    V.surf.maps[MATERIAL_MAP_DIFFUSE].color = WHITE;
    V.surf.maps[MATERIAL_MAP_DIFFUSE].texture = tex_slot >= 0 ? tex_texture(tex_slot) : V.white_tex;
    DrawMesh(m, V.surf, MatrixIdentity());
    V.surf.maps[MATERIAL_MAP_DIFFUSE].texture = V.white_tex;
}

static void draw_surface(Mesh m, float alpha, Vector4 flat) { draw_surface_ex(m, alpha, flat, -1, 0, 0); }

static void set_uv(const double *m) {
    static const double id[6] = {1, 0, 0, 0, 1, 0};
    Vector3 r0, r1;
    if (!m) m = id;
    r0 = (Vector3){(float)m[0], (float)m[1], (float)m[2]};
    r1 = (Vector3){(float)m[3], (float)m[4], (float)m[5]};
    SetShaderValue(V.surf.shader, V.s_uv0, &r0, SHADER_UNIFORM_VEC3);
    SetShaderValue(V.surf.shader, V.s_uv1, &r1, SHADER_UNIFORM_VEC3);
}

/* A group at time t (seconds): its texture slot, with its material's UV transform set (spec
 * material.animate: a scroll, or the frame whose span holds t mod the loop). */
static int group_at(const gpu_scene *g, const snapshot *s, int i, double t) {
    const stex *tx = s && s->gen == g->gen && i < s->ngroups + s->nogroups && s->groups[i].tex >= 0 ? &s->texs[s->groups[i].tex] : NULL;
    double m[6] = {1, 0, 0, 0, 1, 0};
    int slot = g->group_tex[i], k;
    if (tx && tx->anim == PLOB_ANIM_SCROLL) { /* the texture repeats: the offset mod 1 keeps floats exact */
        m[2] = fmod(tx->scroll[0] * t, 1.0);
        m[5] = fmod(tx->scroll[1] * t, 1.0);
    } else if (tx && tx->nframes) {
        double at = fmod(t, tx->period);
        for (k = tx->nframes - 1; k > 0 && tx->frames[k].start > at; k--) {
        }
        memcpy(m, tx->frames[k].m, sizeof m);
        if (g->group_ftex[i] && g->group_ftex[i][k] >= 0) slot = g->group_ftex[i][k];
        if (tx->frames[k].layer != g->group_layer[i] && tx->frames[k].layer < s->nuvl) { /* the frame shows another UV layer */
            const sgroup *G = &s->groups[i];
            const float *uv = tx->frames[k].layer ? s->tuvl[tx->frames[k].layer] : s->tuv;
            UpdateMeshBuffer(g->group[i], 1, uv + 2 * G->first, (int)(sizeof(float) * 2 * (size_t)G->count), 0);
            g->group_layer[i] = tx->frames[k].layer;
        }
    }
    set_uv(m);
    return slot;
}

/* The other objects' groups a hair behind: where they coincide with the current object, it wins. */
static void push_others(const gpu_scene *g, int i, float push) { set_float(V.surf.shader, V.s_dbias, i >= g->nown ? push : 0); }

static void draw_lines(Mesh m, Color c, float width_px, float bias, int caps) {
    set_float(V.line.shader, V.l_width, width_px);
    set_float(V.line.shader, V.l_bias, bias);
    set_float(V.line.shader, V.l_caps, caps ? 1.0f : 0.0f);
    V.line.maps[MATERIAL_MAP_DIFFUSE].color = c;
    DrawMesh(m, V.line, MatrixIdentity());
}

static void draw_points(Mesh m, Color c, float size_px, float rim_px, float bias) {
    set_float(V.point.shader, V.p_size, size_px);
    set_float(V.point.shader, V.p_rim, rim_px);
    set_float(V.point.shader, V.p_bias, bias);
    V.point.maps[MATERIAL_MAP_DIFFUSE].color = c;
    DrawMesh(m, V.point, MatrixIdentity());
}

/* Depth bias in NDC that pulls a line toward the eye by about 'frac' of the view distance at the
 * target (perspective depth is 1/z, so with near = dist/100 that is a constant 0.02 * frac). */
static float depth_bias(const vcam *c, const vframe *f, float frac) {
    if (!c->ortho) return 2.0f * f->znear * frac / c->dist;
    return 2.0f * frac * c->dist / (f->zfar - f->znear);
}

/* A grid line in the plane of axes u and v, split into pieces that fade out toward the edge. */
static void grid_line(int u, int v, float a0, float b0, float a1, float b1, float ext, Color c, int fade) {
    int k, n = fade ? 24 : 1;
    for (k = 0; k < n; k++) {
        float t0 = (float)k / n, t1 = (float)(k + 1) / n, p[3] = {0, 0, 0}, q[3] = {0, 0, 0};
        float ma = a0 + (a1 - a0) * (t0 + t1) * 0.5f, mb = b0 + (b1 - b0) * (t0 + t1) * 0.5f;
        float r = sqrtf(ma * ma + mb * mb) / ext, alpha = 1;
        if (fade) alpha = r < 0.55f ? 1 : r > 1 ? 0 : 1 - (r - 0.55f) / 0.45f;
        if (alpha <= 0) continue;
        p[u] = a0 + (a1 - a0) * t0;
        p[v] = b0 + (b1 - b0) * t0;
        q[u] = a0 + (a1 - a0) * t1;
        q[v] = b0 + (b1 - b0) * t1;
        rlColor4ub(c.r, c.g, c.b, (unsigned char)(c.a * alpha));
        rlVertex3f(p[0], p[1], p[2]);
        rlVertex3f(q[0], q[1], q[2]);
    }
}

/* The ground grid (XY, Z up), or for an axis-aligned orthographic view the grid in the view
 * plane through the origin (XZ for front/back, YZ for left/right). 0.1 m and 1 m lines. */
static void draw_grid(const vframe *f, const vcam *c, const snapshot *s, int u, int v, int fade) {
    static const Color axis[3] = {{232, 88, 80, 170}, {120, 190, 80, 170}, {90, 140, 240, 170}};
    float ext = 2, px_per_m, step, reach;
    int i, n;
    float tu = u == 0 ? c->target.x : u == 1 ? c->target.y : c->target.z;
    float tv = v == 0 ? c->target.x : v == 1 ? c->target.y : c->target.z;
    float bl[3], bh[3];
    if (all_bounds(s, bl, bh)) {
        float e[4] = {fabsf(bl[u]), fabsf(bh[u]), fabsf(bl[v]), fabsf(bh[v])};
        for (i = 0; i < 4; i++)
            if (e[i] * 1.5f + 1 > ext) ext = e[i] * 1.5f + 1;
    }
    reach = c->ortho ? f->half_h * f->aspect + 1 : 2;
    if (fabsf(tu) + reach > ext) ext = fabsf(tu) + reach;
    if (fabsf(tv) + reach > ext) ext = fabsf(tv) + reach;
    ext = ceilf(ext);
    if (ext > 200) ext = 200;
    px_per_m = 1.0f / world_per_px(f, c, c->target);

    rlDrawRenderBatchActive();
    rlDisableDepthMask();
    rlBegin(RL_LINES);
    if (px_per_m * 0.1f >= 6) { /* 0.1 m lines, faded in as they get far enough apart */
        float a = (px_per_m * 0.1f - 6) / 18, mext = ext < 10 ? ext : 10;
        Color mc = {255, 255, 255, (unsigned char)(20 * (a > 1 ? 1 : a))};
        n = (int)(mext * 10 + 0.5f);
        for (i = -n; i <= n; i++) {
            if (i % 10 == 0) continue;
            grid_line(u, v, i * 0.1f, -mext, i * 0.1f, mext, mext, mc, fade);
            grid_line(u, v, -mext, i * 0.1f, mext, i * 0.1f, mext, mc, fade);
        }
    }
    step = px_per_m >= 5 ? 1.0f : 10.0f;
    n = (int)(ext / step);
    for (i = -n; i <= n; i++) {
        Color mc = {255, 255, 255, 40};
        if (i == 0) continue;
        grid_line(u, v, i * step, -ext, i * step, ext, ext, mc, fade);
        grid_line(u, v, -ext, i * step, ext, i * step, ext, mc, fade);
    }
    grid_line(u, v, -ext, 0, ext, 0, ext, axis[u], fade);
    grid_line(u, v, 0, -ext, 0, ext, ext, axis[v], fade);
    rlEnd();
    rlDrawRenderBatchActive();
    rlEnableDepthMask();
}

static void imm_segment(Vector3 a, Vector3 b, Color c) {
    static const float corner[6][2] = {{-1, 0}, {-1, 1}, {1, 1}, {-1, 0}, {1, 1}, {1, 0}};
    int k;
    for (k = 0; k < 6; k++) {
        int end = corner[k][1] > 0.5f;
        Vector3 p = end ? b : a, o = end ? a : b;
        rlColor4ub(c.r, c.g, c.b, c.a);
        rlTexCoord2f(corner[k][0], corner[k][1]);
        rlNormal3f(o.x, o.y, o.z);
        rlVertex3f(p.x, p.y, p.z);
    }
}

static void draw_markers(const vframe *f, const vcam *c, const snapshot *s, const vopts *o) {
    int i;
    if (!s || !s->nmarkers) return;
    rlDrawRenderBatchActive();
    rlDisableDepthTest();
    BeginShaderMode(V.line.shader);
    set_float(V.line.shader, V.l_width, 2.0f * o->dpi);
    set_float(V.line.shader, V.l_bias, 0);
    set_float(V.line.shader, V.l_caps, 1);
    rlBegin(RL_TRIANGLES);
    for (i = 0; i < s->nmarkers; i++) {
        const smarker *mk = &s->markers[i];
        Vector3 p = {mk->at[0], mk->at[1], mk->at[2]}, d = {mk->dir[0], mk->dir[1], mk->dir[2]};
        float len = world_per_px(f, c, p) * 26;
        imm_segment(p, Vector3Add(p, (Vector3){len, 0, 0}), (Color){236, 76, 76, 255});
        imm_segment(p, Vector3Add(p, (Vector3){0, len, 0}), (Color){110, 200, 90, 255});
        imm_segment(p, Vector3Add(p, (Vector3){0, 0, len}), (Color){80, 140, 255, 255});
        if (Vector3Length(d) > 1e-6f) imm_segment(p, Vector3Add(p, Vector3Scale(Vector3Normalize(d), len * 1.7f)), (Color){255, 230, 120, 255});
    }
    rlEnd();
    EndShaderMode();
    rlEnableDepthTest();
}

/* Mirror editing (`symmetry`): its plane, a faint sheet over the model's extent with a frame and a
 * cross on top, so it's obvious that edits of one side move the other. */
static void draw_symmetry(const vframe *f, const vcam *c, const snapshot *s, const vopts *o) {
    const Color line = {0, 188, 212, 230}, sheet = {0, 188, 212, 26};
    float lo[3], hi[3], pad;
    Vector3 q[4];
    int ax, u, v, k;
    if (!s || s->sym_axis < 0) return;
    ax = s->sym_axis;
    u = (ax + 1) % 3;
    v = (ax + 2) % 3;
    for (k = 0; k < 3; k++) {
        lo[k] = s->has_bounds ? s->bmin[k] : s->gmin[k];
        hi[k] = s->has_bounds ? s->bmax[k] : s->gmax[k];
    }
    if (!s->has_bounds && !s->has_ghost_bounds) lo[u] = lo[v] = -1, hi[u] = hi[v] = 1;
    pad = 0.08f * fmaxf(hi[u] - lo[u], hi[v] - lo[v]) + 0.05f;
    for (k = 0; k < 4; k++) {
        float p[3];
        p[ax] = s->sym_at;
        p[u] = (k == 1 || k == 2) ? hi[u] + pad : lo[u] - pad;
        p[v] = k >= 2 ? hi[v] + pad : lo[v] - pad;
        q[k] = (Vector3){p[0], p[1], p[2]};
    }
    rlDrawRenderBatchActive();
    rlDisableDepthMask(); /* the sheet: behind what's in front of it, hiding nothing */
    rlBegin(RL_TRIANGLES);
    rlColor4ub(sheet.r, sheet.g, sheet.b, sheet.a);
    rlVertex3f(q[0].x, q[0].y, q[0].z); rlVertex3f(q[1].x, q[1].y, q[1].z); rlVertex3f(q[2].x, q[2].y, q[2].z);
    rlVertex3f(q[0].x, q[0].y, q[0].z); rlVertex3f(q[2].x, q[2].y, q[2].z); rlVertex3f(q[3].x, q[3].y, q[3].z);
    rlEnd();
    rlDrawRenderBatchActive();
    rlEnableDepthMask();
    rlDisableDepthTest(); /* the frame and cross: on top */
    BeginShaderMode(V.line.shader);
    set_float(V.line.shader, V.l_width, 1.5f * o->dpi);
    set_float(V.line.shader, V.l_bias, 0);
    set_float(V.line.shader, V.l_caps, 1);
    rlBegin(RL_TRIANGLES);
    for (k = 0; k < 4; k++) imm_segment(q[k], q[(k + 1) % 4], line);
    imm_segment(Vector3Lerp(q[0], q[1], 0.5f), Vector3Lerp(q[3], q[2], 0.5f), line);
    imm_segment(Vector3Lerp(q[0], q[3], 0.5f), Vector3Lerp(q[1], q[2], 0.5f), line);
    rlEnd();
    EndShaderMode();
    rlEnableDepthTest();
    (void)f;
    (void)c;
}

/* Shown ones are ghosts in x-ray, where the selection is to be seen through them, and when there are
 * only bake sources and helpers. */
int others_mode(const vopts *o, const snapshot *s) {
    return o->others == OTHERS_SHOWN && (o->xray || (s && !s->nsolid_tv)) ? OTHERS_GHOSTED : o->others;
}

void view_draw(const vframe *f, const vcam *c, const gpu_scene *g, const snapshot *s, const vopts *o) {
    float dpi = o->dpi;
    Vector2 vp = {f->rect.width * dpi, f->rect.height * dpi};
    Vector3 toward = Vector3Negate(f->fwd);
    Vector3 key = Vector3Normalize(Vector3Add(Vector3Add(Vector3Scale(f->right, -0.45f), Vector3Scale(f->up, 0.6f)), Vector3Scale(toward, 0.7f)));
    Vector3 fill = Vector3Normalize(Vector3Add(Vector3Add(Vector3Scale(f->right, 0.65f), Vector3Scale(f->up, -0.2f)), Vector3Scale(toward, 0.5f)));
    Vector4 noflat = {0, 0, 0, 0};
    float b_edge = depth_bias(c, f, 0.0025f), b_sel = depth_bias(c, f, 0.006f), b_pt = depth_bias(c, f, 0.012f);
    int sw = GetRenderWidth(), sh = GetRenderHeight(), side_grid = 0, others;
    float push = depth_bias(c, f, 0.001f); /* the other objects, behind: where they coincide with the current one, it wins */

    if (!V.ok) return;
    /* BeginMode3D saves the 2D projection and EndMode3D restores it (with the HiDPI scale);
     * in between, our own matrices and a viewport limited to the 3D area */
    {
        Camera3D cam3 = {f->eye, c->target, f->up, FOVY, CAMERA_PERSPECTIVE};
        BeginMode3D(cam3);
    }
    rlSetMatrixProjection(f->proj);
    rlSetMatrixModelview(f->view);
    rlViewport((int)(f->rect.x * dpi), (int)(sh - (f->rect.y + f->rect.height) * dpi), (int)vp.x, (int)vp.y);
    rlEnableDepthTest();
    rlDisableBackfaceCulling();

    set_vec3(V.surf.shader, V.s_key, key);
    set_vec3(V.surf.shader, V.s_fill, fill);
    set_vec3(V.surf.shader, V.s_view, toward);
    set_vec3(V.surf.shader, V.s_sel, color3(TH.sel_face));
    set_vec3(V.surf.shader, V.s_back, (Vector3){0.20f, 0.36f, 0.88f});
    set_float(V.surf.shader, V.s_stripe, 9.0f * dpi);
    set_float(V.surf.shader, V.s_bbias, 4e-6f);
    set_float(V.surf.shader, V.s_dbias, 0);
    set_uv(NULL);
    SetShaderValue(V.line.shader, V.l_viewport, &vp, SHADER_UNIFORM_VEC2);
    SetShaderValue(V.point.shader, V.p_viewport, &vp, SHADER_UNIFORM_VEC2);

    /* axis-aligned orthographic views get their grid in the view plane, behind everything */
    if (c->ortho && fabsf(f->fwd.y) > 0.9999f) side_grid = 2;      /* front / back: XZ */
    else if (c->ortho && fabsf(f->fwd.x) > 0.9999f) side_grid = 1; /* right / left: YZ */
    if (side_grid) {
        rlDisableDepthTest();
        draw_grid(f, c, s, side_grid == 2 ? 0 : 1, 2, 0);
        rlEnableDepthTest();
    }
    others = g && g->valid ? others_mode(o, s) : OTHERS_HIDDEN;
    if (g && g->valid) { /* opaque and cut-out texels first, then the translucent texels of blend materials */
        int i, any_blend = 0, any_add = 0, n = others == OTHERS_SHOWN ? g->ngroups : g->nown;
        float sa = o->xray ? 0.28f : 1.0f;
        if (o->xray) rlDisableDepthMask();
        for (i = 0; i < n; i++) {
            int slot = o->textures ? group_at(g, s, i, o->time) : -1, am = g->group_alpha[i];
            if (slot >= 0 && am == STEX_BLEND) any_blend = 1;
            if (slot >= 0 && am == STEX_ADD) { /* glows: after everything else */
                any_add = 1;
                continue;
            }
            push_others(g, i, push);
            draw_surface_ex(g->group[i], sa, noflat, slot, am == STEX_BLEND ? 2 : am == STEX_CUTOUT ? 1 : 0, 0);
        }
        if (any_blend) {
            rlDisableDepthMask();
            for (i = 0; i < n; i++)
                if (g->group_alpha[i] == STEX_BLEND) {
                    int slot = group_at(g, s, i, o->time);
                    push_others(g, i, push);
                    draw_surface_ex(g->group[i], sa, noflat, slot, 3, 0);
                }
        }
        if (any_add) {
            rlDisableDepthMask();
            BeginBlendMode(BLEND_ADDITIVE);
            for (i = 0; i < n; i++)
                if (g->group_alpha[i] == STEX_ADD) {
                    int slot = group_at(g, s, i, o->time);
                    push_others(g, i, push);
                    draw_surface_ex(g->group[i], sa, noflat, slot, 4, 0);
                }
            EndBlendMode();
        }
        set_float(V.surf.shader, V.s_dbias, 0);
        rlEnableDepthMask();
        set_uv(NULL);
    }
    if (!side_grid) draw_grid(f, c, s, 0, 1, !c->ortho);
    if (others != OTHERS_HIDDEN && (g->has[G_HELPER] || (others == OTHERS_GHOSTED && g->has[G_GHOST]))) { /* ghosts: translucent */
        int ghosts = others == OTHERS_GHOSTED;
        rlDisableDepthMask();
        rlEnableBackfaceCulling();
        set_float(V.surf.shader, V.s_dbias, push);
        if (ghosts && g->has[G_GHOST]) draw_surface_ex(g->ghost, o->xray ? 0.12f : 0.24f, noflat, -1, 0, 1);
        if (g->has[G_HELPER]) draw_surface_ex(g->helper, o->xray ? 0.12f : 0.24f, noflat, -1, 0, 1);
        set_float(V.surf.shader, V.s_dbias, 0);
        rlDisableBackfaceCulling();
        if (o->edges && ghosts && g->has[G_GHOST_EDGE]) draw_lines(g->ghost_edge, (Color){210, 220, 235, 70}, 1.0f * dpi, -push, 0);
        if (o->edges && g->has[G_HELPER_EDGE]) draw_lines(g->helper_edge, (Color){210, 220, 235, 70}, 1.0f * dpi, -push, 0);
        rlEnableDepthMask();
    }
    if (g && g->valid) {
        if (g->has[G_DIAG_SURF]) {
            Vector4 warn = {1.0f, 0.78f, 0.1f, 0.45f};
            rlDisableDepthMask();
            draw_surface(g->diag_surf, 1, warn);
            rlEnableDepthMask();
        }
        if (o->edges && g->has[G_EDGE])
            draw_lines(g->edge, o->xray ? (Color){20, 22, 26, 90} : (Color){18, 20, 24, 150}, 1.0f * dpi, b_edge, 0);
        if (o->wire && g->has[G_WIRE]) draw_lines(g->wire, (Color){24, 26, 32, 80}, 0.8f * dpi, b_edge, 0);
        if (g->has[G_LOOSE]) draw_lines(g->loose, (Color){236, 238, 242, 235}, 1.5f * dpi, b_edge, 1);
        if (g->has[G_DIAG_EDGE]) draw_lines(g->diag_edge, (Color){255, 205, 40, 255}, 3.0f * dpi, b_sel, 1);
        if (g->has[G_DIAG_VERT]) draw_points(g->diag_vert, (Color){255, 205, 40, 255}, 8.0f * dpi, 1.2f * dpi, b_pt);

        /* the selection, on top; in x-ray through everything. Otherwise the hidden parts of an
         * edge or vertex selection still show, faintly. */
        if (!o->xray && (g->has[G_SEL_EDGE] || g->has[G_SEL_VERT])) {
            Color ce = TH.sel_edge, cv = TH.sel_vert;
            ce.a = 80;
            cv.a = 95;
            rlDisableDepthTest();
            if (g->has[G_SEL_EDGE]) draw_lines(g->sel_edge, ce, 2.0f * dpi, 0, 1);
            if (g->has[G_SEL_VERT]) draw_points(g->sel_vert, cv, 7.0f * dpi, 1.0f * dpi, 0);
            rlEnableDepthTest();
        }
        if (o->xray) rlDisableDepthTest();
        if (o->xray && g->has[G_SEL_SURF]) {
            rlDisableDepthMask();
            draw_surface(g->sel_surf, 0.55f, noflat);
            rlEnableDepthMask();
        }
        if (g->has[G_SEL_FEDGE] && (o->edges || o->xray))
            draw_lines(g->sel_fedge, (Color){120, 24, 4, 255}, 1.2f * dpi, b_edge, 0);
        if (g->has[G_SEL_EDGE]) draw_lines(g->sel_edge, TH.sel_edge, 3.0f * dpi, b_sel, 1);
        if (g->has[G_SEL_VERT]) draw_points(g->sel_vert, TH.sel_vert, 10.0f * dpi, 1.5f * dpi, b_pt);
        rlEnableDepthTest();
    }
    draw_symmetry(f, c, s, o);
    draw_markers(f, c, s, o);

    rlDrawRenderBatchActive();
    rlEnableBackfaceCulling();
    EndMode3D();
    rlViewport(0, 0, sw, sh);
}

/* Marker names, after the 3D pass (2D, logical pixels). */
void view_draw_labels(const vframe *f, const snapshot *s, const vopts *o) {
    int i;
    (void)o;
    if (!s) return;
    BeginScissorMode((int)f->rect.x, (int)f->rect.y, (int)f->rect.width, (int)f->rect.height);
    for (i = 0; i < s->nmarkers; i++) {
        int vis;
        Vector2 p = vframe_project(f, (Vector3){s->markers[i].at[0], s->markers[i].at[1], s->markers[i].at[2]}, &vis);
        float w;
        if (!vis) continue;
        w = ui_measure(FONT_SMALL, s->markers[i].name);
        DrawRectangleRounded((Rectangle){ui_snap(p.x + 8), ui_snap(p.y - 22), w + 10, 17}, 0.35f, 6, (Color){16, 17, 20, 200});
        ui_text(FONT_SMALL, s->markers[i].name, ui_snap(p.x + 13), ui_snap(p.y - 20), (Color){255, 236, 170, 255});
    }
    EndScissorMode();
}

/* The axis gizmo in the bottom-left corner of the viewport. */
void view_draw_gizmo(const vframe *f, const vopts *o) {
    struct axis {
        Vector3 a;
        Color c;
        const char *name;
        int neg;
        float depth;
        Vector2 p;
    } ax[6];
    static const char *names[3] = {"X", "Y", "Z"};
    Color cols[3] = {{232, 82, 82, 255}, {116, 196, 86, 255}, {82, 140, 245, 255}};
    Vector2 ctr = {f->rect.x + 52, f->rect.y + f->rect.height - 52};
    float len = 34;
    int i, j;
    (void)o;
    DrawCircleV(ctr, 46, (Color){0, 0, 0, 38});
    for (i = 0; i < 6; i++) {
        int k = i % 3;
        float sgn = i < 3 ? 1.0f : -1.0f;
        Vector3 a = {k == 0 ? sgn : 0, k == 1 ? sgn : 0, k == 2 ? sgn : 0};
        ax[i].a = a;
        ax[i].c = cols[k];
        ax[i].name = names[k];
        ax[i].neg = i >= 3;
        ax[i].depth = Vector3DotProduct(a, f->fwd);
        ax[i].p = (Vector2){ctr.x + Vector3DotProduct(a, f->right) * len, ctr.y - Vector3DotProduct(a, f->up) * len};
    }
    for (i = 1; i < 6; i++) /* far ones first */
        for (j = i; j > 0 && ax[j].depth > ax[j - 1].depth; j--) {
            struct axis t = ax[j];
            ax[j] = ax[j - 1];
            ax[j - 1] = t;
        }
    for (i = 0; i < 6; i++) {
        float fade = 0.75f - 0.25f * ax[i].depth; /* nearer is brighter */
        Color c = ax[i].c;
        c.r = (unsigned char)(c.r * fade);
        c.g = (unsigned char)(c.g * fade);
        c.b = (unsigned char)(c.b * fade);
        if (ax[i].neg) {
            DrawCircleV(ax[i].p, 6.5f, (Color){c.r, c.g, c.b, 70});
            DrawRing(ax[i].p, 5.5f, 6.8f, 0, 360, 24, (Color){c.r, c.g, c.b, 200});
        } else {
            float w;
            DrawLineEx(ctr, ax[i].p, 2.0f, c);
            DrawCircleV(ax[i].p, 8.5f, c);
            w = ui_measure(FONT_SMALL, ax[i].name);
            ui_text(FONT_SMALL, ax[i].name, ui_snap(ax[i].p.x - w / 2), ui_snap(ax[i].p.y - ui_size(FONT_SMALL) * 0.62f), (Color){20, 20, 24, 255});
        }
    }
}
