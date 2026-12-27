#ifndef PPOCR_ASSETS_H
#define PPOCR_ASSETS_H
#include <limits.h>
#include <stdbool.h>
#include <jansson.h>
typedef struct pp_files {
    char runtime[PATH_MAX], detection[PATH_MAX], recognition[PATH_MAX];
} pp_files;
bool pp_assets(json_t *offer, pp_files *files);
#endif
