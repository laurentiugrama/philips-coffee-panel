/* Host stand-in for the local store's NVS (store.c): blobs kept in memory, for tests that are not about the store. */
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static struct { char key[16]; unsigned char v[1024]; size_t n; } s_blob[8];

static int slot(const char *key, bool make)
{
    for (int i = 0; i < 8; i++)
        if (!strcmp(s_blob[i].key, key)) return i;
    for (int i = 0; make && i < 8; i++)
        if (!s_blob[i].key[0]) { strncpy(s_blob[i].key, key, sizeof s_blob[i].key - 1); return i; }
    return -1;
}
bool store_nvs_get(const char *key, void *buf, size_t *n)
{
    int i = slot(key, false);
    if (i < 0 || s_blob[i].n > *n) return false;
    memcpy(buf, s_blob[i].v, s_blob[i].n);
    *n = s_blob[i].n;
    return true;
}
void store_nvs_set(const char *key, const void *buf, size_t n)
{
    int i = slot(key, true);
    if (i < 0 || n > sizeof s_blob[i].v) return;
    memcpy(s_blob[i].v, buf, n);
    s_blob[i].n = n;
}
void store_nvs_commit(void) {}
void nvs_mem_clear(void) { memset(s_blob, 0, sizeof s_blob); }
