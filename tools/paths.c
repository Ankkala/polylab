/* Where the tools find a model's files and put what they make from it.
 *
 * A file texture (`texture 'x', file: 'a/b.png'`) is source art, read relative to the model's
 * directory. A baked texture is a build output and never lives with the sources: texture T of
 * model DIR/NAME.plob is baked to PROJECT/out/bake/REL/NAME.T.png, where PROJECT is the nearest
 * directory at or above DIR that contains .git (out/ is outside version control) and REL is DIR
 * relative to it; without a repository, PROJECT is DIR itself. So models/house.plob in this
 * repository bakes to out/bake/models/house.wallTile.png, and every tool finds that file wherever
 * it is run from. */
#if !defined(_WIN32)
#define _DEFAULT_SOURCE 1 /* realpath, getcwd under -std=c11 */
#define _DARWIN_C_SOURCE 1
#endif
#include "paths.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#define getcwd _getcwd
#define make_dir(d) _mkdir(d)
#else
#include <dirent.h>
#include <strings.h>
#include <unistd.h>
#define make_dir(d) mkdir(d, 0755)
#endif
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static int is_sep(char c) {
#if defined(_WIN32)
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static int is_absolute(const char *p) {
#if defined(_WIN32)
    if (p[0] && p[1] == ':') return 1;
#endif
    return is_sep(p[0]);
}

void model_dir(const char *model, char *out, size_t n) {
    size_t i = strlen(model);
    while (i > 0 && !is_sep(model[i - 1])) i--;
    if (i == 0) snprintf(out, n, ".");
    else snprintf(out, n, "%.*s", (int)(i - 1 > 0 ? i - 1 : 1), model);
}

void model_stem(const char *model, char *out, size_t n) {
    size_t len = strlen(model), i = len;
    const char *b;
    while (i > 0 && !is_sep(model[i - 1])) i--;
    b = model + i;
    len = strlen(b);
    if (len > 5 && !strcmp(b + len - 5, ".plob")) len -= 5;
    snprintf(out, n, "%.*s", (int)len, b);
}

void texture_file_path(const char *model, const char *file, char *out, size_t n) {
    char dir[1024];
    if (is_absolute(file)) {
        snprintf(out, n, "%s", file);
        return;
    }
    model_dir(model, dir, sizeof dir);
    if (!strcmp(dir, ".")) snprintf(out, n, "%s", file);
    else snprintf(out, n, "%s/%s", dir, file);
}

static int exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

/* The absolute form of an existing directory, or 0. */
static int absolute_dir(const char *dir, char *out, size_t n) {
#if defined(_WIN32)
    return _fullpath(out, dir, n) != NULL;
#else
    char buf[PATH_MAX];
    if (!realpath(dir, buf)) return 0;
    snprintf(out, n, "%s", buf);
    return 1;
#endif
}

/* Length of the root prefix of an absolute path ("/" or "C:\"). */
static size_t root_len(const char *p) {
#if defined(_WIN32)
    if (p[0] && p[1] == ':') return is_sep(p[2]) ? 3 : 2;
#endif
    return is_sep(p[0]) ? 1 : 0;
}

/* The length of the prefix of the absolute directory `abs` that is the nearest directory with
 * .git (the project root), or 0 if there is none. */
static size_t project_root_len(const char *abs) {
    char cur[PATH_MAX], probe[PATH_MAX + 8];
    size_t rl = root_len(abs), len;
    snprintf(cur, sizeof cur, "%s", abs);
    for (;;) { /* up from the directory to the first one with .git */
        len = strlen(cur);
        snprintf(probe, sizeof probe, "%s%s.git", cur, len > 0 && is_sep(cur[len - 1]) ? "" : "/");
        if (exists(probe)) return len;
        if (len <= rl) return 0;
        while (len > rl && !is_sep(cur[len - 1])) len--;
        if (len > rl) len--; /* drop the separator too, unless it is the root's */
        cur[len] = 0;
    }
}

/* The directory a model's baked textures go to (see the top of the file). */
static void bake_output_dir(const char *model, char *out, size_t n) {
    char dir[1024], abs[PATH_MAX], res[PATH_MAX + 64], cwd[PATH_MAX];
    size_t proj = 0, len;
    model_dir(model, dir, sizeof dir);
    if (!absolute_dir(dir, abs, sizeof abs)) { /* the model's directory doesn't exist */
        snprintf(out, n, "%s/out/bake", dir);
        return;
    }
    proj = project_root_len(abs);
    if (!proj) proj = strlen(abs);
    if (proj < strlen(abs)) /* the model is below the project's top */
        snprintf(res, sizeof res, "%.*s%sout/bake/%s", (int)proj, abs, proj > 0 && is_sep(abs[proj - 1]) ? "" : "/",
                 abs + proj + (is_sep(abs[proj]) ? 1 : 0));
    else snprintf(res, sizeof res, "%s%sout/bake", abs, proj > 0 && is_sep(abs[proj - 1]) ? "" : "/");
    /* shown and opened relative to the working directory when it is below it */
    if (getcwd(cwd, sizeof cwd)) {
        len = strlen(cwd);
        if (len > 0 && !strncmp(res, cwd, len) && is_sep(res[len])) {
            snprintf(out, n, "%s", res + len + 1);
            return;
        }
    }
    snprintf(out, n, "%s", res);
}

void baked_texture_path(const char *model, const char *bake_dir, const char *texture, char *out, size_t n) {
    char dir[PATH_MAX + 64], stem[512];
    if (bake_dir) snprintf(dir, sizeof dir, "%s", bake_dir);
    else bake_output_dir(model, dir, sizeof dir);
    model_stem(model, stem, sizeof stem);
    snprintf(out, n, "%s/%s.%s.png", dir, stem, texture);
}

static int path_fail(char *err, size_t errlen, const char *fmt, ...) {
    if (err && errlen) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err, errlen, fmt, ap);
        va_end(ap);
    }
    return -1;
}

