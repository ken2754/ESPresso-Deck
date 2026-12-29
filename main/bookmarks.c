#include "bookmarks.h"
#include "sd_storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

#define BOOKMARKS_PATH SD_META_DIR "/bookmarks.json"
#define BOOKMARKS_MAX_BYTES (64 * 1024)

static void set_defaults(reader_bookmark_t *bm)
{
    bm->permille = 0;
    bm->font_size_idx = 1; /* 20px default for reader */
    bm->raw_text = false;
}

bool bookmarks_load(const char *filename, reader_bookmark_t *out)
{
    if (!out) return false;
    set_defaults(out);
    if (!filename || !filename[0] || !sd_storage_is_mounted()) return false;

    char *json = NULL;
    size_t len = 0;
    if (sd_storage_read_file(BOOKMARKS_PATH, &json, &len, BOOKMARKS_MAX_BYTES) != ESP_OK || !json) {
        return false;
    }

    cJSON *root = cJSON_Parse(json);
    free(json);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return false;
    }

    cJSON *entry = cJSON_GetObjectItem(root, filename);
    bool found = false;
    if (entry && cJSON_IsObject(entry)) {
        cJSON *pm = cJSON_GetObjectItem(entry, "permille");
        cJSON *fi = cJSON_GetObjectItem(entry, "font_idx");
        cJSON *rt = cJSON_GetObjectItem(entry, "raw");
        if (pm && cJSON_IsNumber(pm)) {
            out->permille = pm->valueint;
            if (out->permille < 0) out->permille = 0;
            if (out->permille > 1000) out->permille = 1000;
        }
        if (fi && cJSON_IsNumber(fi)) {
            out->font_size_idx = fi->valueint;
            if (out->font_size_idx < 0) out->font_size_idx = 0;
            if (out->font_size_idx > 2) out->font_size_idx = 2;
        }
        if (rt && cJSON_IsBool(rt)) {
            out->raw_text = cJSON_IsTrue(rt);
        }
        found = true;
    }

    cJSON_Delete(root);
    return found;
}

bool bookmarks_save(const char *filename, const reader_bookmark_t *bm)
{
    if (!filename || !filename[0] || !bm || !sd_storage_is_mounted()) return false;

    cJSON *root = NULL;
    char *existing = NULL;
    size_t len = 0;
    if (sd_storage_read_file(BOOKMARKS_PATH, &existing, &len, BOOKMARKS_MAX_BYTES) == ESP_OK && existing) {
        root = cJSON_Parse(existing);
        free(existing);
    }
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        root = cJSON_CreateObject();
    }
    if (!root) return false;

    cJSON *entry = cJSON_CreateObject();
    if (!entry) {
        cJSON_Delete(root);
        return false;
    }
    cJSON_AddNumberToObject(entry, "permille", bm->permille);
    cJSON_AddNumberToObject(entry, "font_idx", bm->font_size_idx);
    cJSON_AddBoolToObject(entry, "raw", bm->raw_text);

    if (cJSON_HasObjectItem(root, filename)) {
        cJSON_ReplaceItemInObject(root, filename, entry);
    } else {
        cJSON_AddItemToObject(root, filename, entry);
    }

    char *out_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out_str) return false;

    esp_err_t err = sd_storage_write_file_atomic(BOOKMARKS_PATH, out_str, strlen(out_str));
    free(out_str);
    return (err == ESP_OK);
}
