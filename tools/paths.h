/* Where the tools find a model's files and put what they make from it (tools/paths.c). Shared by
 * the plob CLI and Polylab Studio. */
#ifndef PLOB_PATHS_H
#define PLOB_PATHS_H

#include <stddef.h>

void model_dir(const char *model, char *out, size_t n);   /* "." when the path has no directory */
void model_stem(const char *model, char *out, size_t n);  /* file name without .plob */
/* A file texture's path: `file` as written in the model, relative to the model's directory. */
void texture_file_path(const char *model, const char *file, char *out, size_t n);
/* Where texture `texture` of the model is baked to: bake_dir/NAME.TEX.png when bake_dir is given,
 * else in the model's project's out/bake/ (see paths.c). */
void baked_texture_path(const char *model, const char *bake_dir, const char *texture, char *out, size_t n);
/* Create the directories above a file path that don't exist yet. 0 on success. */
int make_parent_dirs(const char *path);

#endif
