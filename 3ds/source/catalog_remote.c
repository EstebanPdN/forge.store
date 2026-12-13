#include "catalog_remote.h"
#include "catalog.h"
#include "install.h"
#include "network.h"
#include "reader_cache.h"
#include <time.h>
#include "site_progress.h"
#include "catalog_stars.h"
#include "store_version.h"
// The repository's catalog is kept current by a scheduled GitHub Action that follows
// every listed repository and my website's Progress page. The store reads that file from raw.githubusercontent.com
// (no API rate limit) on launch and every 30 minutes, and adopts newer releases, install
// plans and detection data for the apps it already ships. Art and text stay bundled.
#define URL "https://raw.githubusercontent.com/EstebanPdN/forge.store/main/catalog/forge-store.json"
#define CACHE DATA_DIR "/catalog-" STORE_VERSION ".cache"
#define LIMIT (2u * 1024u * 1024u)
#define PERIOD 1800.f
#define SITE "https://estebanpdn.github.io/"
static Thread worker;
static bool stop, ready, from_cache_done;
static json_t *result;
static SiteProgress site[SITE_PROGRESS_MAX];  // worker writes before ready, main reads after
static int site_count;
static bool site_done;
static char worker_note[128], note[128] = "idle";  // last outcome, for the test log
static float next_at;
typedef struct { char *data; size_t length, capacity; } Buffer;
static bool stopped(void) { return __atomic_load_n(&stop, __ATOMIC_ACQUIRE); }
static size_t receive(char *p, size_t size, size_t count, void *ctx) {
    Buffer *b = ctx;
    bg_wait();
    if (stopped() || (size && count > SIZE_MAX / size)) return 0;
    size_t n = size * count;
    if (n > LIMIT - b->length) return 0;
    if (b->length + n + 1 > b->capacity) {
        size_t cap = b->capacity ? b->capacity * 2 : 65536;
        if (cap < b->length + n + 1) cap = b->length + n + 1;
        char *q = realloc(b->data, cap);
        if (!q) return 0;
        b->data = q; b->capacity = cap;
    }
    memcpy(b->data + b->length, p, n);
    b->length += n; b->data[b->length] = 0;
    return n;
}
static int progress(void *ctx, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) {
    (void)ctx; (void)a; (void)b; (void)c; (void)d;
    bg_wait();
    return stopped();
}
static json_t *parse(const char *data, size_t length) {
    json_t *j = json_loadb(data, length, JSON_REJECT_DUPLICATES, NULL);
    const char *format = json_string_value(json_object_get(j, "format"));
    if (!format || strcmp(format, "forge-store/1") || !json_is_array(json_object_get(j, "apps"))) {
        json_decref(j);
        return NULL;
    }
    return j;
}
// One bounded HTTPS GET into a NUL-terminated buffer; NULL on any failure.
static char *fetch(const char *url, size_t *length) {
    CURL *c = curl_easy_init();
    Buffer b = {0};
    if (!c) return NULL;
    network_options(c);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 6L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress);
    long code = 0;
    CURLcode rc = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK || code != 200 || !b.data || stopped()) {
        snprintf(worker_note, sizeof worker_note, "%.48s: curl %d http %ld", url + 8, (int)rc, code);
        free(b.data);
        return NULL;
    }
    *length = b.length;
    return b.data;
}
// The remote worker owns this snapshot until joined. Never pass a live App
// or a borrowed catalog string to the worker.
static json_t *stars;
static unsigned star_hits;
static float stars_at;
enum RemoteTask { LOCAL_CATALOG, LIVE_CATALOG, LIVE_STARS };
static enum RemoteTask task;

