#pragma once
#include <jansson.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

// Same metric as the site's default "All files": every uploaded file in
// every public release, including prereleases, checksums and QR images.
#define PORT_COUNT_MAX 9007199254740991LL
enum { RELEASE_PAGE = 12, PORT_RELEASE_LIMIT = 512 };
typedef struct {
    json_int_t ids[PORT_RELEASE_LIMIT], total;
    unsigned count;
    bool has_files;
} PortDownloads;

static inline bool download_value(json_t *n) {
    return json_is_integer(n) && json_integer_value(n) >= 0 && json_integer_value(n) <= PORT_COUNT_MAX;
}

// The caller discards the entire accumulator on an invalid or repeated page.
// Do not let a release inserted at the head between requests count twice.
static inline bool download_page(PortDownloads *stats, json_t *rows) {
    if (!json_is_array(rows) || json_array_size(rows) > RELEASE_PAGE) return false;
    unsigned before = stats->count;
    size_t i, j;
    json_t *row, *file;
    json_array_foreach(rows, i, row) {
        json_t *id = json_object_get(row, "id");
        if (!download_value(id) || !json_is_boolean(json_object_get(row, "draft"))) return false;
        unsigned k = 0;
        while (k < stats->count && stats->ids[k] != json_integer_value(id)) k++;
        if (k < stats->count) continue;
        if (stats->count == PORT_RELEASE_LIMIT) return false;
        stats->ids[stats->count++] = json_integer_value(id);
        if (json_is_true(json_object_get(row,"draft"))) continue;
        json_t *assets = json_object_get(row,"assets");
        if (!json_is_array(assets) || !json_string_length(json_object_get(row,"tag_name")) ||
            !json_is_boolean(json_object_get(row,"prerelease"))) return false;
        json_array_foreach(assets, j, file) {
            const char *state = json_string_value(json_object_get(file,"state"));
            if (!state) return false;
            if (strcmp(state,"uploaded")) continue;
            json_t *n = json_object_get(file,"download_count");
            if (!json_string_length(json_object_get(file,"name")) || !download_value(n) ||
                json_integer_value(n) > PORT_COUNT_MAX - stats->total) return false;
            stats->total += json_integer_value(n);
            stats->has_files = true;
        }
    }
    return json_array_size(rows) < RELEASE_PAGE || stats->count > before;
}

static inline void format_downloads(char out[24], json_int_t n) {
    char raw[24];
    int len = snprintf(raw, sizeof raw, "%lld", (long long)n);
    unsigned pos = 0;
    for (int i=0; i<len; ++i) {
        if (i && (len-i)%3 == 0) out[pos++] = ',';
        out[pos++] = raw[i];
    }
    out[pos] = 0;
}
