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
    const char *d = json_string_value(json_object_get(release, "publishedAt"));
    if (d && *d) return d;
    d = json_string_value(json_object_get(release, "date"));
    return d ? d : "";
}
// The detector, not just the displayed path, decides whether the game can launch.
// A cached transitional entry may mix the stable CIA with beta data or a beta scan.
static bool twilight_layout(json_t *entry) {
    const char *folder, *id, *path, *dir, *name, *magic;
    json_int_t offset, minimum;
    json_t *req;
    if (json_unpack(entry, "{s:s,s:[o!]}", "folder", &folder, "requires", &req) ||
        json_unpack(req, "{s:s,s:s,s:[{s:s,s:[s!],s:I,s:[{s:I,s:[s!]}!]}!]}",
                    "id", &id, "path", &path, "detect", "dir", &dir, "names", &name,
                    "minSize", &minimum, "magic", "at", &offset, "any", &magic)) return false;
    json_t *rule = json_array_get(json_object_get(req, "detect"), 0);
    const char *format = json_string_value(json_object_get(req, "format"));
    return !strcmp(folder, "/3ds/zeldatp/") && !strcmp(dir, folder) &&
           !strcmp(id, "data") && !strcmp(path, "/3ds/zeldatp/data.twilight") &&
           !strcmp(name, "data.twilight") && !offset && !strcmp(magic, "DUSKDATA") &&
           minimum >= 1048576 && (!format || !strcmp(format, "cia")) &&
           !json_object_get(rule, "placeAs") && !json_object_get(rule, "ext");
}

// Validate a change of SD layout before touching the live release or any borrowed pointers.
static bool layout_valid(json_t *entry, const char *id) {
    json_t *plan = json_object_get(entry, "install"), *requirements = json_object_get(entry, "requires");
    const char *folder = json_string_value(json_object_get(entry, "folder"));
    char full[1024];
    if (!folder || folder[0] != '/' || folder[strlen(folder)-1] != '/' ||
        !catalog_sd_path(folder, full, sizeof full) || !json_object_size(plan) ||
        (requirements && !json_is_array(requirements))) return false;
    bool twilight = !strcmp(id, "dusklight");
    if (twilight && (!json_is_object(json_object_get(json_object_get(entry, "releases"), "stable")) ||
                     !twilight_layout(entry))) return false;
    size_t i; json_t *req;
    json_array_foreach(requirements, i, req) {
        const char *key = json_string_value(json_object_get(req, "id"));
        const char *path = json_string_value(json_object_get(req, "path"));
        if (!key || !*key || !path || strncmp(path, folder, strlen(folder)) ||
            !app_requirement_path(req, full, sizeof full)) return false;
        for (size_t k = 0; k < i; ++k)
            if (json_equal(json_object_get(json_array_get(requirements, k), "id"), json_object_get(req, "id")))
                return false;
    }
    bool creates_folder = false, checks_data = false, installs_cia = false;
    const char *package = NULL;
    const char *format; json_t *steps;
    json_object_foreach(plan, format, steps) {
        if (!json_array_size(steps) || (twilight && strcmp(format, "cia"))) return false;
        json_t *step;
        json_array_foreach(steps, i, step) {
            const char *type = json_string_value(json_object_get(step, "type"));
            if (!type) return false;
            // Twilight's public install is CIA-only. No file operation may
            // target the player's data or save, even in a mixed cached plan.
            if (twilight && !strcmp(type, "downloadRelease")) {
                const char *asset = json_string_value(json_object_get(step, "asset"));
                if (package || !asset || strcmp(asset, "cia")) return false;
                package = json_string_value(json_object_get(step, "output"));
                if (!package || strncmp(package, "%TMP%/", 6) || !package[6] ||
                    strpbrk(package + 6, "/\\:%") || package[6] == '.') return false;
            } else if (twilight && (!strcmp(type, "installCia") || !strcmp(type, "deleteFile") ||
                                    !strcmp(type, "verifySha256"))) {
                const char *file = json_string_value(json_object_get(step, "file"));
                if (!package || !file || strcmp(file, package)) return false;
                if (!strcmp(type, "installCia")) installs_cia = true;
                if (!strcmp(type, "deleteFile") && !installs_cia) return false;
            } else if (twilight && strcmp(type, "mkdir") && strcmp(type, "dumpDsp") &&
                       strcmp(type, "requireFile") && strcmp(type, "checkFile")) return false;
            if (!strcmp(type,"mkdir")) {
                const char *dir = json_string_value(json_object_get(step,"directory"));
                if (!dir || !catalog_sd_path(dir, full, sizeof full)) return false;
                if (twilight && strcmp(dir, folder)) return false;
                if (!strcmp(dir, folder)) creates_folder = true;
            }
            if (!strcmp(type,"requireFile") || !strcmp(type,"checkFile")) {
                size_t k; bool found = false;
                json_array_foreach(requirements, k, req)
                    if (json_equal(json_object_get(step,"ref"), json_object_get(req,"id"))) found = true;
                if (!found) return false;
                if (!twilight || !strcmp(json_string_value(json_object_get(step,"ref")), "data")) checks_data = true;
            }
        }
    }
    return !twilight || (creates_folder && checks_data && installs_cia);
}

