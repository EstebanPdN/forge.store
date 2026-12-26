// Single persistent worker: only verified, atomically published files are playable.
// Automatic packs and clips share the queue with explicitly requested trailers
// and Universal-DB artwork. Verification of an SD cache hit never opts in to a GET.
#include "media.h"
#include "assets.h"
#ifdef MEDIA_HOST_TEST
#include "../tests/media_host_platform.h"
#else
#include "common.h"
#include "network.h"
#include <mbedtls/sha256.h>
#endif
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <strings.h>

#ifndef MEDIA_CACHE
#define MEDIA_CACHE DATA_DIR "/cache/videos"
#endif
#ifndef MEDIA_MANIFEST
#define MEDIA_MANIFEST "romfs:/media.json"
#endif
#ifndef MEDIA_RETRY_MS
#define MEDIA_RETRY_MS 3000u
#endif
#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

typedef struct {
    MediaItem view;
    char url[384], hash[65];
    bool eligible;
    int pack;  // resource pack index, -1 for a video
    uint64_t retry_at;
} Entry;
static struct {
    Thread thread;
    LightLock lock;
    bool initialized, stop, done, paused, clear_pending, universal;
    bool loading, suspended, ready_event;
    unsigned count;
    uint64_t retry_start;
    int priority, art_priority, clear_result;
    char error[160];
    Entry entries[MEDIA_MAX_ITEMS];
} q;
// Main-thread-only foreground watcher. It never owns the worker.
static struct {
    bool pending, awaiting_manifest;
    int terminal;
    char app[49], id[49], path[256], error[160];
} watch;

static void lock(void) { LightLock_Lock(&q.lock); }
static void unlock(void) { LightLock_Unlock(&q.lock); }
static bool interrupted(void) { return LOAD(q.stop) || LOAD(q.paused) || LOAD(q.clear_pending); }
static uint64_t now_ms(void) { return osGetTime(); }
#ifdef MEDIA_HOST_TEST
static void bg_wait(void) {}
#endif
static bool safe_id(const char *s) {
    if (!s || !*s || strlen(s) > 48) return false;
    for (; *s; ++s)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
              (*s >= '0' && *s <= '9') || *s == '-' || *s == '_')) return false;
    return true;
}
static bool media_url_allowed(const char *url){
    return url&&(!strncmp(url,"https://github.com/",19)||!strncmp(url,"https://raw.githubusercontent.com/",34));
}
static int find_locked(const char *app, const char *id) {
    if (!app || !id) return -1;
    for (unsigned i = 0; i < q.count; i++)
        if (!strcmp(q.entries[i].view.appid, app) && !strcmp(q.entries[i].view.id, id)) return (int)i;
    return -1;
}
static void queue_error(const char *error) {
    lock(); snprintf(q.error, sizeof q.error, "%s", error); unlock();
}
static void phase(unsigned i, MediaState state) {
    lock();
    if (!LOAD(q.clear_pending)) {
        q.entries[i].view.state = state;
        q.entries[i].view.received = 0;
        q.entries[i].view.error[0] = 0;
    }
    unlock();
}
static void received(unsigned i, unsigned bytes) {
    lock();
    if (!LOAD(q.clear_pending)) q.entries[i].view.received = bytes;
    unlock();
}
// All manifest IO is worker-owned; count is published only after validation.
static bool has_expected_size(const Entry *entry, const char *path) {
    struct stat st;
    return !stat(path, &st) && S_ISREG(st.st_mode) && st.st_size == entry->view.total;
}
static void prepare_item(Entry *e) {
    char part[272];
    snprintf(part, sizeof part, "%s.part", e->view.path);
    bool cached = has_expected_size(e, e->view.path) || has_expected_size(e, part);
    e->view.state = cached ? MEDIA_VERIFYING : e->view.on_demand ? MEDIA_DEFERRED : MEDIA_QUEUED;
    e->view.received = cached ? e->view.total : 0;
    e->eligible = cached || !e->view.on_demand;
}

