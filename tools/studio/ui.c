/* Fonts and the 2D interface: the step list, the info panel, the status bar and the overlays on
 * the viewport. Everything is laid out in logical pixels; raylib scales to the framebuffer, and
 * fonts are rasterized at the physical size so text stays sharp on HiDPI screens. */
#include "studio.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

theme TH = {
    .bg = {22, 23, 26, 255},
    .panel = {29, 31, 35, 255},
    .panel_alt = {24, 25, 29, 255},
    .border = {44, 47, 53, 255},
    .text = {216, 219, 225, 255},
    .dim = {142, 148, 158, 255},
    .faint = {94, 99, 108, 255},
    .accent = {96, 162, 255, 255},
    .accent_bg = {43, 60, 90, 255},
    .hover = {37, 40, 46, 255},
    .error = {255, 104, 96, 255},
    .error_bg = {64, 30, 33, 255},
    .warning = {255, 174, 70, 255},
    .warning_bg = {60, 46, 26, 255},
    .comment = {132, 164, 136, 255},
    .ok = {112, 202, 132, 255},
    .op_add = {134, 208, 142, 255},
    .op_select = {120, 180, 246, 255},
    .op_attr = {198, 164, 242, 255},
    .op_other = {234, 228, 214, 255},
    .view_top = {78, 83, 92, 255},
    .view_bottom = {42, 45, 50, 255},
    .sel_face = {255, 82, 26, 255},
    .sel_edge = {255, 172, 28, 255},
    .sel_vert = {255, 200, 46, 255},
};

#define ROW_H 22.0f
#define HEADER_H 52.0f
#define STATUS_H 26.0f

/* ------------------------------------------------------------------ fonts and text */

static Color fade(Color c, float a) {
    c.a = (unsigned char)(c.a * (a < 0 ? 0 : a > 1 ? 1 : a));
    return c;
}

static int utf8_back(const char *s, int n);

static struct {
    Font f[FONT_COUNT];
    float size[FONT_COUNT], spacing[FONT_COUNT];
    int owned[FONT_COUNT];
    float dpi;
} U;

static const char *const SANS[] = {"/System/Library/Fonts/SFNS.ttf", "/System/Library/Fonts/Supplemental/Arial.ttf",
                                   "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                   "C:/Windows/Fonts/segoeui.ttf", NULL};
static const char *const MONO[] = {"/System/Library/Fonts/SFNSMono.ttf", "/System/Library/Fonts/Monaco.ttf",
                                   "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                                   "/usr/share/fonts/TTF/DejaVuSansMono.ttf", "C:/Windows/Fonts/consola.ttf", NULL};

static Font load_font(const char *const *paths, float size, int *owned) {
    static const int extra[] = {0xb7, 0xd7, 0xb0, 0x2026, 0x2014, 0x2013, 0x2192, 0x2190, 0x2191, 0x2193, 0x2022, 0x2318, 0x21e7};
    int cps[128], n = 0, i;
    for (i = 32; i < 127; i++) cps[n++] = i;
    for (i = 0; i < (int)(sizeof extra / sizeof extra[0]); i++) cps[n++] = extra[i];
    for (i = 0; paths[i]; i++) {
        Font f;
        if (!FileExists(paths[i])) continue;
        f = LoadFontEx(paths[i], (int)roundf(size * U.dpi), cps, n);
        if (f.texture.id && f.texture.id != GetFontDefault().texture.id && f.glyphCount > 0) {
            SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
            *owned = 1;
            return f;
        }
    }
    *owned = 0;
    return GetFontDefault();
}

void ui_init(float dpi) {
    struct {
        int id, mono;
        float size, spacing;
    } spec[FONT_COUNT] = {
        {FONT_UI, 0, 13, 0.5f}, {FONT_SMALL, 0, 11.5f, 0.5f}, {FONT_TITLE, 0, 15, 0.5f}, {FONT_MONO, 1, 12.5f, 0}, {FONT_MONO_SMALL, 1, 11.5f, 0},
    };
    int i;
    U.dpi = dpi > 0 ? dpi : 1;
    for (i = 0; i < FONT_COUNT; i++) {
        int id = spec[i].id;
        U.f[id] = load_font(spec[i].mono ? MONO : SANS, spec[i].size, &U.owned[id]);
        U.size[id] = spec[i].size;
        U.spacing[id] = U.owned[id] ? spec[i].spacing / U.dpi : 1;
        if (!U.owned[id]) U.size[id] = spec[i].size < 12 ? 10 : 20; /* the default font is a 10 px bitmap */
    }
}

void ui_shutdown(void) {
    int i;
    for (i = 0; i < FONT_COUNT; i++)
        if (U.owned[i]) UnloadFont(U.f[i]);
}

float ui_size(int font) { return U.size[font]; }

float ui_snap(float v) { return roundf(v * U.dpi) / U.dpi; }

float ui_measure(int font, const char *s) { return MeasureTextEx(U.f[font], s, U.size[font], U.spacing[font]).x; }

float ui_measure_n(int font, const char *s, int n) {
    char buf[1024];
    if (n < 0) n = 0;
    if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
    memcpy(buf, s, (size_t)n);
    buf[n] = 0;
    return ui_measure(font, buf);
}

float ui_text(int font, const char *s, float x, float y, Color c) {
    DrawTextEx(U.f[font], s, (Vector2){ui_snap(x), ui_snap(y)}, U.size[font], U.spacing[font], c);
    return ui_measure(font, s);
}

/* Text over the 3D view: a soft dark halo keeps it readable on light geometry. */
static float hud_text(int font, const char *s, float x, float y, Color c) {
    Color sh = {12, 13, 16, (unsigned char)(c.a * 0.55f)};
    float d = 1.0f / U.dpi;
    DrawTextEx(U.f[font], s, (Vector2){ui_snap(x) + d, ui_snap(y) + 2 * d}, U.size[font], U.spacing[font], sh);
    DrawTextEx(U.f[font], s, (Vector2){ui_snap(x) - d, ui_snap(y) + d}, U.size[font], U.spacing[font], fade(sh, 0.6f));
    DrawTextEx(U.f[font], s, (Vector2){ui_snap(x) + 2 * d, ui_snap(y)}, U.size[font], U.spacing[font], fade(sh, 0.6f));
    return ui_text(font, s, x, y, c);
}

static float hud_text_fit(int font, const char *s, float x, float y, float maxw, Color c) {
    char buf[1024];
    int n = (int)strlen(s);
    if (ui_measure(font, s) <= maxw) return hud_text(font, s, x, y, c);
    if (n > (int)sizeof buf - 8) n = (int)sizeof buf - 8;
    while (n > 0) { /* drop characters until it fits with the ellipsis */
        n = utf8_back(s, n - 1);
        memcpy(buf, s, (size_t)n);
        memcpy(buf + n, "\xe2\x80\xa6", 4);
        if (ui_measure(font, buf) <= maxw) break;
    }
    return hud_text(font, buf, x, y, c);
}

float ui_text_n(int font, const char *s, int n, float x, float y, Color c) {
    char buf[1024];
    if (n < 0) n = 0;
    if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
    memcpy(buf, s, (size_t)n);
    buf[n] = 0;
    return ui_text(font, buf, x, y, c);
}

static int utf8_back(const char *s, int n) { /* move n back to a character boundary */
    while (n > 0 && ((unsigned char)s[n] & 0xc0) == 0x80) n--;
    return n;
}

float ui_text_fit(int font, const char *s, float x, float y, float maxw, Color c) {
    char buf[1024];
    int lo = 0, hi = (int)strlen(s), best = 0;
    if (maxw <= 4) return 0;
    if (ui_measure(font, s) <= maxw) return ui_text(font, s, x, y, c);
    if (hi > (int)sizeof buf - 8) hi = (int)sizeof buf - 8;
    while (lo <= hi) { /* longest prefix that fits with the ellipsis */
        int mid = utf8_back(s, (lo + hi) / 2);
        memcpy(buf, s, (size_t)mid);
        memcpy(buf + mid, "\xe2\x80\xa6", 4);
        if (ui_measure(font, buf) <= maxw) {
            best = mid;
            lo = (lo + hi) / 2 + 1;
        } else {
            hi = (lo + hi) / 2 - 1;
        }
    }
    while (best > 0 && s[best - 1] == ' ') best--;
    memcpy(buf, s, (size_t)best);
    memcpy(buf + best, "\xe2\x80\xa6", 4);
    return ui_text(font, buf, x, y, c);
}

/* Greedy word wrap; returns the number of lines (start and length of each in starts/lens). */
int ui_wrap(int font, const char *s, float maxw, int *starts, int *lens, int max_lines) {
    int n = 0, len = (int)strlen(s), pos = 0;
    while (n < max_lines) {
        int fit = -1, end;
        while (pos < len && s[pos] == ' ') pos++;
        if (pos >= len) break;
        for (end = pos; end < len;) { /* take whole words while they fit */
            int next = end;
            while (next < len && s[next] == ' ') next++;
            while (next < len && s[next] != ' ') next++;
            if (ui_measure_n(font, s + pos, next - pos) > maxw) break;
            fit = end = next;
        }
        if (fit < 0) { /* one word wider than the line: break it where it overflows */
            fit = pos + 1;
            while (fit < len && s[fit] != ' ' && ui_measure_n(font, s + pos, fit - pos + 1) <= maxw) fit++;
            while (fit > pos + 1 && ((unsigned char)s[fit] & 0xc0) == 0x80) fit--;
        }
        starts[n] = pos;
        lens[n] = fit - pos;
        n++;
        pos = fit;
    }
    return n;
}

void ui_panel(Rectangle r, Color fill, Color border) {
    DrawRectangleRounded(r, 6.0f / (r.height > 12 ? r.height : 12), 8, fill);
    if (border.a) DrawRectangleRoundedLinesEx(r, 6.0f / (r.height > 12 ? r.height : 12), 8, 1.0f, border);
}

static void hline(float x, float y, float w, Color c) { DrawRectangleRec((Rectangle){x, y, w, 1}, c); }
static void vline(float x, float y, float h, Color c) { DrawRectangleRec((Rectangle){x, y, 1, h}, c); }

static Color op_color(const char *op) {
    if (!strncmp(op, "add.", 4)) return TH.op_add;
    if (!strncmp(op, "select.", 7)) return TH.op_select;
    if (!strcmp(op, "material") || !strncmp(op, "material.", 9) || !strcmp(op, "tag") || !strcmp(op, "untag") ||
        !strncmp(op, "uv.", 3) || !strcmp(op, "smooth") || !strcmp(op, "flat") || !strncmp(op, "mark", 4) || !strncmp(op, "edge.", 5))
        return TH.op_attr;
    return TH.op_other;
}

static const char *kind_name(plob_kind k, int n) {
    switch (k) {
    case PLOB_FACE: return n == 1 ? "face" : "faces";
    case PLOB_EDGE: return n == 1 ? "edge" : "edges";
    case PLOB_VERT: return n == 1 ? "vertex" : "vertices";
    default: return "";
    }
}

static Color kind_color(plob_kind k) {
    return k == PLOB_FACE ? TH.sel_face : k == PLOB_EDGE ? TH.sel_edge : TH.sel_vert;
}

static Color sev_color(plob_severity s) { return s == PLOB_ERROR ? TH.error : s == PLOB_WARNING ? TH.warning : TH.dim; }

/* Text of a comment line, without the '#' marks and decorative rules ("# ==== left leg"); *banner
 * says whether it had such a rule, which makes it a heading. */
static int comment_text(const char *s, int n, const char **out, int *banner) {
    int a = 0, b = n, a0;
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '#')) a++;
    a0 = a;
    while (a < b && (s[a] == '=' || s[a] == '-' || s[a] == '*' || s[a] == '~')) a++;
    *banner = a - a0 >= 3;
    while (a < b && s[a] == ' ') a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) b--;
    while (b > a && (s[b - 1] == '=' || s[b - 1] == '-' || s[b - 1] == '*' || s[b - 1] == '~')) b--;
    while (b > a && s[b - 1] == ' ') b--;
    *out = s + a;
    return b - a;
}