// An app id alone is not a repository identity. Only use aliases known
// locally, never an arbitrary starsRepo supplied by a remote snapshot.
static bool same_repo(json_t *local, json_t *incoming, const char *id) {
    const char *repo = json_string_value(json_object_get(local,"repo"));
    const char *other = json_string_value(json_object_get(incoming,"repo"));
    if (!repo || !other) return repo == other;
    if (!strcasecmp(repo,other) || !strcasecmp(stars_repo(local),other)) return true;
    const char *old = "EstebanPdN/dusklight-3ds", *current = "EstebanPdN/twilight-princess-3d";
    return !strcmp(id,"dusklight") &&
        ((!strcasecmp(repo,old) && !strcasecmp(other,current)) ||
         (!strcasecmp(repo,current) && !strcasecmp(other,old)));
}

static bool asset_ready(json_t *asset) {
    const char *name = json_string_value(json_object_get(asset,"name"));
    return name && *name && !strpbrk(name,"/\\") && json_integer_value(json_object_get(asset,"size")) > 0;
}

// Verify references even when the plan itself did not change. Replacing a
// release with a partial upload can leave just one of the two models usable.
static bool plan_complete(json_t *plan, json_t *release, json_t *prior) {
    json_t *assets = json_object_get(release,"assets");
    const char *format; json_t *steps;
    json_object_foreach(plan,format,steps) {
        bool direct = false, archive = false;
        size_t i; json_t *step;
        json_array_foreach(steps,i,step) {
            const char *type = json_string_value(json_object_get(step,"type"));
            if (!type) return false;
            if (!strcmp(type,"downloadUrl")) {
                json_t *asset = json_object_get(assets,format);
                if (json_is_string(json_object_get(asset,"sha256")) &&
                    json_equal(json_object_get(step,"sha256"),json_object_get(asset,"sha256")) &&
                    json_equal(json_object_get(step,"size"),json_object_get(asset,"size"))) archive = true;
            } else if (!strcmp(type,"downloadRelease")) {
                const char *key = json_string_value(json_object_get(step,"asset"));
                if (!key) return false;
                json_t *file = json_object_get(assets,key);
                json_t *old = json_object_get(file,"o3ds");
                json_t *previous = json_object_get(json_object_get(prior,"assets"),key);
                if (!asset_ready(file) || (old && !asset_ready(old))) return false;
                if (json_object_get(previous,"o3ds") && !old && !json_is_false(json_object_get(release,"o3ds"))) return false;
                if (!json_is_string(json_object_get(file,"sha256")) && !asset_ready(json_object_get(assets,"sums"))) return false;
                direct = true;
            } else if (!strcmp(type,"verifySha256") && !asset_ready(json_object_get(assets,"sums"))) return false;
        }
        if (!direct && !archive) return false;
    }
    return true;
}

static bool withdrawn_beta(json_t *withdrawal, json_t *release) {
    const char *date = json_string_value(json_object_get(withdrawal,"publishedAt"));
    const char *tag = json_string_value(json_object_get(withdrawal,"tag"));
    return date && strlen(date)>=10 && tag && *tag &&
           json_equal(json_object_get(withdrawal,"tag"),json_object_get(release,"tag")) &&
           strcmp(date_of(release),date)<=0;
}