// Cached packs contribute their bytes from the first snapshot. The worker checks
// their contents before publishing them, with priority for art already on screen.
static unsigned load_packs(void) {
    unsigned count = 0;
    for (unsigned i = 0, n = asset_pack_count(); i < n && count < MEDIA_MAX_ITEMS; i++) {
        AssetPack pack;
        if (!asset_pack(i, &pack)) continue;
        Entry *e = &q.entries[count++];  // invisible while q.count == 0
        memset(e, 0, sizeof *e);
        snprintf(e->view.appid, sizeof e->view.appid, "pack");
        snprintf(e->view.id, sizeof e->view.id, "%s", pack.id);
        snprintf(e->view.path, sizeof e->view.path, "%s", pack.path);
        snprintf(e->url, sizeof e->url, "%s", pack.url);
        snprintf(e->hash, sizeof e->hash, "%s", pack.sha256);
        e->view.total = pack.bytes;
        e->view.on_demand = pack.on_demand;
        e->pack = (int)i;
        if (asset_pack_installed(i)) {
            e->view.state = MEDIA_COMPLETED;
            e->view.received = pack.bytes;
        } else prepare_item(e);
    }
    return count;
}
static void load_manifest(void) {
    unsigned packs = load_packs(), count = packs;
    struct stat st;
    json_t *manifest = NULL;
    if (stat(MEDIA_MANIFEST, &st) || st.st_size > 512 * 1024 || st.st_size < 2) {
        queue_error("Media manifest missing or too large"); goto publish;
    }
    json_error_t error;
    manifest = json_load_file(MEDIA_MANIFEST, JSON_REJECT_DUPLICATES, &error);
    if (!json_is_object(manifest)) {
        queue_error("Invalid media manifest"); goto publish;
    }
    if (json_object_size(manifest) > MEDIA_MAX_ITEMS - packs) {
        queue_error("Too many media entries (maximum 128)"); goto publish;
    }
    const char *key; json_t *v;
    json_object_foreach(manifest, key, v) {
        char app[49], id[49];
        const char *slash = strchr(key, '/');
        if (!slash || slash == key || (size_t)(slash - key) > 48 || strlen(slash + 1) > 48) {
            queue_error("Invalid media manifest key"); count = packs; goto publish;
        }
        memcpy(app, key, slash - key); app[slash - key] = 0;
        snprintf(id, sizeof id, "%s", slash + 1);
        if (!safe_id(app) || !safe_id(id) || !strcmp(app, "pack")) { queue_error("Invalid media manifest key"); count = packs; goto publish; }
        Entry *e = &q.entries[count]; // invisible while count == 0
        memset(e, 0, sizeof *e);
        e->pack = -1;
        e->view.on_demand = json_is_true(json_object_get(v, "onDemand"));
        snprintf(e->view.appid, sizeof e->view.appid, "%s", app);
        snprintf(e->view.id, sizeof e->view.id, "%s", id);
        const char *url = json_string_value(json_object_get(v, "url"));
        const char *hash = json_string_value(json_object_get(v, "sha256"));
        json_t *size = json_object_get(v, "bytes");
        json_int_t bytes = json_integer_value(size);
        bool valid = media_url_allowed(url) && strlen(url) < sizeof e->url &&
                     hash && strlen(hash) == 64 && json_is_integer(size) && bytes >= 20 && bytes <= 512 * 1024 * 1024;
        if (valid) for (int k = 0; k < 64; k++) if (!isxdigit((unsigned char)hash[k])) valid = false;
        if (!valid) {
            e->view.state = MEDIA_ERROR;
            snprintf(e->view.error, sizeof e->view.error, "Invalid media URL, size or SHA-256");
        } else {
            snprintf(e->url, sizeof e->url, "%s", url);
            for (int k = 0; k < 64; k++) e->hash[k] = (char)tolower((unsigned char)hash[k]);
            e->view.total = (unsigned)bytes;
            // Preserve existing cache filenames. The content hash makes any ambiguous
            // app/id hyphen boundary share only identical verified content.
            snprintf(e->view.path, sizeof e->view.path, MEDIA_CACHE "/%s-%s-%s.fvid", app, id, e->hash);
            prepare_item(e);
        }
        count++;
    }
publish:
    json_decref(manifest);
    lock();
    // A clear requested before the manifest was read applies to the videos only.
    if (q.suspended) for (unsigned i = packs; i < count; i++) {
        q.entries[i].eligible = false;
        q.entries[i].view.state = q.entries[i].view.on_demand ? MEDIA_DEFERRED : MEDIA_CLEARED;
        q.entries[i].view.requested = false;
        q.entries[i].view.received = 0;
    }
    q.count = count;
    q.loading = false;
    unlock();
}