/* ------------------------------------------------------------------ layout */

static float info_pass(app *a, Rectangle r, int draw);

void ui_layout(app *a) {
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight(), pane_h, info_h, maxw = W * 0.6f;
    if (maxw < 260) maxw = 260;
    if (a->pane_w < 260) a->pane_w = 260;
    if (a->pane_w > maxw) a->pane_w = maxw;
    pane_h = H - STATUS_H;
    a->r_pane = (Rectangle){0, 0, a->pane_w, pane_h};
    a->r_header = (Rectangle){0, 0, a->pane_w, HEADER_H};
    info_h = info_pass(a, (Rectangle){0, 0, a->pane_w, 10000}, 0);
    if (info_h > pane_h * 0.5f) info_h = pane_h * 0.5f;
    if (info_h < 84) info_h = 84;
    a->r_info = (Rectangle){0, pane_h - info_h, a->pane_w, info_h};
    a->r_list = (Rectangle){0, HEADER_H, a->pane_w, a->r_info.y - HEADER_H};
    a->r_view = (Rectangle){a->pane_w + 1, 0, W - a->pane_w - 1, pane_h};
    a->r_status = (Rectangle){0, pane_h, W, STATUS_H};
}

/* ------------------------------------------------------------------ the step list */

static float op_column(const sdoc *d) {
    static int gen = -1;
    static float w;
    int k;
    if (d->gen == gen) return w;
    gen = d->gen;
    w = 60;
    for (k = 0; k < d->nsteps; k++) {
        float x = ui_measure(FONT_MONO, d->rows[k].op);
        if (x > w) w = x;
    }
    if (w > 150) w = 150;
    return w;
}