// Main thread only. Active and queued jobs still read their app's requirements.
static bool apply(json_t *remote) {
    bool changed = false;
    size_t i; json_t *r;
    json_array_foreach(json_object_get(remote, "apps"), i, r) {
        const char *id = json_string_value(json_object_get(r, "id"));
        if (!id) continue;
        App *a = NULL;
        for (int k = 0; k < BUILTIN_APPS; k++) if (APPS[k].id && !strcmp(APPS[k].id, id)) { a = &APPS[k]; break; }
        if (!a || install_busy(a) || !same_repo(a->j,r,id)) continue;
        json_t *have = json_object_get(a->j, "releases"), *want = json_object_get(r, "releases");
        // A stale beta catalog cannot supply the installation plan for a stable build.
        bool current_plan = !json_is_object(json_object_get(have, "stable")) ||
                            json_is_object(json_object_get(want, "stable"));
        const char *folder = json_string_value(json_object_get(a->j, "folder"));
        const char *remote_folder = json_string_value(json_object_get(r, "folder"));
        json_t *requires = json_object_get(r, "requires"), *previous = json_object_get(a->j, "requires");
        json_t *plan = json_object_get(r, "install");
        bool layout_changed = (remote_folder && (!folder || strcmp(folder, remote_folder))) ||
                              ((requires || previous) && !json_equal(requires, previous));
        bool plan_changed = plan && !json_equal(plan, json_object_get(a->j,"install"));
        bool replace_layout = layout_changed || plan_changed;
        json_t *withdrawal = json_object_get(a->j,"withdrawnExperimental");
        json_t *incoming_removal = json_object_get(r,"withdrawnExperimental");
        const char *key; json_t *proposed;
        bool complete = true;
        json_object_foreach(want,key,proposed) {
            if (strcmp(key,"stable") && strcmp(key,"experimental")) continue;
            if (!strcmp(key,"experimental") && withdrawn_beta(withdrawal,proposed)) continue;
            const char *tag = json_string_value(json_object_get(proposed,"tag"));
            if (!tag || !*tag || strlen(date_of(proposed))<10 ||
                !json_object_size(json_object_get(proposed,"assets")) ||
                !plan_complete(plan ? plan : json_object_get(a->j,"install"),proposed,json_object_get(have,key))) {
                complete = false;
                break;
            }
        }
        if (!complete) continue;
        // Also validate release-only changes. Otherwise a beta-only cache or
        // a missing plan could silently attach a CIA to the wrong layout.
        if (replace_layout || !strcmp(id, "dusklight")) {
            // Omission is not a request to remove a requirement. An explicit [] is.
            if (!current_plan || !json_object_size(want) || (previous && !requires) || !layout_valid(r,id)) continue;
            json_object_foreach(want, key, proposed) {
                json_t *prior = json_object_get(have, key);
                if (!strcmp(key, "experimental") && withdrawn_beta(withdrawal, proposed)) continue;
                if ((strcmp(key, "stable") && strcmp(key, "experimental")) ||
                    (prior && strcmp(date_of(proposed),date_of(prior)) < 0)) {
                    current_plan = false;
                    break;
                }
                const char *stamp = json_string_value(json_object_get(prior,"assetUpdated"));
                const char *incoming = json_string_value(json_object_get(proposed,"assetUpdated"));
                if (stamp && json_equal(json_object_get(prior,"tag"), json_object_get(proposed,"tag")) &&
                    (!incoming || strcmp(incoming,stamp)<0)) current_plan = false;
            }
            if (!current_plan) continue;
        }
        // Stage layout changes on shallow copies. Unchanged strings remain
        // owned by the new entry, including the pointers cached in App.
        json_t *staged = NULL;
        if (replace_layout) {
            staged = json_copy(a->j);
            json_t *channels = have ? json_copy(have) : json_object();
            if (!staged || !channels || json_object_set(staged, "releases", channels) ||
                json_object_set(staged, "folder", json_object_get(r, "folder")) ||
                json_object_set(staged, "install", plan) ||
                (requires && json_object_set(staged, "requires", requires))) {
                json_decref(channels);
                json_decref(staged);
                continue;
            }
            have = channels;
            json_decref(channels);
        }
        if (json_is_object(have) && json_is_object(want)) {
            const char *channel; json_t *release;
            json_object_foreach(want, channel, release) {
                if (strcmp(channel, "stable") && strcmp(channel, "experimental")) continue;
                if (!json_is_string(json_object_get(release, "tag")) || !json_is_object(json_object_get(release, "assets"))) continue;
                if (!strcmp(channel,"experimental") && withdrawn_beta(withdrawal,release)) continue;
                json_t *current = json_object_get(have, channel);
                // Never step back behind a newer release the live per-repo sync already found.
                if(current && json_equal(current,release))continue;
                if(current && strcmp(date_of(release),date_of(current))<0){current_plan=false;continue;}
                const char *known=json_string_value(json_object_get(current,"assetUpdated"));
                const char *incoming=json_string_value(json_object_get(release,"assetUpdated"));
                if(known && json_equal(json_object_get(current,"tag"),json_object_get(release,"tag")) &&
                   (!incoming || strcmp(incoming,known)<0)){current_plan=false;continue;}
                // A temporary CIA header lookup failure must not erase a known
                // title version for the same verified binary (FBI installs).
                json_t *cia = json_object_get(json_object_get(current, "assets"), "cia");
                json_t *next = json_object_get(json_object_get(release, "assets"), "cia");
                if (json_is_string(json_object_get(cia, "sha256")) &&
                    json_equal(json_object_get(cia, "sha256"), json_object_get(next, "sha256")) &&
                    !json_is_integer(json_object_get(release, "ciaVersion")) &&
                    json_is_integer(json_object_get(current, "ciaVersion"))) {
                    json_object_set(release, "ciaVersion", json_object_get(current, "ciaVersion"));
                    json_object_set(release, "ciaTitle", json_object_get(current, "ciaTitle"));
                }
                // A cached 1.7 catalog mislabels the same Starwing v2.0 binaries as New-only.
                if (!strcmp(id, "starwing") && !strcmp(channel, "stable") &&
                    !strcmp(json_string_value(json_object_get(release, "tag")), "v2.0") &&
                    json_equal(json_object_get(current, "tag"), json_object_get(release, "tag")) &&
                    json_equal(json_object_get(current, "assets"), json_object_get(release, "assets")) &&
                    json_is_true(json_object_get(current, "o3ds")) && json_is_false(json_object_get(release, "o3ds")))
                    json_object_set_new(release, "o3ds", json_true());
                if (json_object_set(have, channel, release)) {
                    current_plan = false;
                    break;
                }
                if (!staged) changed = true;
            }
        }
        if (staged) {
            // icon is the original catalog index, even when hidden apps were skipped.
            json_t *apps = json_object_get(CATALOG, "apps");
            if (!current_plan || json_array_get(apps, a->icon) != a->j ||
                json_array_set(apps, a->icon, staged)) {
                json_decref(staged);
                continue;
            }
            a->j = staged;
            json_decref(staged);
            a->folder = json_string_value(json_object_get(a->j, "folder"));
            a->needs_rom = a->needs_data = false;
            size_t k; json_t *req;
            json_array_foreach(requires, k, req) {
                if (!strcmp(json_string_value(json_object_get(req,"id")), "rom")) a->needs_rom = true;
                else a->needs_data = true;
            }
            changed = true;
        }
        // A removed beta must not reappear on a later stale cache hit. Its tag
        // can be used again if GitHub publishes it with a newer timestamp.
        if (current_plan && json_is_object(json_object_get(have,"stable")) &&
            json_is_object(json_object_get(want,"stable")) &&
            withdrawn_beta(incoming_removal,json_object_get(have,"experimental")) &&
            !json_object_set(a->j,"withdrawnExperimental",incoming_removal)) {
            json_object_del(have,"experimental");
            changed = true;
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
        if (current_plan && json_is_object(detect) && !json_equal(detect, json_object_get(a->j, "detect")))
            if (!json_object_set(a->j, "detect", detect)) changed = true;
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
// next_at belongs to the main thread. Preserve a requested refresh while a
// previous response or the star worker is still pending.
void catalog_remote_now(void) { next_at = 0; }
void catalog_remote_stop(void) { __atomic_store_n(&stop, true, __ATOMIC_RELEASE); }
void catalog_remote_exit(void) {
    catalog_remote_stop();
    if (!thread_reap(&worker)) return;
    json_decref(stars); stars = NULL;
    json_decref(result);
    result = NULL;
}
const char *catalog_remote_status(void) { return note; }