typedef enum { CACHE_MISSING, CACHE_INVALID, CACHE_VALID, CACHE_INTERRUPTED, CACHE_UNREADABLE } CacheCheck;
static CacheCheck check_file(unsigned index, const Entry *job, const char *path) {
    struct stat st;
    if (interrupted()) return CACHE_INTERRUPTED;
    if (stat(path, &st)) return errno == ENOENT ? CACHE_MISSING : CACHE_UNREADABLE;
    if (!S_ISREG(st.st_mode)) return CACHE_UNREADABLE;
    if (st.st_size != job->view.total) return CACHE_INVALID;
    FILE *f = fopen(path, "rb");
    if (!f) return CACHE_UNREADABLE;
    phase(index, MEDIA_VERIFYING);
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    int rc = mbedtls_sha256_starts_ret(&c, 0);
    unsigned bytes = 0;
    unsigned char buf[16384], digest[32];
    size_t n;
    bool aborted = false;
    while (!rc) {
        bg_wait();
        if (interrupted()) { aborted = true; break; }
        n = fread(buf, 1, sizeof buf, f);
        if (!n) break;
        rc = mbedtls_sha256_update_ret(&c, buf, n);
        bytes += n;
        received(index, bytes);
    }
    bool ok = !rc && !aborted && !ferror(f) && bytes == job->view.total && !mbedtls_sha256_finish_ret(&c, digest);
    if (fclose(f)) ok = false;
    mbedtls_sha256_free(&c);
    if (aborted || interrupted()) return CACHE_INTERRUPTED;
    if (!ok) return CACHE_UNREADABLE;
    char hex[65];
    for (int k = 0; k < 32; k++) snprintf(hex + k * 2, 3, "%02x", digest[k]);
    return strcmp(hex, job->hash) == 0 ? CACHE_VALID : CACHE_INVALID;
}
// Only a partial named for the current content is eligible. Never append to
// a legacy unversioned pack or a file left by a different media revision.
static unsigned partial_bytes(const Entry *job, const char *tmp) {
    const char *path = job->view.path;
    size_t n = strlen(path), digits = job->pack >= 0 ? 12 : 64;
    const char *suffix = job->pack >= 0 ? ".fpk" : ".fvid";
    size_t tail = strlen(suffix) + digits + 1;
    if (n < tail || path[n-tail] != '-' || strncasecmp(path+n-tail+1, job->hash, digits) ||
        strcasecmp(path+n-strlen(suffix), suffix)) return 0;
    struct stat st;
    if (stat(tmp, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || (uint64_t)st.st_size >= job->view.total) return 0;
    return (unsigned)st.st_size;
}

typedef struct {
    FILE *file;
    unsigned index, bytes, total, offset;
    bool io_error, aborted, partial, matched;
} Transfer;

// Header callbacks are length-delimited and may include redirects. Accept a
// resumed body only for the exact remaining interval of this manifest entry.
static size_t transfer_header(char *data, size_t size, size_t count, void *opaque) {
    Transfer *t = opaque;
    if (size && count > SIZE_MAX / size) return 0;
    size_t n = size * count;
    const char *end = data + n;
    if (n >= 5 && !memcmp(data, "HTTP/", 5)) {
        const char *status = memchr(data + 5, ' ', n - 5);
        t->partial = status && end - status >= 5 && !memcmp(status, " 206", 4) &&
                     (status[4] == ' ' || status[4] == '\r' || status[4] == '\n');
        t->matched = false;
    } else if (n >= 14 && !strncasecmp(data, "Content-Range:", 14)) {
        const char *value = data + 14;
        while (value < end && (*value == ' ' || *value == '\t')) value++;
        while (end > value && strchr(" \t\r\n",end[-1])) end--;
        char expected[64];
        int len = snprintf(expected, sizeof expected, "bytes %u-%u/%u",t->offset,t->total-1,t->total);
        t->matched = t->partial && len > 0 && (size_t)len < sizeof expected && end-value == len &&
                     !strncasecmp(value,expected,(size_t)len);
        t->partial = false;
    }
    return n;
}
static size_t receive(char *data, size_t size, size_t count, void *opaque) {
    Transfer *t = opaque;
    if (size && count > SIZE_MAX / size) return 0;
    size_t n = size * count;
    bg_wait();  // HOME Menu or sleep: the SD card and the network are theirs
    if (interrupted()) { t->aborted = true; return 0; }
    if (t->offset && !t->matched) return 0;
    if (t->bytes > t->total || n > t->total - t->bytes) return 0;
    size_t written = fwrite(data, 1, n, t->file);
    if (written != n) t->io_error = true;
    t->bytes += written;
    received(t->index, t->bytes);
    return written;
}
static int progress(void *unused, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) { return interrupted(); }
// Keep all attempts on GitHub and retain the original byte count and SHA-256.
// The public raw host and repository redirects can return independent 5xx errors.
#define RAW_STORE "https://raw.githubusercontent.com/EstebanPdN/forge.store/"
#define REPO_STORE "https://github.com/EstebanPdN/forge.store/raw/"
static const char *resource_url(const char *url, unsigned attempt, char *out, size_t cap) {
    if (!attempt || strncmp(url, RAW_STORE, sizeof RAW_STORE - 1)) return url;
    const char *file = url + sizeof RAW_STORE - 1;
    const char *ref = (attempt >= 2 && !strncmp(file,"store-packs/",12)) ? "refs/heads/" : "";
    const char *host = attempt & 1 ? REPO_STORE : RAW_STORE;
    int n = snprintf(out,cap,"%s%s%s",host,ref,file);
    return n > 0 && (size_t)n < cap ? out : url;
}
static bool transient(CURLcode result, long code) {
    return code == 408 || code == 429 || code >= 500 || result == CURLE_COULDNT_RESOLVE_HOST ||
           result == CURLE_COULDNT_RESOLVE_PROXY || result == CURLE_COULDNT_CONNECT ||
           result == CURLE_OPERATION_TIMEDOUT || result == CURLE_RECV_ERROR ||
           result == CURLE_SEND_ERROR || result == CURLE_PARTIAL_FILE || result == CURLE_GOT_NOTHING;
}
static void run_item(unsigned index) {
    Entry job;
    lock(); job = q.entries[index]; unlock();
    char tmp[272], error[160] = {0};
    snprintf(tmp, sizeof tmp, "%s.part", job.view.path);
    unsigned offset = 0;
    bool server_busy = false;
    bool ok = false, retryable = false, attempted = false, aborted = false, discard_tmp = false;
    mkdir(DATA_DIR "/cache", 0777); mkdir(MEDIA_CACHE, 0777); mkdir(DATA_DIR "/packs", 0777);
    // A pause, SD read failure or failed rename is not evidence of corruption.
    // A complete .part left at power loss can be published without another GET.
    for (int staged = 0; staged < 2; staged++) {
        const char *path = staged ? tmp : job.view.path;
        CacheCheck status = check_file(index, &job, path);
        if (status == CACHE_INTERRUPTED || interrupted()) { aborted = true; goto done; }
        if (status == CACHE_UNREADABLE) {
            snprintf(error, sizeof error, "Cannot read resource from SD"); goto done;
        }
        if (status == CACHE_VALID) {
            if (staged && rename(tmp, job.view.path)) {
                snprintf(error, sizeof error, "Could not save verified file"); goto done;
            }
            ok = true;
            if (!staged) unlink(tmp);
            goto done;
        }
        if (staged && status == CACHE_INVALID && (offset = partial_bytes(&job, tmp)) != 0) break;
        if (status == CACHE_INVALID && unlink(path) && errno != ENOENT) {
            snprintf(error, sizeof error, "Cannot remove invalid cache file"); goto done;
        }
    }
    // The user can ask for a trailer while its old SD copy is being checked.
    // Decide under the same lock as the request, after checking both cache paths.
    lock();
    Entry *live = &q.entries[index];
    if (!media_in_package(&live->view)) {
        live->eligible = false;
        live->view.state = MEDIA_DEFERRED;
        live->view.received = 0;
        unlock();
        return;
    }
    unlock();
start_transfer:
    if (interrupted()) { aborted = true; goto done; }
    FS_ArchiveResource r;
    if (R_SUCCEEDED(FSUSER_GetArchiveResource(&r, SYSTEM_MEDIATYPE_SD)) &&
        (uint64_t)r.freeClusters * r.clusterSize < (uint64_t)(job.view.total - offset) + 1024 * 1024) {
        snprintf(error, sizeof error, "Not enough space on SD"); goto done;
    }
    Transfer transfer = {.index = index, .total = job.view.total, .bytes = offset, .offset = offset};
    transfer.file = fopen(tmp, offset ? "ab" : "wb");
    if (!transfer.file) { snprintf(error, sizeof error, "Cannot write to SD"); goto done; }
    discard_tmp = !offset;
    CURL *c = curl_easy_init();
    if (!c) { fclose(transfer.file); snprintf(error, sizeof error, "Network initialization failed"); goto done; }
    phase(index, MEDIA_DOWNLOADING);
    received(index, offset);
    if (!attempted) { lock(); q.entries[index].view.attempts++; unlock(); attempted = true; }
    char range[32];
    if (offset) {
        snprintf(range, sizeof range, "%u-%u", offset, job.view.total - 1);
        curl_easy_setopt(c, CURLOPT_RANGE, range);
        curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, transfer_header);
        curl_easy_setopt(c, CURLOPT_HEADERDATA, &transfer);
    }
    char detail[CURL_ERROR_SIZE] = {0};
    network_options(c);
    char alternate[512];
    const char *url = resource_url(job.url, job.view.attempts, alternate, sizeof alternate);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 0L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 128L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, detail);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress);
    CURLcode result = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    bool closed = fclose(transfer.file) == 0;
    aborted = transfer.aborted || result == CURLE_ABORTED_BY_CALLBACK || interrupted();
    // Closed prefixes survive pauses, shutdown and transport cuts. No partial
    // is exposed to a decoder or pack reader before the full SHA-256 passes.
    discard_tmp = !closed || transfer.io_error || !transfer.bytes;
    if (aborted) goto done;
    if (!closed || transfer.io_error) { snprintf(error, sizeof error, "Cannot write to SD"); goto done; }
    if (offset && (code == 200 || code == 416 || (code == 206 && !transfer.matched) || result == CURLE_RANGE_ERROR))
        goto restart_full;
    if (result != CURLE_OK || code != (offset ? 206 : 200)) {
        server_busy = code == 503;
        retryable = transient(result, code);
        snprintf(error, sizeof error, "HTTP %ld: %.130s", code, detail[0] ? detail : curl_easy_strerror(result));
        goto done;
    }
    if (transfer.bytes != transfer.total) {
        retryable = true;
        snprintf(error, sizeof error, "Incomplete download"); goto done;
    }
    CacheCheck status = check_file(index, &job, tmp);
    discard_tmp = status == CACHE_INVALID;
    if (status == CACHE_INTERRUPTED || interrupted()) { aborted = true; goto done; }
    if (status == CACHE_INVALID && offset) goto restart_full;
    if (status != CACHE_VALID) {
        snprintf(error, sizeof error, "%s", discard_tmp ? "Size or SHA-256 mismatch" : "Cannot verify download on SD"); goto done;
    }
    if (rename(tmp, job.view.path)) { snprintf(error, sizeof error, "Could not save verified file"); goto done; }
    ok = true;
    goto done;