static void draw_header(app *a, const sdoc *d) {
    Rectangle r = a->r_header;
    float x = r.x + 16, y = r.y + 10;
    char buf[160];
    DrawRectangleRec(r, TH.panel_alt);
    ui_text_fit(FONT_TITLE, model_name(a->m), x, y, r.width - 32, TH.text);
    y += 20;
    if (!d) {
        if (model_load_failed(a->m)) ui_text(FONT_SMALL, "failed to load", x, y, TH.error);
        else ui_text(FONT_SMALL, "loading\xe2\x80\xa6", x, y, TH.dim);
    } else {
        int i, nw = 0, ne = 0;
        for (i = 0; i < d->ndiags; i++) {
            if (d->diags[i].severity == PLOB_ERROR) ne++;
            else if (d->diags[i].severity == PLOB_WARNING && !d->diags[i].transient) nw++;
        }
        snprintf(buf, sizeof buf, "%d step%s", d->nsteps, d->nsteps == 1 ? "" : "s");
        x += ui_text(FONT_SMALL, buf, x, y, TH.dim) + 10;
        if (d->fail_step) {
            snprintf(buf, sizeof buf, "stopped at step %d", d->fail_step);
            DrawCircleV((Vector2){x + 3, y + 7}, 3.5f, TH.error);
            x += ui_text(FONT_SMALL, buf, x + 11, y, TH.error) + 21;
        } else if (ne) {
            snprintf(buf, sizeof buf, "%d error%s in final checks", ne, ne == 1 ? "" : "s");
            DrawCircleV((Vector2){x + 3, y + 7}, 3.5f, TH.error);
            x += ui_text(FONT_SMALL, buf, x + 11, y, TH.error) + 21;
        } else {
            DrawCircleV((Vector2){x + 3, y + 7}, 3.5f, TH.ok);
            x += ui_text(FONT_SMALL, "ok", x + 11, y, TH.ok) + 21;
        }
        if (nw) {
            snprintf(buf, sizeof buf, "%d warning%s", nw, nw == 1 ? "" : "s");
            DrawCircleV((Vector2){x + 3, y + 7}, 3.5f, TH.warning);
            x += ui_text(FONT_SMALL, buf, x + 11, y, TH.warning) + 21;
        }
        if (model_load_failed(a->m)) {
            DrawCircleV((Vector2){x + 3, y + 7}, 3.5f, TH.error);
            ui_text(FONT_SMALL, "reload failed", x + 11, y, TH.error);
        }
    }
    hline(r.x, r.y + r.height - 1, r.width, TH.border);
}

int ui_steps(app *a) {
    const sdoc *d = model_doc(a->m);
    Rectangle L = a->r_list;
    Vector2 mouse = GetMousePosition();
    float content, max_scroll, numw, opw, track_x, thumb_h = 0, thumb_y = 0;
    int k, first, last, hover = 0, clicked = 0, in_list = CheckCollisionPointRec(mouse, L);
    char buf[32];

    draw_header(a, d);
    DrawRectangleRec(L, TH.panel);
    if (!d || !d->nsteps) {
        if (d) ui_text(FONT_UI, "No steps.", L.x + 16, L.y + 12, TH.dim);
        return 0;
    }
    content = d->nsteps * ROW_H + 8;
    max_scroll = content - L.height > 0 ? content - L.height : 0;
    if (in_list && a->drag == DRAG_NONE) a->scroll -= GetMouseWheelMoveV().y * ROW_H * 2.5f;
    if (a->follow) { /* keep the current step in view, with some context */
        float top = (a->cur - 1) * ROW_H + 4, margin = ROW_H * 3;
        if (margin * 2 + ROW_H > L.height) margin = (L.height - ROW_H) / 2;
        if (top - margin < a->scroll) a->scroll = top - margin;
        if (top + ROW_H + margin > a->scroll + L.height) a->scroll = top + ROW_H + margin - L.height;
        a->follow = 0;
    }
    track_x = L.x + L.width - 8;
    if (max_scroll > 0) {
        thumb_h = L.height * L.height / content;
        if (thumb_h < 28) thumb_h = 28;
        if (a->drag == DRAG_SCROLL) a->scroll = a->drag_scroll0 + (mouse.y - a->drag_y0) * max_scroll / (L.height - thumb_h);
        if (in_list && mouse.x >= track_x - 2 && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && a->drag == DRAG_NONE) {
            a->drag = DRAG_SCROLL;
            a->drag_y0 = mouse.y;
            if (a->scroll > max_scroll) a->scroll = max_scroll;
            thumb_y = L.y + (L.height - thumb_h) * (a->scroll / max_scroll);
            if (mouse.y < thumb_y || mouse.y > thumb_y + thumb_h) /* jump there */
                a->scroll = (mouse.y - L.y - thumb_h / 2) / (L.height - thumb_h) * max_scroll;
            a->drag_scroll0 = a->scroll < 0 ? 0 : a->scroll > max_scroll ? max_scroll : a->scroll;
        }
    }
    if (a->scroll > max_scroll) a->scroll = max_scroll;
    if (a->scroll < 0) a->scroll = 0;

    snprintf(buf, sizeof buf, "%d", d->nsteps);
    numw = ui_measure(FONT_MONO_SMALL, buf);
    if (numw < ui_measure(FONT_MONO_SMALL, "00")) numw = ui_measure(FONT_MONO_SMALL, "00");
    opw = op_column(d);
    if (in_list && mouse.x < track_x - 2) {
        hover = (int)floorf((mouse.y - L.y - 4 + a->scroll) / ROW_H) + 1;
        if (hover < 1 || hover > d->nsteps) hover = 0;
    }

    BeginScissorMode((int)L.x, (int)L.y, (int)L.width, (int)L.height);
    first = (int)floorf((a->scroll - 4) / ROW_H);
    last = (int)ceilf((a->scroll + L.height) / ROW_H);
    if (first < 0) first = 0;
    for (k = first + 1; k <= d->nsteps && k <= last + 1; k++) {
        const srow *row = &d->rows[k - 1];
        float y = L.y + 4 + (k - 1) * ROW_H - a->scroll, x, ty = y + (ROW_H - ui_size(FONT_MONO)) / 2 - 1;
        int unreached = d->fail_step && k > d->fail_step, cur = k == a->cur;
        Color num_c = cur ? TH.text : TH.faint, op_c = op_color(row->op), arg_c = cur ? (Color){188, 194, 204, 255} : TH.dim;
        Rectangle rr = {L.x, y, L.width, ROW_H};
        if (cur) DrawRectangleRec(rr, TH.accent_bg);
        else if (row->severity == PLOB_ERROR) DrawRectangleRec(rr, TH.error_bg);
        else if (k == hover) DrawRectangleRec(rr, TH.hover);
        if (cur) DrawRectangleRec((Rectangle){L.x, y, 3, ROW_H}, TH.accent);
        if (row->severity == PLOB_ERROR) {
            num_c = TH.error;
            op_c = TH.error;
        } else if (row->severity == PLOB_WARNING) {
            num_c = row->transient ? fade(TH.warning, 0.6f) : TH.warning;
        }
        if (unreached) {
            op_c = fade(op_c, 0.45f);
            arg_c = fade(arg_c, 0.55f);
            num_c = fade(num_c, 0.6f);
        }
        if (row->severity == PLOB_ERROR) DrawCircleV((Vector2){L.x + 11, y + ROW_H / 2}, 3.5f, TH.error);
        else if (row->severity == PLOB_WARNING && !row->transient) DrawCircleV((Vector2){L.x + 11, y + ROW_H / 2}, 3.5f, TH.warning);
        else if (row->severity == PLOB_WARNING) DrawRing((Vector2){L.x + 11, y + ROW_H / 2}, 2.3f, 3.6f, 0, 360, 16, fade(TH.warning, 0.8f));
        snprintf(buf, sizeof buf, "%d", k);
        x = L.x + 20;
        ui_text(FONT_MONO_SMALL, buf, x + numw - ui_measure(FONT_MONO_SMALL, buf), ty + 1, num_c);
        x += numw + 12;
        ui_text_fit(FONT_MONO, row->op, x, ty, opw + 4, op_c);
        x += opw + 12;
        {
            float room = track_x - 6 - x;
            float w = row->args[0] ? ui_text_fit(FONT_MONO, row->args, x, ty, room, arg_c) : 0;
            if (row->note && room - w > 40) {
                char note[300];
                snprintf(note, sizeof note, "# %s", row->note);
                ui_text_fit(FONT_MONO, note, x + w + (w > 0 ? 10 : 0), ty, room - w - (w > 0 ? 10 : 0), fade(TH.comment, unreached ? 0.5f : 0.85f));
            }
        }
        if (d->fail_step && k == d->fail_step && !cur) hline(L.x, y + ROW_H - 1, L.width, fade(TH.error, 0.5f));
    }
    EndScissorMode();

    if (max_scroll > 0) {
        Color tc = a->drag == DRAG_SCROLL ? (Color){120, 126, 136, 255} : (Color){78, 83, 92, 255};
        thumb_y = L.y + (L.height - thumb_h) * (a->scroll / max_scroll);
        DrawRectangleRounded((Rectangle){track_x + 1, thumb_y + 2, 5, thumb_h - 4}, 1.0f, 6, tc);
    }

    /* click a row (and keep the button down to scrub) */
    if (in_list && hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && a->drag == DRAG_NONE) {
        a->drag = DRAG_LIST;
        clicked = hover;
    } else if (a->drag == DRAG_LIST && IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
        int row = (int)floorf((mouse.y - L.y - 4 + a->scroll) / ROW_H) + 1;
        if (row < 1) row = 1;
        if (row > d->nsteps) row = d->nsteps;
        if (row != a->cur) clicked = row;
        if (mouse.y < L.y) a->scroll -= ROW_H * 0.5f; /* drag past the edge to scroll */
        if (mouse.y > L.y + L.height) a->scroll += ROW_H * 0.5f;
    }
    vline(a->pane_w - 1, 0, a->r_pane.height, TH.border);
    return clicked;
}

