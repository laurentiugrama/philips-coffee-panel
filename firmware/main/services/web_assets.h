/* The web pages, gzip, packed by tools/panel_conf.py into web_assets.c (generated). */
#pragma once
#include <stddef.h>
typedef struct {
    const char *path; /* "/index.html" */
    const unsigned char *gz;
    size_t len;
} web_asset_t;
extern const web_asset_t WEB_ASSETS[]; /* ends with a NULL path */