restart_full:
    // Only a resumed transfer enters this path. One bounded restart with a
    // fresh file also works when the retry budget was about to run out.
    offset = 0;
    discard_tmp = false;
    if (unlink(tmp) && errno != ENOENT) { snprintf(error,sizeof error,"Cannot restart partial download"); goto done; }
    received(index,0);
    goto start_transfer;
done:
    if (discard_tmp) unlink(tmp);
    unsigned saved_bytes = !ok && !discard_tmp ? partial_bytes(&job, tmp) : 0;
    bool still_cached = job.view.state == MEDIA_VERIFYING && !attempted && has_expected_size(&job, job.view.path);
    lock();
    Entry *e = &q.entries[index];
    if (aborted || interrupted()) {
        if (attempted && e->view.attempts) e->view.attempts--;
        if (!LOAD(q.clear_pending) || e->pack >= 0) {
            e->view.state = still_cached ? MEDIA_VERIFYING : MEDIA_QUEUED;
            e->view.received = still_cached ? e->view.total : saved_bytes;
        }
    } else if (ok) {
        if (e->pack >= 0) asset_pack_publish((unsigned)e->pack);  // art waiting for it loads now
        e->view.state = MEDIA_COMPLETED;
        e->view.received = e->view.total;
        e->view.error[0] = 0;
        e->eligible = false;
        q.ready_event = true;
    } else {
        e->view.state = MEDIA_ERROR;
        e->view.received = saved_bytes;
        snprintf(e->view.error, sizeof e->view.error, "%s", error[0] ? error : "Media operation failed");
        // A saturated raw host can reject a burst of requests. Let the rest
        // of the queue progress between bounded, increasingly spaced attempts.
        bool official = !strncmp(e->url, RAW_STORE, sizeof RAW_STORE - 1);
        unsigned limit = server_busy && official ? 8 : 3;
        unsigned shift = e->view.attempts > 4 ? 3 : e->view.attempts ? e->view.attempts - 1 : 0;
        e->eligible = retryable && e->view.attempts < limit;
        e->retry_at = e->eligible ? now_ms() + (MEDIA_RETRY_MS << shift) : 0;
    }
    if (!e->eligible && q.priority == (int)index) q.priority = -1;
    if (e->eligible && e->view.requested && e->pack < 0 && q.priority < 0) q.priority = (int)index;
    unlock();
}
static void clear_files(void) {
    bool ok = true;
    // Do not unlink files while traversing the FAT directory: an entry after a
    // deleted one can be missed. Reopen between small, bounded batches.
    while (ok && !LOAD(q.stop)) {
        DIR *d = opendir(MEDIA_CACHE);
        if (!d) { ok = errno == ENOENT; break; }
        char names[12][256];
        unsigned count = 0;
        struct dirent *e;
        errno = 0;
        while (count < 12 && (e = readdir(d))) {
            size_t len = strlen(e->d_name);
            if (e->d_name[0] == '.' || len < 5 ||
                (strcmp(e->d_name + len - 5, ".fvid") &&
                 (len < 10 || strcmp(e->d_name + len - 10, ".fvid.part")))) continue;
            if (len >= sizeof names[0]) { ok = false; continue; }
            memcpy(names[count++], e->d_name, len + 1);
        }
        if (errno) ok = false;
        if (closedir(d)) ok = false;
        for (unsigned i = 0; i < count; i++) {
            char path[sizeof MEDIA_CACHE + sizeof names[0] + 1];
            snprintf(path, sizeof path, MEDIA_CACHE "/%.255s", names[i]);
            if (unlink(path) && errno != ENOENT) ok = false;
        }
        if (count < 12) break;
    }
    lock();
    q.clear_result = ok ? 1 : -1;
    if (!ok) snprintf(q.error, sizeof q.error, "Some video cache files could not be removed");
    STORE(q.clear_pending, false);
    unlock();
}
// Called with the queue locked. A repeated request never restarts a transfer.
static void request_locked(Entry *e) {
    e->view.requested = true;
    if (e->view.state == MEDIA_DEFERRED && e->url[0]) {
        e->view.state = MEDIA_QUEUED;
        e->view.attempts = 0;
        e->eligible = true;
    }
}