static const char *stars_repo(json_t *app) {
    const char *name = json_string_value(json_object_get(app, "starsRepo"));
    return name ? name : json_string_value(json_object_get(app, "repo"));
}
static void stars_prepare(void) {
    // Include hidden entries in the snapshot without making them visible.
    stars = json_object();
    size_t i;
    json_t *app;
    json_array_foreach(json_object_get(CATALOG, "apps"), i, app) {
        const char *name = stars_repo(app);
        json_t *n = json_object_get(app, "stars");
        if (star_repo_valid(name))
            json_object_set_new(stars, name, star_count_valid(n) ? json_integer(json_integer_value(n)) : json_null());
    }
}
static void stars_sync(bool offline) {
    char path[160];
    snprintf(path, sizeof path, DATA_DIR "/stars-%lld.cache", STORE_BUILD);
    size_t length = 0;
    star_hits = 0;
    if (offline) {
        char *data = reader_cache_load(path, UINT64_MAX-1, UINT64_MAX, STAR_CACHE_LIMIT, &length);
        json_t *cached = data ? json_loadb(data, length, JSON_REJECT_DUPLICATES, NULL) : NULL;
        free(data);
        const char *key; json_t *value;
        json_object_foreach(cached, key, value)
            if (json_object_get(stars, key) && star_count_valid(value)) json_object_set(stars, key, value);
        json_decref(cached);
        return;
    }
    const char *names[MAX_APPS], *name; json_t *value;
    size_t count = 0;
    json_object_foreach(stars, name, value) {
        if (count < MAX_APPS) names[count++] = name;
    }
    for (size_t i = 0; i < count && !stopped();) {
        char url[STAR_URL];
        size_t batch = star_query(names+i, count-i, url);
        if (!batch) break;
        char *body = fetch(url, &length);
        if (!body) break; // offline or rate limited: don't keep retrying
        json_t *page = json_loadb(body, length, JSON_REJECT_DUPLICATES, NULL);
        free(body);
        star_hits += star_merge(stars, names+i, batch, page);
        json_decref(page);
        i += batch;
    }
    if (star_hits && !stopped()) {
        char *data = json_dumps(stars, JSON_COMPACT);
        if (data) reader_cache_save(path, (uint64_t)time(NULL), data, strlen(data), STAR_CACHE_LIMIT);
        free(data);
    }
}
static void stars_apply(void) {
    size_t i;
    json_t *entry;
    json_array_foreach(json_object_get(CATALOG, "apps"), i, entry) {
        const char *name = stars_repo(entry);
        json_t *n = name ? json_object_get(stars, name) : NULL;
        if (star_count_valid(n)) json_object_set(entry, "stars", n);
    }
    for (int i = 0; i < BUILTIN_APPS; i++) {
        App *app = &APPS[i];
        const char *name = stars_repo(app->j);
        json_t *n = name ? json_object_get(stars, name) : NULL;
        if (!star_count_valid(n)) continue;
        app->stars = (int)json_integer_value(n);
        app->has_stars = true;
    }
    // The cards read the fields on every draw. No list rebuild or SD rescan.
    if (task == LIVE_STARS && (star_hits || !worker_note[0]))
        snprintf(worker_note, sizeof worker_note, "stars=%u/%u", star_hits, (unsigned)json_object_size(stars));
    json_decref(stars);
    stars = NULL;
}