/* ------------------------------------------------------------------ the info panel */

#define INFO_PAD 14.0f

static void para(int font, const char *s, float x, float *y, float w, float lh, Color c, int draw) {
    int st[48], ln[48], n, i;
    n = ui_wrap(font, s, w, st, ln, 48);
    for (i = 0; i < n; i++) {
        if (draw) ui_text_n(font, s + st[i], ln[i], x, *y, c);
        *y += lh;
    }
}

static void para_n(int font, const char *s, int len, float x, float *y, float w, float lh, Color c, int draw) {
    char buf[1024];
    if (len > (int)sizeof buf - 1) len = (int)sizeof buf - 1;
    memcpy(buf, s, (size_t)len);
    buf[len] = 0;
    para(font, buf, x, y, w, lh, c, draw);
}

static void diag_block(const sdiag *dg, float x, float *y, float w, int draw) {
    char head[160];
    const char *sev = dg->severity == PLOB_ERROR ? "Error" : dg->severity == PLOB_WARNING ? "Warning" : "Note";
    Color c = sev_color(dg->severity);
    if (dg->transient) c = fade(c, 0.7f);
    if (draw) DrawCircleV((Vector2){x + 4, *y + 8}, 3.5f, c);
    snprintf(head, sizeof head, "%s%s%s%s", sev, dg->code && dg->code[0] ? " \xc2\xb7 " : "", dg->code ? dg->code : "",
             dg->transient ? " (resolved later)" : "");
    if (draw) ui_text(FONT_UI, head, x + 14, *y, c);
    *y += 18;
    para(FONT_UI, dg->message, x + 14, y, w - 14, 17, TH.text, draw);
    *y += 4;
}

/* The step's source lines, wrapped; returns the bottom. At most 14 lines. */
static float source_block(const sdoc *d, const srow *row, float x, float y, float w, int draw) {
    int l, i, nl = 0;
    y += 6;
    for (l = row->line; l <= row->end_line; l++) {
        int n, st[32], ln[32], m, j = 0;
        const char *s = doc_line(d, l, &n);
        char line[1024];
        if (!s) continue;
        if (n > (int)sizeof line - 1) n = (int)sizeof line - 1;
        memcpy(line, s, (size_t)n);
        line[n] = 0;
        if (l == row->line)
            while (line[j] == ' ' || line[j] == '\t') j++;
        m = ui_wrap(FONT_MONO, line + j, w - 16, st, ln, 32);
        for (i = 0; i < m; i++) {
            if (nl == 14) {
                if (draw) ui_text(FONT_MONO, "\xe2\x80\xa6", x + 8, y, TH.dim);
                return y + 16 + 6;
            }
            if (draw) ui_text_n(FONT_MONO, line + j + st[i], ln[i], x + 8, y, l == row->line ? TH.text : (Color){200, 204, 212, 255});
            y += 16;
            nl++;
        }
    }
    return y + 6;
}

/* ------------------------------------------------------------------ textures */

/* Short state of a texture the shown object uses: what it shows and, if it can't show the image,
 * why. Returns the color to write it in. */
static Color tex_note(const stex *t, int slot, char *buf, size_t n) {
    int st = tex_state(slot), w, h;
    const char *file = t->baked ? strrchr(t->path, '/') : t->file;
    if (t->baked && file) file++;
    else if (t->baked) file = t->path;
    switch (st) {
    case TEX_OK:
        if (tex_size(slot, &w, &h) && t->w && t->h && (w != t->w || h != t->h)) {
            snprintf(buf, n, "%s is %d\xc3\x97%d, declared %d\xc3\x97%d", file, w, h, t->w, t->h);
            return TH.warning;
        }
        if (tex_size(slot, &w, &h))
            snprintf(buf, n, "%s  %d\xc3\x97%d%s%s%s", file, w, h, t->baked ? "  (baked)" : "",
                     t->alpha == STEX_CUTOUT ? "  \xc2\xb7  cutout" : t->alpha == STEX_BLEND ? "  \xc2\xb7  blend"
                                                                                   : t->alpha == STEX_ADD ? "  \xc2\xb7  additive" : "",
                     t->anim == PLOB_ANIM_SCROLL ? "  \xc2\xb7  scrolls" : t->anim == PLOB_ANIM_FRAMES ? "  \xc2\xb7  animated" : "");
        else snprintf(buf, n, "%s", file);
        return TH.dim;
    case TEX_UNBAKED: snprintf(buf, n, "not baked yet (%s): run plob bake", file); return (Color){190, 194, 202, 255};
    case TEX_BAD:
        if (tex_error(slot)[0]) snprintf(buf, n, "%s", tex_error(slot));
        else snprintf(buf, n, "%s can't be read", file);
        return (Color){255, 96, 230, 255};
    case TEX_LOADING: snprintf(buf, n, "%s  loading\xe2\x80\xa6", file); return TH.dim;
    default: snprintf(buf, n, "%s not found", file); return (Color){255, 96, 230, 255};
    }
}

