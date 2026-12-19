/* Shared declarations of the plob command-line tool. */
#ifndef PLOB_TOOLS_H
#define PLOB_TOOLS_H

#include <stdio.h>
#include "plob3d.h"

char *read_file(const char *path, size_t *len);
plob_program *load_program(const char *path);
void print_diag(FILE *o, const char *file, const plob_diag *d, const plob_program *p);

#include <stdint.h>
uint32_t material_color(int index);

int cmd_ops(int argc, char **argv);
int cmd_render(int argc, char **argv);
int cmd_watch(int argc, char **argv);
int cmd_export(int argc, char **argv);

#endif