static void run(void *ctx) {
    (void)ctx;
    worker_note[0] = 0;
    size_t n = 0;
    if (task == LIVE_STARS) {
        stars_sync(false);
    } else if (task == LOCAL_CATALOG) {
        stars_sync(true);
        char *cached = reader_cache_load(CACHE, (uint64_t)time(NULL), UINT64_MAX, LIMIT, &n);
        if (cached) { result = parse(cached, n); free(cached); }
    } else {
        char *body = fetch(URL, &n);
        if (body) {
            result = parse(body, n);
            if (result) { bg_wait(); reader_cache_save(CACHE, (uint64_t)time(NULL), body, n, LIMIT); }
            free(body);
        }
        // My website's Progress page is the source of development percentages; once per launch.
        if (!site_done && !stopped()) {
            char *page = fetch(SITE, &n);
            if (page) { site_count = site_progress_parse(page, n, site, SITE_PROGRESS_MAX); free(page);
                snprintf(worker_note, sizeof worker_note, "catalog=%s site cards=%d", result ? "ok" : "failed", site_count); }
            site_done = true;
        }
    }
    __atomic_store_n(&ready, true, __ATOMIC_RELEASE);
}
static const char *date_of(json_t *release) {
    const char *d = json_string_value(json_object_get(release, "date"));
    return d ? d : "";
}
// Main thread only. Running jobs keep their own deep copies of release and script.
static bool apply(json_t *remote) {
    bool changed = false;
    size_t i; json_t *r;
    json_array_foreach(json_object_get(remote, "apps"), i, r) {
        const char *id = json_string_value(json_object_get(r, "id"));
        if (!id) continue;
        App *a = NULL;
        for (int k = 0; k < BUILTIN_APPS; k++) if (APPS[k].id && !strcmp(APPS[k].id, id)) { a = &APPS[k]; break; }
        if (!a || install_busy(a)) continue;
        json_t *have = json_object_get(a->j, "releases"), *want = json_object_get(r, "releases");
        bool current_plan=true;
        if (json_is_object(have) && json_is_object(want)) {
            const char *channel; json_t *release;
            json_object_foreach(want, channel, release) {
                if (strcmp(channel, "stable") && strcmp(channel, "experimental")) continue;
                if (!json_is_string(json_object_get(release, "tag")) || !json_is_object(json_object_get(release, "assets"))) continue;
                json_t *current = json_object_get(have, channel);
                // Never step back behind a newer release the live per-repo sync already found.
                if(current && json_equal(current,release))continue;
                if(current && strcmp(date_of(release),date_of(current))<0){current_plan=false;continue;}
                const char *known=json_string_value(json_object_get(current,"assetUpdated"));
                const char *incoming=json_string_value(json_object_get(release,"assetUpdated"));
                if(known && json_equal(json_object_get(current,"tag"),json_object_get(release,"tag")) &&
                   (!incoming || strcmp(incoming,known)<0)){current_plan=false;continue;}
                if (!json_object_set(have, channel, release)) changed = true;
            }
        }
        // Development percentages: the Action copies them from my website, so an offline
        // or failed website read still gets the last synchronized value.
        json_t *progress = json_object_get(r, "progress");
        if (a->progress >= 0 && json_is_integer(progress) && json_integer_value(progress) >= 0 &&
            json_integer_value(progress) <= 100 && json_integer_value(progress) != a->progress) {
            a->progress = (int)json_integer_value(progress);
            json_object_set(a->j, "progress", progress);
            changed = true;
        }
        app_refresh_updated(a);  // releases may have been replaced: never keep a pointer into them
        // What identifies the app when it was installed some other way (detect.c).
        json_t *detect = json_object_get(r, "detect");
        if (json_is_object(detect) && !json_equal(detect, json_object_get(a->j, "detect")))
            if (!json_object_set(a->j, "detect", detect)) changed = true;
        json_t *plan = json_object_get(r, "install");
        if (current_plan && json_is_object(plan) && json_object_size(plan) && !json_equal(plan, json_object_get(a->j, "install")))
            if (!json_object_set(a->j, "install", plan)) changed = true;
    }
    return changed;
}
// Apps name their card with "progressCard" (e.g. "port-worms") in the catalog.
static bool apply_progress(void) {
    bool changed = false;
    for (int i = 0; i < site_count; i++)
        for (int k = 0; k < BUILTIN_APPS; k++) {
            const char *card = json_string_value(json_object_get(APPS[k].j, "progressCard"));
            if (!card || strcmp(card, site[i].card) || APPS[k].progress == site[i].value) continue;
            APPS[k].progress = site[i].value;
            json_object_set_new(APPS[k].j, "progress", json_integer(site[i].value));
            changed = true;
        }
    site_count = 0;  // applied once
    return changed;
}
bool catalog_remote_pump(bool may_apply) {
    bool installing = install_active() != NULL;
    if (!worker && !ready && (NOW >= next_at || NOW >= stars_at) && !installing && !stopped()) {
        s32 priority = 0x30;
        svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
        // Separate passes let release updates reach the UI before the star queries.
        task = !from_cache_done ? LOCAL_CATALOG : NOW >= next_at ? LIVE_CATALOG : LIVE_STARS;
        if (task != LIVE_CATALOG) stars_prepare();
        worker = threadCreate(run, NULL, 40 * 1024, priority + 2, -2, false);
        if (!worker) {
            json_decref(stars); stars = NULL;
            next_at = stars_at = NOW + 5;
            return false;
        }
        if (task == LOCAL_CATALOG) from_cache_done = true;
        if (task == LIVE_CATALOG) next_at = NOW + PERIOD;
        if (task == LIVE_STARS) stars_at = NOW + PERIOD;
    }
    if (!may_apply || installing || !__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) return false;
    if (worker) { if (!thread_done(&worker)) return false; }
    if (stars) stars_apply();
    if (worker_note[0]) snprintf(note, sizeof note, "%s", worker_note);
    bool changed = result && apply(result);
    changed |= apply_progress();
    json_decref(result);
    result = NULL;
    __atomic_store_n(&ready, false, __ATOMIC_RELEASE);
    return changed;
}
void catalog_remote_now(void) { if (!worker && !ready) next_at = 0; }
void catalog_remote_stop(void) { __atomic_store_n(&stop, true, __ATOMIC_RELEASE); }
void catalog_remote_exit(void) {
    catalog_remote_stop();
    if (!thread_reap(&worker)) return;
    json_decref(stars); stars = NULL;
    json_decref(result);
    result = NULL;
}
const char *catalog_remote_status(void) { return note; }