static void worker(void *unused) {
    load_manifest();
    asset_pack_prune();
    while (!LOAD(q.stop)) {
        if (LOAD(q.clear_pending)) { clear_files(); continue; }
        int next = -1;
        if (!LOAD(q.paused)) {
            uint64_t now = now_ms();
            int wanted = asset_take_wanted();
            lock();
            // Explicit playback takes priority over newly visible artwork. Keep
            // the artwork request pending until the video has had its turn.
            bool universal = LOAD(q.universal);
            for (unsigned i = 0; i < q.count; i++) {
                Entry *e = &q.entries[i];
                if (e->pack < 0) continue;
                if (e->pack == wanted || (universal && e->view.on_demand)) request_locked(e);
                if (e->pack == wanted && e->eligible &&
                    (e->view.state == MEDIA_QUEUED || e->view.state == MEDIA_VERIFYING))
                    q.art_priority = (int)i;
            }
            for (unsigned i = 0; i < q.count; i++) {
                Entry *e = &q.entries[i];
                if (e->eligible && (e->view.state == MEDIA_QUEUED || e->view.state == MEDIA_VERIFYING ||
                    (e->view.state == MEDIA_ERROR && now >= e->retry_at))) {
                    // A missing pack can spend seconds waiting on DNS while
                    // offline. Let cached art become available before that wait.
                    if ((int)i == q.priority) { next = (int)i; break; }
                    if (next < 0 || (int)i == q.art_priority ||
                        (next != q.art_priority && e->view.state == MEDIA_VERIFYING && q.entries[next].view.state != MEDIA_VERIFYING))
                        next = (int)i;
                }
            }
            if (next == q.priority) q.priority = -1;
            if (next == q.art_priority) q.art_priority = -1;
            unlock();
        }
        bg_wait();
        if (next >= 0) run_item((unsigned)next);
        else svcSleepThread(20000000); // idle worker, no main-thread wait or busy spin
    }
    STORE(q.done, true);
}

