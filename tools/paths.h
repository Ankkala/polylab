/* Where the tools find a model's files and put what they make from it (tools/paths.c). Shared by
 * the plob CLI and Polylab Studio. */
#ifndef PLOB_PATHS_H
#define PLOB_PATHS_H

#include <stddef.h>

#include "plob3d.h"

void model_dir(const char *model, char *out, size_t n);   /* "." when the path has no directory */
void model_stem(const char *model, char *out, size_t n);  /* file name without .plob */
/* A file texture's path: `file` as written in the model, relative to the model's directory. */
void texture_file_path(const char *model, const char *file, char *out, size_t n);
/* Where texture `texture` of the model is baked to: bake_dir/NAME.TEX.png when bake_dir is given,
 * else in the model's project's out/bake/ (see paths.c). */
void baked_texture_path(const char *model, const char *bake_dir, const char *texture, char *out, size_t n);
/* Create the directories above a file path that don't exist yet. 0 on success. */
int make_parent_dirs(const char *path);
/* A file referenced from the file `from` (spec/files.md): 0 and its canonical path in id, or -1
 * with a reason. The library checks the path rules; this checks the disk: the file exists, every
 * segment matches the name on disk exactly (so a path that works on a case-insensitive Mac also
 * works on Linux), and it stays inside the project (the directory with .git above `from`). */
int tools_resolve(const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen);
/* The tools' host for plob_run_with: tools_resolve, and files read from disk. */
plob_host tools_host(void);
/* plob_run_with the tools' host: the files a model uses (material files) resolve like textures */
plob_result *tools_run(const plob_program *p, int last);
const char *base_name(const char *path);

#endif