/* The textures of the shown object, for the info panel. */
static void textures_block(app *a, float x, float *y, float w, int draw) {
    const snapshot *s = a->shown;
    const sdoc *d = model_doc(a->m);
    int i;
    char buf[1400];
    if (!s || !s->ntex || !d || s->gen != d->gen) return;
    if (draw) ui_text(FONT_SMALL, a->opt.textures ? "TEXTURES" : "TEXTURES  (hidden: T shows them)", x, *y + 2, TH.faint);
    *y += 20;
    for (i = 0; i < s->ntex; i++) {
        const stex *t = &s->texs[i];
        int slot = tex_acquire(t->path, t->baked, t->alpha != STEX_OPAQUE, t->key);
        Color c = tex_note(t, slot, buf, sizeof buf);
        float nw;
        if (draw) {
            nw = ui_text(FONT_UI, t->name, x, *y, TH.text) + 10;
            ui_text_fit(FONT_SMALL, buf, x + nw, *y + 2, w - nw, c);
        }
        *y += 19;
        if (t->nfaces_nouv) {
            snprintf(buf, sizeof buf, "%d face%s with this material ha%s no UVs: drawn untextured", t->nfaces_nouv,
                     t->nfaces_nouv == 1 ? "" : "s", t->nfaces_nouv == 1 ? "s" : "ve");
            if (draw) ui_text_fit(FONT_SMALL, buf, x + 12, *y, w - 12, TH.warning);
            *y += 18;
        }
    }
    *y += 6;
}

static float info_pass(app *a, Rectangle r, int draw) {
    const sdoc *d = model_doc(a->m);
    float x = r.x + INFO_PAD, y = r.y + 10, w = r.width - 2 * INFO_PAD;
    char buf[200];
    const srow *row;
    int k = a->cur, l, i;

    if (draw) {
        DrawRectangleRec(r, TH.panel_alt);
        hline(r.x, r.y, r.width, TH.border);
    }
    if (!d || !d->nsteps || k < 1 || k > d->nsteps) {
        if (draw) ui_text(FONT_UI, d ? "This file has no steps." : "", x, y + 4, TH.dim);
        return 64;
    }
    row = &d->rows[k - 1];

    /* "STEP 12 OF 40" and the line on the right */
    snprintf(buf, sizeof buf, "STEP %d OF %d", k, d->nsteps);
    if (draw) ui_text(FONT_SMALL, buf, x, y, TH.faint);
    if (row->end_line > row->line) snprintf(buf, sizeof buf, "lines %d\xe2\x80\x93%d", row->line, row->end_line);
    else snprintf(buf, sizeof buf, "line %d", row->line);
    if (draw) ui_text(FONT_SMALL, buf, x + w - ui_measure(FONT_SMALL, buf), y, TH.faint);
    y += 20;

    /* the comment that describes it */
    if (row->comment_first) { /* consecutive lines form a paragraph; rules make headings */
        char text[2048];
        int len = 0;
        for (l = row->comment_first; l <= row->comment_last + 1; l++) {
            int n = 0, banner = 0;
            const char *s = l <= row->comment_last ? doc_line(d, l, &n) : NULL, *t = "";
            n = s ? comment_text(s, n, &t, &banner) : 0;
            if ((n == 0 || banner) && len) {
                para_n(FONT_UI, text, len, x, &y, w, 17, TH.comment, draw);
                len = 0;
                y += 3;
            }
            if (banner && n) {
                para_n(FONT_UI, t, n, x, &y, w, 17, (Color){168, 200, 172, 255}, draw);
                y += 3;
            } else if (n && len + n + 2 < (int)sizeof text) {
                if (len) text[len++] = ' ';
                memcpy(text + len, t, (size_t)n);
                len += n;
            }
        }
        y += 3;
    }

    /* its source, in a dark box */
    {
        float y1 = source_block(d, row, x, y, w, 0);
        if (draw) {
            DrawRectangleRounded((Rectangle){x, y, w, y1 - y}, 5.0f / (y1 - y), 6, (Color){17, 18, 21, 255});
            source_block(d, row, x, y, w, 1);
        }
        y = y1 + 12;
    }

    /* what happened */
    if (d->fail_step && k == d->fail_step) {
        para(FONT_UI, "This step failed. The view shows the model before it.", x, &y, w, 17, TH.error, draw);
        y += 4;
    } else if (d->fail_step && k > d->fail_step) {
        snprintf(buf, sizeof buf, "Not reached: the run stopped at step %d. The view shows the model before that step.", d->fail_step);
        para(FONT_UI, buf, x, &y, w, 17, TH.warning, draw);
        y += 4;
    }
    for (i = 0; i < d->ndiags; i++)
        if (d->diags[i].step == k) diag_block(&d->diags[i], x, &y, w, draw);
    if (k == d->nsteps || (d->fail_step && k >= d->fail_step)) { /* diagnostics of the file as a whole */
        int any = 0;
        for (i = 0; i < d->ndiags; i++) {
            if (d->diags[i].step != 0) continue;
            if (!any) {
                if (draw) ui_text(FONT_SMALL, "WHOLE FILE", x, y + 2, TH.faint);
                y += 20;
                any = 1;
            }
            diag_block(&d->diags[i], x, &y, w, draw);
        }
    }
    textures_block(a, x, &y, w, draw);
    return y - r.y + 6;
}

void ui_info(app *a) {
    BeginScissorMode((int)a->r_info.x, (int)a->r_info.y, (int)a->r_info.width, (int)a->r_info.height);
    info_pass(a, a->r_info, 1);
    EndScissorMode();
}

/* ------------------------------------------------------------------ the status bar */