bool media_start(void) {
    if (LOAD(q.stop)) return false;
    if (q.thread) return true;
    if (!q.initialized) {
        LightLock_Init(&q.lock);
        q.initialized = true;
        q.priority = q.art_priority = -1;
    } else if (now_ms() < q.retry_start) return false;
    q.error[0] = 0;
    q.loading = true;
    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    q.thread = threadCreate(worker, NULL, 64 * 1024, priority + 2, -2, false);
    if (!q.thread) {
        q.loading = false;
        q.retry_start = now_ms() + 3000;
        snprintf(q.error, sizeof q.error, "Not enough memory for media worker");
        return false;
    }
    return true;
}
void media_pump(void) {
    // Only the main thread reads the live settings.
    STORE(q.universal, S.universal);
    if (q.thread && LOAD(q.done) && threadJoin(q.thread, 0) == 0) {
        threadFree(q.thread); q.thread = NULL;
    }
}
bool media_loading(void) { if (!q.initialized) return false; lock(); bool v = q.loading; unlock(); return v; }
unsigned media_count(void) { if (!q.initialized) return 0; lock(); unsigned n = q.count; unlock(); return n; }
bool media_item(unsigned i, MediaItem *out) {
    if (!q.initialized || !out) return false;
    lock();
    bool ok = i < q.count;
    if (ok) {
        *out = q.entries[i].view;
        out->progress = out->total ? fminf(1, out->received / (float)out->total) : 0;
        uint64_t now = now_ms(), at = q.entries[i].retry_at;
        out->retrying = out->state == MEDIA_ERROR && q.entries[i].eligible;
        out->retry_seconds = out->retrying && at > now ? (unsigned)((at - now + 999) / 1000) : 0;
    }
    unlock(); return ok;
}
int media_find(const char *app, const char *id) {
    if (!q.initialized) return -1;
    lock(); int i = find_locked(app, id); unlock(); return i;
}
bool media_prioritize(const char *app, const char *id) {
    if (!q.initialized || LOAD(q.stop)) return false;
    lock(); int i = find_locked(app, id);
    bool ok = i >= 0 && !LOAD(q.clear_pending);
    if (ok) {
        Entry *e = &q.entries[i];
        request_locked(e);
        ok = e->eligible || e->view.state == MEDIA_COMPLETED;
        if (e->eligible && e->view.state != MEDIA_DOWNLOADING) q.priority = i;
    }
    unlock(); return ok;
}
bool media_recheck_video(const char *app, const char *id) {
    if (!q.initialized || LOAD(q.stop)) return false;
    lock(); int i = find_locked(app,id);
    bool ok = i >= 0 && q.entries[i].pack < 0 && !LOAD(q.clear_pending) &&
              q.entries[i].view.state == MEDIA_COMPLETED;
    if (ok) {
        Entry *e = &q.entries[i];
        e->view.state = MEDIA_VERIFYING;
        e->view.attempts = 0;
        e->eligible = true;
        e->view.requested = true;
        q.priority = i;
    }
    unlock(); return ok;
}
static bool retry_locked(unsigned i) {
    Entry *e = &q.entries[i];
    if (!e->url[0] || (e->view.state != MEDIA_ERROR && e->view.state != MEDIA_CLEARED)) return false;
    e->view.state = MEDIA_QUEUED;
    e->view.received = e->view.attempts = 0;
    e->view.error[0] = 0;
    e->eligible = true; e->retry_at = 0;
    return true;
}
bool media_retry(const char *app, const char *id) {
    if (!q.initialized || LOAD(q.stop)) return false;
    lock(); int i = find_locked(app, id);
    bool ok = i >= 0 && !LOAD(q.clear_pending) && retry_locked((unsigned)i);
    if (ok) { request_locked(&q.entries[i]); q.priority = i; }
    unlock(); return ok;
}
void media_retry_all(void) {
    if (!q.initialized || LOAD(q.stop)) return;
    lock();
    if (!LOAD(q.clear_pending)) {
        q.suspended = false;
        for (unsigned i = 0; i < q.count; i++) if (media_in_package(&q.entries[i].view)) retry_locked(i);
    }
    unlock();
}
void media_set_paused(bool paused) { STORE(q.paused, paused); }
bool media_paused(void) { return LOAD(q.paused); }
bool media_path_ready(const char *path) {
    if (!q.initialized || !path || !*path) return false;
    lock(); bool ready = false;
    if (!LOAD(q.clear_pending)) for (unsigned i = 0; i < q.count; i++)
        if (q.entries[i].view.state == MEDIA_COMPLETED && !strcmp(path, q.entries[i].view.path)) { ready = true; break; }
    unlock(); return ready;
}
bool media_ready_path(const char *app, const char *id, char *out, size_t size) {
    if (!out || !size) return false;
    out[0] = 0;
    if (!q.initialized) return false;
    lock(); int i = find_locked(app, id);
    bool ready = i >= 0 && !LOAD(q.clear_pending) && q.entries[i].view.state == MEDIA_COMPLETED && strlen(q.entries[i].view.path) < size;
    if (ready) snprintf(out, size, "%s", q.entries[i].view.path);
    unlock(); return ready;
}
bool media_take_ready(void) {
    if (!q.initialized) return false;
    lock(); bool ready = q.ready_event; q.ready_event = false; unlock(); return ready;
}
const char *media_queue_error(void) {
    static char error[160];
    error[0] = 0;
    if (q.initialized) { lock(); snprintf(error, sizeof error, "%s", q.error); unlock(); }
    return error;
}
bool media_clear(void) {
    if (!q.initialized && !media_start()) return false;
    if (!q.thread || LOAD(q.stop)) return false;
    lock();
    q.suspended = true;
    q.clear_result = 0;
    q.error[0] = 0;
    q.ready_event = false;
    q.priority = -1;
    STORE(q.clear_pending, true);
    // Resource packs are the store's own art, not a cache: clearing keeps them.
    for (unsigned i = 0; i < q.count; i++) {
        if (q.entries[i].pack >= 0) continue;
        q.entries[i].eligible = false;
        q.entries[i].view.state = q.entries[i].view.on_demand ? MEDIA_DEFERRED : MEDIA_CLEARED;
        q.entries[i].view.requested = false;
        q.entries[i].view.received = 0;
        q.entries[i].retry_at = 0;
    }
    unlock();
    if (watch.pending) watch.terminal = -2;
    watch.path[0] = 0;
    return true;
}
int media_clear_poll(void) { if (!q.initialized) return 0; lock(); int r = q.clear_result; unlock(); return r; }
bool media_clearing(void) { return LOAD(q.clear_pending); }
void media_shutdown(void) { STORE(q.stop, true); }
#ifdef MEDIA_HOST_TEST
#define thread_reap(t) (threadJoin(*(t), U64_MAX), threadFree(*(t)), *(t) = NULL, true)
#endif
// The transfer aborts at its next callback; a worker still inside DNS or TLS at the
// shutdown deadline is left behind rather than waited for.
void media_exit(void) {
    media_shutdown();
    if (q.thread) thread_reap(&q.thread);
}