int tools_resolve(const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen) {
    char dir[1024], cur[PATH_MAX], seg[512], abs_from[PATH_MAX], abs[PATH_MAX];
    const char *p = path;
    size_t proj;
    model_dir(from, dir, sizeof dir);
    snprintf(cur, sizeof cur, "%s", dir);
    while (*p) { /* segment by segment, so each name can be checked against the disk */
        size_t n = 0;
        while (p[n] && p[n] != '/') n++;
        if (n == 0 || n >= sizeof seg) return path_fail(err, errlen, "bad path '%s'", path);
        memcpy(seg, p, n);
        seg[n] = 0;
        p += n + (p[n] == '/');
        if (strcmp(seg, "..") != 0) {
#if !defined(_WIN32)
            DIR *d = opendir(cur);
            struct dirent *e;
            char other[512] = "";
            int found = 0;
            if (!d) return path_fail(err, errlen, "%s: can't read the directory %s", path, cur);
            while ((e = readdir(d)) != NULL) {
                if (!strcmp(e->d_name, seg)) found = 1;
                else if (!strcasecmp(e->d_name, seg)) snprintf(other, sizeof other, "%s", e->d_name);
            }
            closedir(d);
            if (!found && other[0])
                return path_fail(err, errlen, "%s: '%s' is '%s' on disk; paths must match the case exactly (Linux won't find it)", path,
                                 seg, other);
            if (!found) return path_fail(err, errlen, "%s doesn't exist (no '%s' in %s)", path, seg, cur);
#endif
        }
        if (strlen(cur) + n + 2 >= sizeof cur) return path_fail(err, errlen, "path too long");
        strcat(cur, "/");
        strcat(cur, seg);
    }
    if (!absolute_dir(cur, abs, sizeof abs)) return path_fail(err, errlen, "%s doesn't exist", path);
    if (absolute_dir(dir, abs_from, sizeof abs_from) && (proj = project_root_len(abs_from)) > 0) {
        if (strncmp(abs, abs_from, proj) != 0 || (abs[proj] && !is_sep(abs[proj])))
            return path_fail(err, errlen, "%s leads out of the project (%.*s)", path, (int)proj, abs_from);
    }
    snprintf(id, idlen, "%s", abs);
    return 0;
}

static int host_resolve(void *user, const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen) {
    (void)user;
    return tools_resolve(from, path, id, idlen, err, errlen);
}

static int host_fetch(void *user, const char *id, plob_bytes *out, char *err, size_t errlen) {
    FILE *f = fopen(id, "rb");
    long n;
    uint8_t *data;
    (void)user;
    if (!f) return path_fail(err, errlen, "can't open %s", id);
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return path_fail(err, errlen, "can't read %s", id);
    }
    data = (uint8_t *)malloc((size_t)n + 1);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        fclose(f);
        return path_fail(err, errlen, "can't read %s", id);
    }
    fclose(f);
    out->data = data;
    out->size = (size_t)n;
    return 0;
}

static void host_release(void *user, const char *id, plob_bytes *b) {
    (void)user;
    (void)id;
    free((void *)b->data);
    b->data = NULL;
}

plob_host tools_host(void) {
    plob_host h;
    memset(&h, 0, sizeof h);
    h.resolve = host_resolve;
    h.fetch = host_fetch;
    h.release = host_release;
    return h;
}

/* the file name of a path, after its last separator */
const char *base_name(const char *path) {
    const char *s = strrchr(path, '/');
#if defined(_WIN32)
    const char *b = strrchr(path, '\\');
    if (b && (!s || b > s)) s = b;
#endif
    return s ? s + 1 : path;
}

plob_result *tools_run(const plob_program *p, int last) {
    plob_host h = tools_host();
    return plob_run_with(p, last, &h);
}

int make_parent_dirs(const char *path) {
    char buf[PATH_MAX];
    size_t i, start;
    snprintf(buf, sizeof buf, "%s", path);
    start = root_len(buf);
    for (i = start; buf[i]; i++) {
        if (!is_sep(buf[i]) || i == start) continue;
        buf[i] = 0;
        if (!exists(buf) && make_dir(buf) != 0 && !exists(buf)) return 1;
        buf[i] = '/';
    }
    return 0;
}