void ui_status(app *a) {
    const sdoc *d = model_doc(a->m);
    Rectangle r = a->r_status;
    float x = r.x + 12, y = r.y + (r.height - ui_size(FONT_SMALL)) / 2 - 1, right;
    char buf[300];
    const snapshot *s = a->shown;
    DrawRectangleRec(r, TH.panel_alt);
    hline(r.x, r.y, r.width, TH.border);

    /* right side first, so the left side knows its room */
    snprintf(buf, sizeof buf, "%s%s%s%s%s%s  \xc2\xb7  H  help", a->cam.ortho ? "Ortho" : "Persp", a->opt.xray ? "  \xc2\xb7  X-ray" : "",
             a->opt.wire ? "  \xc2\xb7  Wire" : "", a->opt.edges ? "" : "  \xc2\xb7  No edges",
             a->opt.textures ? "" : "  \xc2\xb7  No textures", a->opt.others == OTHERS_SHOWN ? "" : a->opt.others ? "  \xc2\xb7  Others ghosted" : "  \xc2\xb7  Others hidden");
    right = r.x + r.width - 12 - ui_measure(FONT_SMALL, buf);
    ui_text(FONT_SMALL, buf, right, y, TH.faint);
    right -= 16;

    x += ui_text_fit(FONT_SMALL, model_name(a->m), x, y, 220, TH.text) + 10;
    if (!d) return;
    vline(x, r.y + 7, r.height - 14, TH.border);
    x += 10;
    if (d->nsteps && a->cur >= 1) {
        const srow *row = &d->rows[a->cur - 1];
        snprintf(buf, sizeof buf, "step %d/%d: %s (line %d)", a->cur, d->nsteps, row->op, row->line);
        x += ui_text_fit(FONT_SMALL, buf, x, y, right - x, TH.text) + 10;
    }
    if (s && (s->nobjects > 1 || (s->cur_object < 0 && s->nobjects > 0)) && x < right - 60) {
        vline(x, r.y + 7, r.height - 14, TH.border);
        x += 10;
        if (s->cur_object >= 0) snprintf(buf, sizeof buf, "object %s (%d of %d)", s->object_name, s->cur_object + 1, s->nobjects);
        else snprintf(buf, sizeof buf, "current object empty (%d other%s)", s->nobjects, s->nobjects == 1 ? "" : "s");
        x += ui_text_fit(FONT_SMALL, buf, x, y, right - x, TH.text) + 10;
    }
    if (s && x < right - 60) {
        vline(x, r.y + 7, r.height - 14, TH.border);
        x += 10;
        snprintf(buf, sizeof buf, "%d verts \xc2\xb7 %d faces \xc2\xb7 %d tris", s->nverts, s->nfaces, s->ntris);
        x += ui_text_fit(FONT_SMALL, buf, x, y, right - x, TH.dim) + 10;
    }
    if (s && x < right - 60) {
        vline(x, r.y + 7, r.height - 14, TH.border);
        x += 10;
        if (s->sel_kind != PLOB_NONE && s->sel_count > 0) {
            snprintf(buf, sizeof buf, "%d %s selected", s->sel_count, kind_name(s->sel_kind, s->sel_count));
            x += ui_text_fit(FONT_SMALL, buf, x, y, right - x, kind_color(s->sel_kind)) + 10;
        } else {
            x += ui_text_fit(FONT_SMALL, "nothing selected", x, y, right - x, TH.faint) + 10;
        }
    }
    /* the current step's most important diagnostic */
    if (d->nsteps && a->cur >= 1 && x < right - 80) {
        const sdiag *best = NULL;
        int i;
        for (i = 0; i < d->ndiags; i++) {
            const sdiag *g = &d->diags[i];
            if (g->step != a->cur) continue;
            if (!best || g->severity > best->severity) best = g;
        }
        if (!best && d->fail_step && a->cur > d->fail_step) {
            snprintf(buf, sizeof buf, "not reached (stopped at step %d)", d->fail_step);
            vline(x, r.y + 7, r.height - 14, TH.border);
            ui_text_fit(FONT_SMALL, buf, x + 10, y, right - x - 10, TH.warning);
        } else if (best) {
            vline(x, r.y + 7, r.height - 14, TH.border);
            x += 10;
            snprintf(buf, sizeof buf, "%s: %s", plob_severity_name(best->severity), best->message);
            ui_text_fit(FONT_SMALL, buf, x, y, right - x, sev_color(best->severity));
        }
    }
}

/* ------------------------------------------------------------------ overlays on the viewport */

static void spinner(Vector2 c, float r, double t, Color col) {
    float a0 = (float)fmod(t * 360.0, 360.0);
    DrawRing(c, r - 1.6f, r, a0, a0 + 250, 32, col);
}

static void load_errors_panel(app *a, float top) {
    Rectangle v = a->r_view;
    int n = model_load_error_count(a->m), i, shown = 0;
    float w = v.width - 36, x = v.x + 14, y, h;
    char buf[1200];
    const char *name = model_name(a->m);
    const char *hint = "Fix the file and save: it reloads by itself.";
    if (w > 820) w = 820;
    h = 66;
    for (i = 0; i < n && shown < 8; i++, shown++) {
        int st[16], ln[16];
        const sdiag *e = model_load_error(a->m, i);
        if (e->line) snprintf(buf, sizeof buf, "%s:%d:%d: %s", name, e->line, e->col, e->message);
        else snprintf(buf, sizeof buf, "%s: %s", name, e->message);
        h += ui_wrap(FONT_MONO, buf, w - 40, st, ln, 16) * 17 + 4;
    }
    if (n > shown) h += 20;
    y = top;
    ui_panel((Rectangle){x, y, w, h}, (Color){44, 22, 25, 242}, (Color){168, 62, 62, 255});
    DrawRectangleRec((Rectangle){x + 1, y + 6, 3, h - 12}, TH.error);
    ui_text(FONT_UI, model_ever_loaded(a->m) ? "Load failed \xe2\x80\x94 still showing the last good version" : "Load failed", x + 18, y + 11, TH.error);
    y += 36;
    for (i = 0, shown = 0; i < n && shown < 8; i++, shown++) {
        const sdiag *e = model_load_error(a->m, i);
        Color c = e->severity == PLOB_ERROR ? (Color){255, 214, 210, 255} : TH.warning;
        if (e->line) snprintf(buf, sizeof buf, "%s:%d:%d: %s", name, e->line, e->col, e->message);
        else snprintf(buf, sizeof buf, "%s: %s", name, e->message);
        para(FONT_MONO, buf, x + 18, &y, w - 40, 17, c, 1);
        y += 4;
    }
    if (n > shown) {
        snprintf(buf, sizeof buf, "and %d more", n - shown);
        ui_text(FONT_SMALL, buf, x + 18, y, TH.dim);
        y += 20;
    }
    ui_text(FONT_SMALL, hint, x + 18, y + 2, (Color){210, 170, 170, 200});
}

