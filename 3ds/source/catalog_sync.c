#include "catalog_sync.h"
#include "catalog.h"
#include "install.h"
#include "network.h"
#include "live_release.h"
#include "port_downloads.h"

// Slot 4 belongs to the background reader. The UI only consumes completed replies.
static int next_app, waiting_app = -1, priority_app = -1;
static float next_at, limited_until, cycle_at;
static PortDownloads stats;
static int continuation = -1;
static unsigned page;
static u32 page_ttl;

static bool follows_releases(App *app) {
    return app->repo && json_object_size(json_object_get(app->j, "releases")) &&
           (app->has_downloads || !json_is_true(json_object_get(app->j, "releasePinned")));
}

void catalog_sync_refresh(App *app) {
    if (app && app >= APPS && app < APPS + BUILTIN_APPS && follows_releases(app))
        priority_app = (int)(app - APPS);
}

static bool request_release(int index, u32 ttl, unsigned number) {
    char path[256];
    const char *repo = APPS[index].repo;
    int n = number == 1 ? snprintf(path, sizeof path, "repos/%s/releases?per_page=%u", repo, RELEASE_PAGE)
                        : snprintf(path, sizeof path, "repos/%s/releases?per_page=%u&page=%u", repo, RELEASE_PAGE, number);
    if (n <= 0 || n >= sizeof path || !reader_request_slot_ttl(4, path, false, ttl)) return false;
    if (number == 1 && APPS[index].has_downloads) stats = (PortDownloads){0};
    page = number;
    page_ttl = ttl;
    waiting_app = index;
    return true;
}

bool catalog_sync_pump(void) {
    bool changed = false;
    if (waiting_app >= 0) {
        char error[160];
        char *body = reader_take_slot(4, error, sizeof error);
        if (!body) return false;
        if (!error[0]) {
            App *app = &APPS[waiting_app];
            json_t *releases = json_loads(body, JSON_REJECT_DUPLICATES, NULL);
            // Only page one can modify the selected release. Later pages are
            // historical data, never evidence that a current beta vanished.
            if (page == 1) {
                changed = live_release_merge(app->j, releases);
                if (changed) app_refresh_updated(app);
            }
            if (app->has_downloads && download_page(&stats, releases)) {
                if (json_array_size(releases) == RELEASE_PAGE) continuation = waiting_app;
                else if (stats.has_files) app->downloads = stats.total;
            }
            json_decref(releases);
        } else if (strstr(error, "rate limit") || strstr(error, "retry later")) {
            limited_until = NOW + 600;
        }
        free(body);
        waiting_app = -1;
        next_at = NOW + 1;
    }
    if (install_active() || reader_slot_busy(4)) return changed;
    // Finish the current total before reusing the slot. An install pauses
    // paging, and an error leaves the last complete value on screen.
    if (continuation >= 0) {
        if (NOW >= next_at && request_release(continuation, page_ttl, page+1)) continuation = -1;
        return changed;
    }
    // An explicit visit or failed download gets one conditional check even if the
    // background pass is paused. A previous request might have used a cached list.
    if (priority_app >= 0) {
        if (request_release(priority_app, 1, 1)) priority_app = -1;
        return changed;
    }
    if (NOW < limited_until || NOW < next_at) return changed;
    if (next_app >= BUILTIN_APPS) {
        if (NOW < cycle_at) return changed;
        next_app = 0;
    }
    if (!next_app) cycle_at = NOW + 1800;
    while (next_app < BUILTIN_APPS) {
        int index = next_app++;
        if (follows_releases(&APPS[index]) && request_release(index, 300, 1)) break;
    }
    return changed;
}
