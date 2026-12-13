#pragma once
#include <jansson.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

// Only public names copied from the bundled catalog enter a query. GitHub
// accepts several repo: qualifiers and returns matches in any order.
enum { STAR_BATCH = 9, STAR_URL = 1024, STAR_CACHE_LIMIT = 32768 };
static inline bool star_repo_valid(const char *name) {
    if (!name || !*name || strlen(name) > 140) return false;
    const char *slash = strchr(name, '/');
    if (!slash || slash == name || !slash[1] || strchr(slash+1, '/')) return false;
    return name[strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_./")] == 0;
}

static inline bool star_count_valid(json_t *n) {
    return json_is_integer(n) && json_integer_value(n) >= 0 && json_integer_value(n) <= INT_MAX;
}

static inline size_t star_query(const char **names, size_t count, char url[STAR_URL]) {
    size_t used = snprintf(url, STAR_URL, "https://api.github.com/search/repositories?per_page=%d&q=fork:true", STAR_BATCH);
    size_t i = 0;
    while (i < count && i < STAR_BATCH && star_repo_valid(names[i])) {
        size_t extra = 6 + strlen(names[i]); // +repo:
        if (used + extra >= STAR_URL) break;
        used += snprintf(url + used, STAR_URL - used, "+repo:%s", names[i++]);
    }
    return i;
}

// Missing, partial and invalid responses leave the previous values intact.
// A decline in stars (even to zero) is valid.
static inline size_t star_merge(json_t *counts, const char **names, size_t count, json_t *response) {
    size_t matched = 0;
    json_t *items = json_object_get(response, "items");
    if (!json_is_array(items) || json_array_size(items) > STAR_BATCH) return 0;
    for (size_t k = 0; k < count; k++) {
        size_t i; json_t *row;
        json_array_foreach(items, i, row) {
            const char *name = json_string_value(json_object_get(row, "full_name"));
            json_t *value = json_object_get(row, "stargazers_count");
            if (!name || strcasecmp(name, names[k]) || !star_count_valid(value) ||
                !json_is_false(json_object_get(row, "private"))) continue;
            if (!json_object_set(counts, names[k], value)) matched++;
            break;
        }
    }
    return matched;
}