bool media_request(const char *app, const char *id) {
    if (watch.pending) return false;
    memset(&watch, 0, sizeof watch);
    if (!safe_id(app) || !safe_id(id) || !media_start()) {
        snprintf(watch.error, sizeof watch.error, "Video unavailable"); return false;
    }
    snprintf(watch.app, sizeof watch.app, "%s", app);
    snprintf(watch.id, sizeof watch.id, "%s", id);
    watch.pending = true;
    watch.awaiting_manifest = media_loading();
    if (!watch.awaiting_manifest) media_prioritize(app, id);
    return true;
}
bool media_busy(void) { return watch.pending; }
void media_cancel(void) { if (watch.pending) watch.terminal = -2; }
int media_poll(void) {
    if (!watch.pending) return 0;
    int result = watch.terminal;
    if (!result && LOAD(q.stop)) result = -2;
    if (!result && media_loading()) return 0;
    if (!result) {
        if (watch.awaiting_manifest) {
            watch.awaiting_manifest = false;
            media_prioritize(watch.app, watch.id);
        }
        int i = media_find(watch.app, watch.id);
        MediaItem item;
        if (i < 0 || !media_item((unsigned)i, &item)) {
            snprintf(watch.error, sizeof watch.error, "Video unavailable"); result = -1;
        } else if (item.state == MEDIA_COMPLETED && media_ready_path(watch.app, watch.id, watch.path, sizeof watch.path)) result = 1;
        else if (item.state == MEDIA_DEFERRED) result = -2;
        else if (item.state == MEDIA_ERROR && !item.retrying) { snprintf(watch.error, sizeof watch.error, "%s", item.error); result = -1; }
        else if (item.state == MEDIA_CLEARED) result = -2;
    }
    if (result) watch.pending = false;
    return result;
}
const char *media_path(void) { return media_path_ready(watch.path) ? watch.path : ""; }
const char *media_error(void) { return watch.error; }
static MediaItem watched(void) {
    MediaItem item = {0};
    int i = media_find(watch.app, watch.id);
    if (i >= 0) media_item((unsigned)i, &item);
    return item;
}
unsigned media_received(void) { return watched().received; }
unsigned media_total(void) { return watched().total; }
float media_progress(void) { return watched().progress; }
bool media_verifying(void) { return watched().state == MEDIA_VERIFYING; }