void ui_overlays(app *a, const vframe *f) {
    const sdoc *d = model_doc(a->m);
    Rectangle v = a->r_view;
    const snapshot *s = a->shown;
    float x = v.x + 18, y = v.y + 14;
    char buf[300];

    BeginScissorMode((int)v.x, (int)v.y, (int)v.width, (int)v.height);
    /* HUD: the step, its arguments and the selection */
    if (d && d->nsteps && a->cur >= 1) {
        const srow *row = &d->rows[a->cur - 1];
        float w;
        snprintf(buf, sizeof buf, "%d", a->cur);
        w = hud_text(FONT_TITLE, buf, x, y, (Color){255, 255, 255, 150});
        hud_text_fit(FONT_TITLE, row->op, x + w + 8, y, v.width * 0.5f, (Color){255, 255, 255, 235});
        y += 21;
        if (row->args[0]) {
            hud_text_fit(FONT_MONO, row->args, x, y, v.width * 0.55f, (Color){230, 233, 238, 185});
            y += 18;
        }
        if (s && s->gen == d->gen && s->step == doc_effective_step(d, a->cur)) {
            y += 3;
            if (s->sel_kind != PLOB_NONE && s->sel_count > 0) {
                Color kc = kind_color(s->sel_kind);
                if (d->fail_step && a->cur > d->fail_step)
                    snprintf(buf, sizeof buf, "%d %s selected before step %d", s->sel_count, kind_name(s->sel_kind, s->sel_count), d->fail_step);
                else
                    snprintf(buf, sizeof buf, "%d %s selected%s", s->sel_count, kind_name(s->sel_kind, s->sel_count),
                             d->fail_step && a->cur == d->fail_step ? " before it" : "");
                DrawCircleV((Vector2){x + 4, y + 8}, 5, (Color){12, 13, 16, 90});
                DrawCircleV((Vector2){x + 4, y + 8}, 4, kc);
                hud_text(FONT_UI, buf, x + 14, y, kc);
            } else {
                hud_text(FONT_UI, "nothing selected", x, y, (Color){255, 255, 255, 120});
            }
            y += 20;
            if (s->nobjects > 1 || (s->cur_object < 0 && s->nobjects > 0)) { /* which object the step works on */
                int others = s->nobjects - (s->cur_object >= 0), mode = others_mode(&a->opt, s);
                float ow;
                if (s->cur_object >= 0) {
                    ow = hud_text(FONT_UI, "object ", x, y, (Color){255, 255, 255, 130});
                    ow += hud_text(FONT_UI, s->object_name, x + ow, y, (Color){255, 255, 255, 230});
                } else {
                    ow = hud_text(FONT_UI, "the current object is empty", x, y, (Color){255, 255, 255, 160});
                }
                snprintf(buf, sizeof buf, "   %d other%s %s", others, others == 1 ? "" : "s", mode == OTHERS_HIDDEN ? "hidden (O shows)" : mode == OTHERS_SHOWN ? "shown (O ghosts)" : "ghosted (O hides)");
                hud_text(FONT_SMALL, buf, x + ow, y + 2, (Color){255, 255, 255, 120});
                y += 20;
            }
            if (s->ntex) { /* images that can't be shown */
                int i, shown = 0, bad = 0;
                for (i = 0; i < s->ntex; i++) {
                    const stex *t = &s->texs[i];
                    int slot = tex_acquire(t->path, t->baked, t->alpha != STEX_OPAQUE, t->key), st = tex_state(slot);
                    if (st == TEX_OK || st == TEX_LOADING || !t->nfaces) continue;
                    bad++;
                    if (shown == 3) continue;
                    {
                        char head[128], note[1400];
                        Color c = tex_note(t, slot, note, sizeof note);
                        snprintf(head, sizeof head, "texture %s: ", t->name);
                        DrawRectangleRec((Rectangle){x, y + 4, 9, 9}, st == TEX_UNBAKED ? (Color){150, 152, 156, 255} : (Color){236, 0, 236, 255});
                        hud_text_fit(FONT_SMALL, head, x + 15, y + 1, v.width * 0.3f, (Color){255, 255, 255, 170});
                        hud_text_fit(FONT_SMALL, note, x + 15 + ui_measure(FONT_SMALL, head), y + 1, v.width * 0.5f, c);
                    }
                    shown++;
                    y += 18;
                }
                if (bad > shown) {
                    snprintf(buf, sizeof buf, "and %d more textures", bad - shown);
                    hud_text(FONT_SMALL, buf, x + 15, y + 1, (Color){255, 255, 255, 120});
                    y += 18;
                }
            }
        }
        /* a failed or unreached step */
        if (d->fail_step && a->cur >= d->fail_step) {
            const sdiag *err = NULL;
            int i, lines, st[8], ln[8];
            float bw = v.width * 0.5f, bh;
            if (bw < 360) bw = 360;
            if (bw > v.width - 36) bw = v.width - 36;
            for (i = 0; i < d->ndiags; i++)
                if (d->diags[i].step == d->fail_step && d->diags[i].severity == PLOB_ERROR) {
                    err = &d->diags[i];
                    break;
                }
            if (a->cur == d->fail_step) snprintf(buf, sizeof buf, "Step %d failed", d->fail_step);
            else snprintf(buf, sizeof buf, "Not reached \xe2\x80\x94 the run stopped at step %d", d->fail_step);
            lines = err ? ui_wrap(FONT_UI, err->message, bw - 30, st, ln, 8) : 0;
            bh = 52 + lines * 17;
            y += 6;
            ui_panel((Rectangle){x - 4, y, bw, bh}, (Color){48, 24, 27, 236}, (Color){150, 58, 58, 255});
            DrawRectangleRec((Rectangle){x - 3, y + 6, 3, bh - 12}, a->cur == d->fail_step ? TH.error : TH.warning);
            ui_text(FONT_UI, buf, x + 12, y + 9, a->cur == d->fail_step ? TH.error : TH.warning);
            if (err) {
                float yy = y + 28;
                for (i = 0; i < lines; i++, yy += 17) ui_text_n(FONT_UI, err->message + st[i], ln[i], x + 12, yy, (Color){236, 220, 220, 255});
            }
            if (a->cur == d->fail_step) snprintf(buf, sizeof buf, "Showing the model before it.");
            else snprintf(buf, sizeof buf, "Showing the model before step %d.", d->fail_step);
            ui_text(FONT_SMALL, buf, x + 12, y + bh - 19, (Color){210, 170, 170, 200});
            y += bh;
            if (err && err->has_at && a->cur == d->fail_step) { /* where it happened */
                int vis;
                Vector2 p = vframe_project(f, (Vector3){err->at[0], err->at[1], err->at[2]}, &vis);
                if (vis) {
                    float pulse = 0.5f + 0.5f * sinf((float)a->now * 5.0f);
                    DrawRing(p, 9 + 3 * pulse, 11.5f + 3 * pulse, 0, 360, 40, fade(TH.error, 0.9f));
                    DrawLineEx((Vector2){p.x - 22, p.y}, (Vector2){p.x - 8, p.y}, 2, TH.error);
                    DrawLineEx((Vector2){p.x + 8, p.y}, (Vector2){p.x + 22, p.y}, 2, TH.error);
                    DrawLineEx((Vector2){p.x, p.y - 22}, (Vector2){p.x, p.y - 8}, 2, TH.error);
                    DrawLineEx((Vector2){p.x, p.y + 8}, (Vector2){p.x, p.y + 22}, 2, TH.error);
                }
            }
        }
    }

    /* top right: the view and the display modes */
    {
        float rx = v.x + v.width - 16, ty = v.y + 14, w;
        snprintf(buf, sizeof buf, "%s \xc2\xb7 %s", a->cam.name ? a->cam.name : "User", a->cam.ortho ? "Orthographic" : "Perspective");
        w = ui_measure(FONT_UI, buf);
        hud_text(FONT_UI, buf, rx - w, ty, (Color){255, 255, 255, 175});
        ty += 22;
        {
            const char *chips[6];
            char mirror[48];
            int nc = 0, i;
            if (s && s->sym_axis >= 0) {
                snprintf(mirror, sizeof mirror, "Mirror %c = %g", "xyz"[s->sym_axis], s->sym_at);
                chips[nc++] = mirror;
            }
            if (a->opt.xray) chips[nc++] = "X-ray";
            if (a->opt.wire) chips[nc++] = "Wireframe";
            if (!a->opt.edges) chips[nc++] = "Edges off";
            if (!a->opt.textures && s && s->ntex) chips[nc++] = "Textures off";
            if (!a->opt.others && s && s->nghost_tv) chips[nc++] = "Others hidden";
            for (i = 0; i < nc; i++) {
                float cw = ui_measure(FONT_SMALL, chips[i]) + 16;
                ui_panel((Rectangle){rx - cw, ty, cw, 19}, (Color){20, 22, 26, 170}, (Color){255, 255, 255, 40});
                ui_text(FONT_SMALL, chips[i], rx - cw + 8, ty + 3, (Color){230, 233, 238, 220});
                rx -= cw + 6;
            }
        }
    }

    /* nothing to show */
    if (s && s->ntv == 0 && s->nloose == 0 && s->nmarkers == 0) {
        const char *t = s->nghost_tv ? "The current object is empty at this step" : "Empty model at this step";
        float w = ui_measure(FONT_UI, t);
        ui_text(FONT_UI, t, v.x + (v.width - w) / 2, v.y + v.height / 2 - 8, (Color){255, 255, 255, 120});
    }
    if (!d && !model_load_failed(a->m)) {
        const char *t = "Loading\xe2\x80\xa6";
        float w = ui_measure(FONT_TITLE, t);
        ui_text(FONT_TITLE, t, v.x + (v.width - w) / 2, v.y + v.height / 2 - 10, (Color){255, 255, 255, 150});
    }

    /* computing */
    if (d && !(s && s->gen == d->gen && s->step == doc_effective_step(d, a->cur))) {
        float w;
        snprintf(buf, sizeof buf, "Computing step %d\xe2\x80\xa6", doc_effective_step(d, a->cur));
        w = ui_measure(FONT_SMALL, buf);
        ui_panel((Rectangle){v.x + v.width - w - 52, v.y + v.height - 40, w + 38, 24}, (Color){20, 22, 26, 200}, (Color){255, 255, 255, 30});
        spinner((Vector2){v.x + v.width - w - 37, v.y + v.height - 28}, 6.5f, a->now, TH.accent);
        ui_text(FONT_SMALL, buf, v.x + v.width - w - 24, v.y + v.height - 35, TH.text);
    }

    /* reloaded */
    if (a->now < a->toast_time + 2.2) {
        float t = (float)(a->now - a->toast_time), alpha = t < 1.6f ? 1 : 1 - (t - 1.6f) / 0.6f;
        float w = ui_measure(FONT_UI, a->toast) + 36;
        Rectangle tr = {v.x + (v.width - w) / 2, v.y + v.height - 48, w, 28};
        ui_panel(tr, fade((Color){32, 58, 44, 240}, alpha), fade((Color){90, 170, 120, 255}, alpha));
        DrawCircleV((Vector2){tr.x + 15, tr.y + 14}, 3.5f, fade(TH.ok, alpha));
        ui_text(FONT_UI, a->toast, tr.x + 25, tr.y + 6, fade((Color){220, 245, 228, 255}, alpha));
    }

    if (model_load_failed(a->m)) load_errors_panel(a, y > v.y + 44 ? y + 8 : v.y + 44);
    EndScissorMode();
}

/* ------------------------------------------------------------------ help */

/* One section of the help: a heading and key / description rows. Returns the bottom. */
static float help_section(const char *const (*rows)[2], int n, float x, float y, float w, float keyw, int draw) {
    int i;
    for (i = 0; i < n; i++) {
        if (rows[i][0][0] == '#') {
            if (i) y += 12;
            if (draw) {
                float hw = ui_measure(FONT_SMALL, rows[i][1]);
                ui_text(FONT_SMALL, rows[i][1], x, y + 4, TH.accent);
                hline(x + hw + 10, y + 11, w - hw - 10, TH.border);
            }
            y += 24;
            continue;
        }
        if (draw) {
            ui_text(FONT_UI, rows[i][0], x, y, TH.text);
            ui_text_fit(FONT_UI, rows[i][1], x + keyw, y, w - keyw, TH.dim);
        }
        y += 21;
    }
    return y;
}

void ui_help(app *a) {
    static const char *const steps[][2] = {
        {"#", "Steps"},
        {"\xe2\x86\x91  \xe2\x86\x93   or   K  J", "previous / next step"},
        {"Page Up  /  Page Down", "back / forward 10 steps"},
        {"Ctrl+Home  /  Ctrl+End", "first / last step  (also \xe2\x8c\x98\xe2\x86\x91 / \xe2\x8c\x98\xe2\x86\x93)"},
        {"Space", "play through the steps / stop"},
        {"Click a step", "go to it; hold and drag to scrub"},
    };
    static const char *const camera[][2] = {
        {"#", "Camera"},
        {"Left drag", "orbit"},
        {"Right or middle drag", "pan  (also Shift + left drag)"},
        {"Wheel", "zoom toward the cursor"},
        {"F", "frame the selection (or everything)"},
        {"Home  or  .", "frame everything"},
        {"1   3   7", "front / right / top view"},
        {"Ctrl + 1  3  7", "back / left / bottom view"},
        {"5", "orthographic / perspective"},
    };
    static const char *const display[][2] = {
        {"#", "Display"},
        {"W", "wireframe: show the triangulation"},
        {"E", "polygon edges on / off"},
        {"X", "x-ray: see the selection through the model"},
        {"T", "textures on / off (off: material colors)"},
        {"O", "other objects: shown, ghosted, hidden"},
        {"H", "this help  (Esc closes it)"},
    };
    const int ns = (int)(sizeof steps / sizeof steps[0]), nc = (int)(sizeof camera / sizeof camera[0]),
              nd = (int)(sizeof display / sizeof display[0]);
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight(), keyw = 0, pw, ph, x, y, h1, two;
    int i;
    if (!a->help) return;
    for (i = 1; i < ns; i++) keyw = fmaxf(keyw, ui_measure(FONT_UI, steps[i][0]));
    for (i = 1; i < nc; i++) keyw = fmaxf(keyw, ui_measure(FONT_UI, camera[i][0]));
    keyw += 24;
    /* one column if it fits the window's height, else two */
    h1 = help_section(steps, ns, 0, 0, 0, 0, 0);
    h1 = help_section(camera, nc, 0, h1 + 12, 0, 0, 0);
    h1 = help_section(display, nd, 0, h1 + 12, 0, 0, 0);
    two = h1 + 96 > H - 16;
    if (!two) {
        pw = fminf(keyw + 300 + 56, W - 16);
        ph = h1 + 84;
    } else {
        float hl = help_section(display, nd, 0, help_section(steps, ns, 0, 0, 0, 0, 0) + 12, 0, 0, 0);
        float hr = help_section(camera, nc, 0, 0, 0, 0, 0);
        pw = fminf(2 * (keyw + 240) + 84, W - 16);
        ph = fmaxf(hl, hr) + 84;
    }
    x = (W - pw) / 2;
    y = fmaxf((H - ph) / 2, 8);
    DrawRectangle(0, 0, (int)W, (int)H, (Color){8, 9, 11, 150});
    ui_panel((Rectangle){x, y, pw, ph}, (Color){30, 32, 37, 250}, (Color){62, 66, 74, 255});
    ui_text(FONT_TITLE, "Polylab Studio", x + 28, y + 20, TH.text);
    ui_text(FONT_SMALL, "Esc or H to close", x + pw - 28 - ui_measure(FONT_SMALL, "Esc or H to close"), y + 23, TH.faint);
    y += 56;
    if (!two) {
        float w = pw - 56;
        float yy = help_section(steps, ns, x + 28, y, w, keyw, 1);
        yy = help_section(camera, nc, x + 28, yy + 12, w, keyw, 1);
        help_section(display, nd, x + 28, yy + 12, w, keyw, 1);
    } else {
        float cw = (pw - 84) / 2;
        float yy = help_section(steps, ns, x + 28, y, cw, keyw, 1);
        help_section(display, nd, x + 28, yy + 12, cw, keyw, 1);
        help_section(camera, nc, x + 56 + cw, y, cw, keyw, 1);
    }
}
