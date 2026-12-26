#include "install_rules.h"
// Installer thread. One job at a time; steps follow the catalog's install script.
#ifdef FORGE_INSTALL_HOST_TEST
#include "../tests/install-host.h"
#else
#include "install.h"
#ifndef FORGE_INSTALL_HOST_TEST
#include "http_cache.h"
#endif
#include "network.h"
#include "dsp_dump.h"
#include "forge_mode.h"
#endif
#include <archive.h>
#include <archive_entry.h>
#include <curl/curl.h>
#include <errno.h>
#include <malloc.h>
#ifndef FORGE_INSTALL_HOST_TEST
#include <mbedtls/sha256.h>
#endif
#include <dirent.h>
#include <limits.h>
#include <stdarg.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SOC_SIZE 0x100000
#define MAX_JOBS 16

static Job jobs[MAX_JOBS];
static int njobs;
static LightLock lock;
static LightEvent wake;
static Thread worker;
static volatile bool quit;
static bool recovering;      // the worker is settling an interrupted installation (atomic)
static Job *restoring;       // borrowed stack job, protected by lock until recovery releases it
static u32 *soc_buf;
static bool net_ok;
static char sums[8192]; // SHA256SUMS of the release being installed

void tvars(char *out, size_t n, const char *tmpl, const char *k1, const char *v1, const char *k2, const char *v2) {
    size_t o = 0;
    for (const char *p = tmpl; *p && o + 1 < n;) {
        if (*p == '{') {
            const char *end = strchr(p, '}');
            if (end) {
                size_t kl = end - p - 1;
                const char *v = NULL;
                if (k1 && strlen(k1) == kl && !strncmp(p + 1, k1, kl))
                    v = v1;
                if (k2 && strlen(k2) == kl && !strncmp(p + 1, k2, kl))
                    v = v2;
                if (v) {
                    while (*v && o + 1 < n)
                        out[o++] = *v++;
                    p = end + 1;
                    continue;
                }
            }
        }
        out[o++] = *p++;
    }
    out[o] = 0;
}

// All application writes are staged. Only tx_publish touches existing files, and it
// keeps the previous bytes until the durable installed-record commit succeeds.
//
// Interruption (power, crash, closing during a download) can leave this folder behind.
// tx_recover settles it from what is on the SD alone: the inventory written before the
// first live change, the CIA markers and the saved installed record. Uncommitted work is
// undone (the previous version is kept); committed work is completed. The next install
// therefore always starts from an empty folder.
#define TX_DIR DATA_DIR "/install-transaction"
#define TX_JOURNAL TX_DIR "/recovery.json"
#define TX_DIRS TX_DIR "/dirs.txt"              // folders this installation created
#define TX_CIA_STARTED TX_DIR "/cia-started"    // AM may have replaced the title from here on
#define TX_REPAIRED TX_DIR "/data-finished"
#define TX_CIA_FINISHED TX_DIR "/cia-finished"  // AM committed the new title
#define TX_KEPT DATA_DIR "/install-transaction-kept-"
#define TX_TRIES TX_DIR "/recover-attempts"      // starts that began settling this transaction
#define TX_RECOVER_TRIES 3
#define PATH_CAP 512
#define FILE_LIMIT 0x7fffffffULL // stdio/newlib signed offsets on this target
#define TX_LIMIT 4096

typedef struct {
    char path[PATH_CAP], stage[96], backup[96];
    bool deleted, published, had_old, remove_live, personal;
    char replace_hash[65]; // Only replace the exact personal resource inspected before download.
    char digest[65];       // SHA-256 of the staged bytes, computed while this job wrote them
} TxFile;
// Staged files live in fixed blocks, never in one growing array: an archive with a thousand
// files (Celeste: 1216) needed one contiguous 1.7 MB block, which a console with fragmented
// memory could not give ("Out of memory" with gigabytes free on the SD). Blocks also keep
// every TxFile where it is, so a pointer stays valid while the list grows.
#define TX_BLOCK 64
typedef struct {
    TxFile *blocks[TX_LIMIT / TX_BLOCK];
    int count;
    json_t *dirs;
    char cia_path[PATH_CAP];
    JobStep *cia_step;
    u64 title_id;
    bool had_title, cia_attempted, cia_unchanged;
    // The title was installed without forge.store's copy of its package: it cannot be
    // put back, so once AM commits the new title the installation is completed instead.
    bool no_restore;
    u16 old_version, new_version;
    char cia_cache[PATH_CAP];
    char cia_streamed[PATH_CAP];  // catalog path of the CIA that went straight into AM
    char cia_digest[65];          // its SHA-256, computed while it streamed
    bool cia_reused;              // the same CIA is already installed: nothing to download
    Handle cia_stream_handle;
    bool cia_stream_pending;
} Transaction;
static Transaction tx;
static u64 job_serial;

static bool fail(Job *j, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(j->error, sizeof j->error, fmt, ap);
    va_end(ap);
    return false;
}

static bool checked(char *out, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(out, n, fmt, ap);
    va_end(ap);
    if (len < 0 || (size_t)len >= n) {
        if (n) out[0] = 0;
        return false;
    }
    return true;
}

// Reject traversal, device injection, FAT aliases and paths we cannot represent.
static bool safe_path(const char *p) {
    if (!p || strncmp(p, "sdmc:/", 6) || strlen(p) >= PATH_CAP) return false;
    p += 6;
    while (*p) {
        const char *end = strchr(p, '/');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (!n || n > 255 || p[n - 1] == '.' || p[n - 1] == ' ') return false;
        for (size_t i = 0; i < n; ++i)
            if ((unsigned char)p[i] < 32 || strchr(":\\*?\"<>|%", p[i])) return false;
        p += n;
        if (*p) p++;
    }
    return true;
}

static bool sd_path(char *out, size_t n, const char *p) {
    const char *vars[][2] = {{"%3DSX%", "/3ds"}, {"%TMP%", "/3ds/forge-store/tmp"},
                            {"%NDS%", "/nds"}, {"%FIRM%", "/luma/payloads"}};
    if (!p || !*p) return false;
    char tmp[PATH_CAP];
    if (!checked(tmp, sizeof tmp, "%s", p)) return false;
    for (unsigned i = 0; i < 4; i++) {
        char *at = strstr(tmp, vars[i][0]);
        if (at) {
            char replaced[PATH_CAP];
            *at = 0;
            if (!checked(replaced, sizeof replaced, "%s%s%s", tmp, vars[i][1], at + strlen(vars[i][0]))) return false;
            strcpy(tmp, replaced);
        }
    }
    return checked(out, n, "sdmc:%s", tmp) && safe_path(out) &&
           strncmp(out, TX_DIR, strlen(TX_DIR)) &&
           strcmp(out, DATA_DIR "/installed.json") && strcmp(out, DATA_DIR "/settings.json");
}

static bool durable_close(FILE *f);

// Folders are created outside the staging folder, so recovery needs their names too.
static bool note_dir(const char *path) {
    FILE *f = fopen(TX_DIRS, "ab");
    if (!f) return false;
    bool ok = fprintf(f, "%s\n", path) > 0;
    return durable_close(f) && ok;
}

static bool make_dir(const char *path, bool track) {
    struct stat st;
    if (!stat(path, &st)) return S_ISDIR(st.st_mode);
    if (errno != ENOENT) return false;
    // Reserve the rollback record before creating anything.
    if (track) {
        if (json_array_append_new(tx.dirs, json_string(path))) return false;
        if (!note_dir(path)) { json_array_remove(tx.dirs, json_array_size(tx.dirs) - 1); return false; }
    }
    if (!mkdir(path, 0777)) return true;
    if (track) json_array_remove(tx.dirs, json_array_size(tx.dirs) - 1);
    return false;
}

static bool mkdirs(const char *path, bool is_file) {
    char p[PATH_CAP];
    if (!safe_path(path) || !checked(p, sizeof p, "%s", path)) return false;
    for (char *slash = strchr(p + 6, '/'); slash; slash = strchr(slash + 1, '/')) {
        *slash = 0;
        bool ok = make_dir(p, tx.dirs != NULL);
        *slash = '/';
        if (!ok) return false;
    }
    if (!is_file && strlen(p) > 6) {
        if (p[strlen(p) - 1] == '/') p[strlen(p) - 1] = 0;
        return make_dir(p, tx.dirs != NULL);
    }
    return true;
}

static TxFile *tx_at(int i) { return &tx.blocks[i / TX_BLOCK][i % TX_BLOCK]; }
static void tx_free_blocks(void) {
    for (int i = 0; i < TX_LIMIT / TX_BLOCK; ++i) free(tx.blocks[i]);
}

static TxFile *tx_find(const char *path) {
    for (int i = 0; i < tx.count; ++i)
        if (!strcasecmp(tx_at(i)->path, path)) return tx_at(i); // FAT is case insensitive
    return NULL;
}

static TxFile *tx_file(Job *j, const char *path) {
    if (!safe_path(path) || !strcmp(path, "sdmc:/") || !strcasecmp(path, DATA_DIR) ||
        !strcasecmp(path,"sdmc:/boot.firm") ||
        (!strncasecmp(path, DATA_DIR "/", strlen(DATA_DIR "/")) &&
         strncasecmp(path, DATA_DIR "/tmp/", strlen(DATA_DIR "/tmp/")) &&
         (!tx.cia_cache[0] || strcmp(path, tx.cia_cache)))) { fail(j, "Unsafe destination"); return NULL; }
    TxFile *e = tx_find(path);
    if (e) return e;
    if (tx.count == TX_LIMIT) { fail(j, "Archive file limit exceeded"); return NULL; }
    TxFile **block = &tx.blocks[tx.count / TX_BLOCK];
    if (!*block && !(*block = malloc(TX_BLOCK * sizeof **block))) { fail(j, "%s", T("install.outOfRam")); return NULL; }
    e = tx_at(tx.count);
    memset(e, 0, sizeof *e);
    strcpy(e->path, path);
    snprintf(e->stage, sizeof e->stage, TX_DIR "/%04d.new", tx.count);
    snprintf(e->backup, sizeof e->backup, TX_DIR "/%04d.old", tx.count++);
    return e;
}

static const char *tx_read(const char *path) {
    TxFile *e = tx_find(path);
    return e ? (e->deleted ? NULL : e->published ? e->path : e->stage) : path;
}

#define SPACE_STEP (8u * 1024 * 1024)
// Free bytes on the SD, or 0 when they cannot be read. A slow request to the file
// system: an installation asks once, before it downloads anything.
static void fmt_size_install(char *out, size_t n, u64 bytes) {
    if (bytes >= 1024ull * 1024 * 1024) snprintf(out, n, "%.1f GB", bytes / (1024.0 * 1024 * 1024));
    else snprintf(out, n, "%.0f MB", bytes / (1024.0 * 1024) + .5);
}
static u64 sd_free_bytes(void) {
#ifdef FORGE_INSTALL_HOST_TEST
    host_space_queries++;
    return host_free_space;
#else
    // A failed query is not an empty SD: reading it as 0 refused installations with
    // gigabytes free. Ask again; if the console still cannot tell, the check steps aside
    // and a full SD stops the installation at its first failed write instead.
    for (int tries = 0; tries < 3; ++tries) {
        FS_ArchiveResource r;
        if (R_SUCCEEDED(FSUSER_GetArchiveResource(&r, SYSTEM_MEDIATYPE_SD)) && r.clusterSize)
            return (u64)r.freeClusters * r.clusterSize;
        svcSleepThread(100 * 1000 * 1000);
    }
    return UINT64_MAX;
#endif
}
static bool free_space(u64 need) {
#ifdef FORGE_INSTALL_HOST_TEST
    host_space_queries++;
    return host_free_space >= need;
#else
    return sd_free_bytes() >= need + 1024 * 1024;
#endif
}

static bool durable_close(FILE *f) {
    bool ok = fflush(f) == 0;
    if (ok && fsync(fileno(f))) ok = false;
    if (fclose(f)) ok = false;
    return ok;
}

static void tx_recover(void);
static bool tx_clear(bool inventory_first);

static void tx_new_id(char *out, size_t n) {
    static u32 counter;
    snprintf(out, n, "%llx-%llx-%lx", (unsigned long long)time(NULL), (unsigned long long)svcGetSystemTick(),
             (unsigned long)++counter);
}

static bool tx_begin(Job *j) {
    memset(&tx, 0, sizeof tx);
    if (!mkdirs(DATA_DIR, false)) return fail(j, "SD card unavailable");
    if (mkdir(TX_DIR, 0777)) {
        // An earlier installation was interrupted or could not finish cleaning up. Settle it
        // first (undo, or complete when it was committed) so this one starts fresh.
        tx_recover();
        if (mkdir(TX_DIR, 0777)) return fail(j, "Cannot prepare " TX_DIR);
    }
    tx_new_id(j->transaction, sizeof j->transaction);
    tx.dirs = json_array();
    j->files = json_array();
    j->dirs = json_array();
    j->hashes = json_object();
    return tx.dirs && j->files && j->dirs && j->hashes;
}

static bool tx_finish(Job *j, bool success) {
    if (tx.cia_stream_pending) AM_CancelCIAInstall(tx.cia_stream_handle);
    bool ok = true;
    for (int i = tx.count - 1; i >= 0; --i) {
        TxFile *e = tx_at(i);
        if (success) {
            if (e->had_old && remove(e->backup) && errno != ENOENT) ok = false;
            if (remove(e->stage) && errno != ENOENT) ok = false;
        } else {
            // The exact inverse of tx_publish: the new file goes back to its staged name before
            // the previous one returns. At every step the SD reads the way recovery expects (a
            // staged file present means "not published"), so a cut here never loses either file.
            bool back = !e->published || !rename(e->path, e->stage) || errno == ENOENT;
            if (!back) ok = false;
            else if (e->had_old && rename(e->backup, e->path)) ok = false;
        }
    }
    if (!success) {
        for (size_t i = json_array_size(tx.dirs); i > 0; --i) {
            const char *dir = json_string_value(json_array_get(tx.dirs, i - 1));
            if (rmdir(dir) && errno != ENOENT && errno != ENOTEMPTY) ok = false;
        }
    }
    // Completed: the backups are gone, the inventory goes last. Rolled back: nothing is
    // published any more, so the inventory goes first and the staged files after it.
    if (ok) ok = tx_clear(!success);
    // Whatever is left is settled from the SD before the next installation (tx_recover).
    if (!ok) fail(j, "SD cleanup incomplete; it is retried before the next installation");
    tx_free_blocks(); json_decref(tx.dirs);
    memset(&tx, 0, sizeof tx);
    return ok;
}

// Replaces or creates its live path (deleted intermediates and %TMP% never do).
static bool tx_publishes(const TxFile *e) {
    return !e->deleted && !e->remove_live && strncmp(e->path, DATA_DIR "/tmp/", strlen(DATA_DIR "/tmp/"));
}

static bool sha256_file(const char *, char [65], JobStep *, volatile bool *);

static bool tx_publish(Job *j) {
    // Every file that will reach a live path is staged now. The inventory promises it, and
    // recovery reads a missing staged file as one already moved into place.
    for (int i = 0; i < tx.count; ++i) {
        struct stat st;
        if (tx_publishes(tx_at(i)) && (stat(tx_at(i)->stage, &st) || !S_ISREG(st.st_mode)))
            return fail(j, "Missing staged file");
    }
    // Keep a human-readable recovery inventory on SD before the first live rename.
    json_t *files = json_array();
    json_t *manifest = files ? json_pack("{s:i,s:s,s:s,s:s,s:O}", "format", 2, "kind", j->uninstall ? "uninstall" : j->repair_mask ? "repair" : "install",
                                         "app", j->app && j->app->id ? j->app->id : "", "transaction", j->transaction,
                                         "files", files) : NULL;
    bool built = manifest != NULL;
    if (built && tx.title_id) {
        char title[17];
        snprintf(title, sizeof title, "%016llx", (unsigned long long)tx.title_id);
        built = !json_object_set_new(manifest, "title", json_string(title)) &&
                !json_object_set_new(manifest, "hadTitle", json_boolean(tx.had_title)) &&
                !json_object_set_new(manifest, "restore", json_boolean(!tx.no_restore)) &&
                !json_object_set_new(manifest, "oldVersion", json_integer(tx.old_version)) &&
                !json_object_set_new(manifest, "newVersion", json_integer(tx.new_version));
    }
    for (int i = 0; built && i < tx.count; ++i) {
        TxFile *e = tx_at(i);
        built = !json_array_append_new(files, json_pack("{s:s,s:s,s:s,s:b,s:b}", "path", e->path, "stage", e->stage,
                                                        "backup", e->backup, "publish", tx_publishes(e), "remove", e->remove_live));
    }
    // An uninstallation also removes the folders its installation created, once empty.
    if (built && j->uninstall && json_is_array(json_object_get(j->record, "dirs")))
        built = !json_object_set(manifest, "dirs", json_object_get(j->record, "dirs"));
    json_decref(files);
    if (!built) { json_decref(manifest); return fail(j, "%s", T("install.outOfRam")); }
    FILE *journal = fopen(TX_JOURNAL, "wb");
    bool saved = journal && json_dumpf(manifest, journal, JSON_INDENT(2)) == 0;
    if (journal && !durable_close(journal)) saved = false;
    json_decref(manifest);
    if (!saved) return fail(j, "Cannot write recovery inventory");
    for (int i = 0; i < tx.count; ++i) {
        TxFile *e = tx_at(i);
        if (j->cancel) return false;
        // Deleted intermediate downloads never modify a pre-existing file of the same name.
        if (e->deleted && !e->remove_live) continue;
        if (!strncmp(e->path, DATA_DIR "/tmp/", strlen(DATA_DIR "/tmp/"))) continue;
        struct stat st;
        if (!e->remove_live && (stat(e->stage, &st) || !S_ISREG(st.st_mode))) return fail(j, "Missing staged file");
        if (!mkdirs(e->path, true)) return fail(j, "Cannot create destination directory");
        if (!stat(e->path, &st)) {
            if(e->personal) {
                char prior[65]; JobStep step={0};
                if(!e->replace_hash[0] || !sha256_file(e->path,prior,&step,&j->cancel) || strcmp(e->replace_hash,prior))
                    return fail(j,"Personal file changed during installation; preserved");
            }
            if (!S_ISREG(st.st_mode) || rename(e->path, e->backup)) return fail(j, "Cannot back up destination");
            e->had_old = true;
        } else if (errno != ENOENT) return fail(j, "Cannot inspect destination");
        if (e->remove_live) continue;
        if (rename(e->stage, e->path)) return fail(j, "Cannot publish staged file");
        e->published = true;
        if(e->personal)json_object_del(j->hashes,e->path);
        else if (json_array_append_new(j->files, json_string(e->path))) return fail(j, "%s", T("install.outOfRam"));
    }
    if (json_array_extend(j->dirs, tx.dirs)) return fail(j, "%s", T("install.outOfRam"));
    return true;
}

// ---- downloads -------------------------------------------------------------------------
#include "forge_zip_stream.inc"
#include "bench.h"
typedef struct {
    Job *job;
    JobStep *step;
    FILE *f;
    char *mem;
    size_t mem_len, mem_cap;
    u64 base;
    u64 last_bytes;
    u64 last_tick;
    u64 written, expected;
    ForgeZipStream *zip;
    bool resumable; // the caller verifies a pinned digest before publication
    long response;
    const char *range;
    u64 range_start, range_end; // offsets within this encrypted member
    bool range_status, range_partial; // 206, then matching Content-Range
    u64 range_file;            // file offset of range_start in the current source
    u64 space_until;           // unknown size: SD space is known to suffice up to here
    mbedtls_sha256_context *sha; // the file's digest, fed with exactly the bytes written
    struct CiaSink *cia;         // set: the bytes go to the 3DS installer, not to a file
} Dl;
static bool cia_sink_write(struct CiaSink *k, const u8 *data, size_t len);

// Curl delivers one line at a time, without a terminating NUL. Do not send
// bytes to the decoder until both the status and the exact interval agree.
static void range_header(const char *data, size_t len, u64 from, u64 count, bool *status, bool *partial) {
    if (len >= 5 && !memcmp(data, "HTTP/", 5)) {
        const char *code = memchr(data + 5, ' ', len - 5);
        *status = code && data + len - code >= 5 && !memcmp(code, " 206", 4) &&
                  (code[4] == ' ' || code[4] == '\r' || code[4] == '\n');
        *partial = false;
    } else if (len >= 14 && !strncasecmp(data, "Content-Range:", 14)) {
        const char *value = data + 14, *end = data + len;
        while (value < end && (*value == ' ' || *value == '\t')) value++;
        char expected[64];
        int n = snprintf(expected, sizeof expected, "bytes %llu-%llu/",
                         (unsigned long long)from, (unsigned long long)(from + count - 1));
        *partial = *status && count && n > 0 && (size_t)n < sizeof expected && end - value > n &&
                   !strncasecmp(value, expected, n);
        *status = false;  // a second conflicting Content-Range also fails closed
    }
}

static size_t on_range_header(char *data, size_t size, size_t nmemb, void *user) {
    Dl *d = user;
    size_t len = size * nmemb;
    range_header(data, len, d->range_file, d->range_end - d->range_start, &d->range_status, &d->range_partial);
    return len;
}

static size_t deliver(Dl *d, char *data, size_t len);
static size_t on_write(char *data, size_t size, size_t nmemb, void *user) {
    Dl *d = user;
    if (size && nmemb > SIZE_MAX / size) return 0;
    size_t len = size * nmemb;
    if (d->job && d->job->cancel) return 0;
    if (len && d->job) d->job->waiting_connection = false;
    // An unavailable share can respond with a full HTML page instead of ciphertext.
    if (d->range && !d->range_partial) return 0;
    return deliver(d, data, len);
}

// Hands received bytes, in file order, to the step's sink: memory, the 3DS installer,
// the .forge decoder or a file. Returns how many it accepted.
static size_t deliver(Dl *d, char *data, size_t len) {
    if (d->mem) {
        if (len >= d->mem_cap - d->mem_len)
            return 0;
        size_t take = len;
        memcpy(d->mem + d->mem_len, data, take);
        d->mem_len += take;
        d->mem[d->mem_len] = 0;
        return len;
    }
    if (d->cia) {
        if ((d->expected && len > d->expected - d->written) || !cia_sink_write(d->cia, (const u8 *)data, len)) return 0;
        if (d->sha) mbedtls_sha256_update_ret(d->sha, (const u8 *)data, len);
        d->written += len;
        return len;
    }
    if (len > FILE_LIMIT - d->written || (d->expected && len > d->expected - d->written)) return 0;
    // Asking the SD for its free space is a slow request to the file system: once per
    // chunk it held downloads at 40-80 KB/s on an Old 3DS. A file of known size was checked
    // whole before it started; one of unknown size is checked again every 8 MiB.
    if (!d->expected && d->written + len > d->space_until) {
        if (!free_space(len + SPACE_STEP)) return 0;
        d->space_until = d->written + len + SPACE_STEP;
    }
    if (d->zip) {
        if (len > d->range_end - d->written) return 0;
        if (!forge_zip_write(d->zip, d->f, (u8 *)data, len)) return 0;
        d->written += len;
        return len;
    }
    size_t wrote = fwrite(data, 1, len, d->f);
    if (d->sha && wrote) mbedtls_sha256_update_ret(d->sha, (const u8 *)data, wrote);
    d->written += wrote;
    return wrote;
}

// Progress, done bytes and speed for `written` bytes of the file (d->written, or what the
// parallel receiver knows has been handed over while its decoder owns d->written).
static void progress_at(Dl *d, u64 written, curl_off_t total) {
    if (!d->step) return;
    curl_off_t now = (curl_off_t)written;
    if (d->expected) total = (curl_off_t)d->expected;
    if (total > 0)
        d->step->progress = (float)now / total;
    d->job->done_bytes = d->base + now;
    u64 tick = svcGetSystemTick();
    if (tick - d->last_tick > SYSCLOCK_ARM11 / 2) {
        float secs = (tick - d->last_tick) / (float)SYSCLOCK_ARM11;
        float speed = (written - d->last_bytes) / secs;
        d->job->speed = d->job->speed > 0 ? d->job->speed * 0.6f + speed * 0.4f : speed;
        d->last_tick = tick;
        d->last_bytes = now;
    }
}

static int on_progress(void *user, curl_off_t total, curl_off_t now, curl_off_t ut, curl_off_t un) {
    (void)ut;
    (void)un;
    (void)now;
    Dl *d = user;
    if (quit || (d->job && d->job->cancel))
        return 1;
    // libcurl restarts its counter after a redirect and on each range. The
    // write callback counts accepted payload bytes across the entire file.
    progress_at(d, d->written, total);
    return 0;
}

static CURLcode fetch_once(const char *url, Dl *d, char *err, size_t errn) {
    if (!url || strncmp(url, "https://", 8)) return CURLE_URL_MALFORMAT;
    CURL *c = curl_easy_init();
    if (!c)
        return CURLE_FAILED_INIT;
    char ebuf[CURL_ERROR_SIZE] = {0};
    network_options(c);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 0L); // progressing installations have no total deadline
    curl_easy_setopt(c, CURLOPT_URL, url);
    if (d->range) {
        d->range_status = d->range_partial = false;
        curl_easy_setopt(c, CURLOPT_RANGE, d->range);
        curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_range_header);
        curl_easy_setopt(c, CURLOPT_HEADERDATA, d);
    } else if (d->written && d->resumable) curl_easy_setopt(c, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)d->written);
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "forge.store/1.0 (Nintendo 3DS)");
    curl_easy_setopt(c, CURLOPT_CAINFO, "romfs:/cacert.pem");
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 25L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 64L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_BUFFERSIZE, 128 * 1024L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, d);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, d);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, ebuf);
    d->last_tick = svcGetSystemTick();
    CURLcode r = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &d->response);
    if (d->range && !d->range_partial && (r == CURLE_OK || r == CURLE_WRITE_ERROR)) {
        snprintf(err, errn, "Download source did not return the requested range (HTTP %ld)", d->response);
        r = CURLE_RANGE_ERROR;
    } else if (r != CURLE_OK) {
        network_error(err, errn, !d->range && ebuf[0] ? ebuf : curl_easy_strerror(r));
    }
    curl_easy_cleanup(c);
    return r;
}

// Only the installation worker touches this flag. A fresh step reopens its SD/AM
// sink when the transport cannot safely append to it.
static bool restart_download;

static bool connection_lost(CURLcode r) {
    return r == CURLE_COULDNT_RESOLVE_HOST || r == CURLE_COULDNT_CONNECT ||
           r == CURLE_OPERATION_TIMEDOUT || r == CURLE_PARTIAL_FILE ||
           r == CURLE_RECV_ERROR || r == CURLE_SEND_ERROR || r == CURLE_GOT_NOTHING;
}

static bool wait_connection(Job *j) {
    j->waiting_connection = true;
    j->speed = 0;
    j->error[0] = 0;
    for (int i = 0; i < 30 && !quit && !j->cancel; ++i) svcSleepThread(100000000);
    return !quit && !j->cancel;
}

static CURLcode fetch(const char *url, Dl *d, char *err, size_t errn) {
    for (;;) {
        if (quit || d->job->cancel) return CURLE_ABORTED_BY_CALLBACK;
        u64 start = d->written;
        CURLcode r = fetch_once(url, d, err, errn);
        if (start && !d->range && (r == CURLE_RANGE_ERROR || d->response == 416)) restart_download = true;
        if (!connection_lost(r)) return r;
        if (!wait_connection(d->job)) return CURLE_ABORTED_BY_CALLBACK;
        if (d->mem) {
            d->mem_len = 0;
            d->mem[0] = 0;
        } else if (d->written && (!d->resumable || d->written == d->expected ||
                                  (d->range && d->written > start && d->response != 206))) {
            restart_download = true;
            return r;
        } else if (d->range && d->written > start) {
            return r; // fetch_member rebuilds the range from the accepted bytes
        }
        err[0] = 0;
    }
}

// ---- parallel ranges ------------------------------------------------------------------------
// The 3DS Wi-Fi gives one TCP connection little bandwidth: its window, not the radio, limits
// it. Like 3dsDL, a large file is fetched over several connections at once, each asking for
// a different 1 MiB piece. Connections stay open between pieces and between files on the
// same host, so TLS is negotiated once instead of for every request.
// The installer needs the bytes in order (AM, the .forge decoder). Receiving and writing run
// on two threads: this one only reads the sockets into the piece buffers, and a decoder
// thread below it hands the bytes that are next in line to the sink (decrypt, inflate,
// SHA-256, SD). Before, one thread did both: while it spent a second or two decoding a
// finished piece nobody read the sockets, their TCP windows filled and Catbox stopped
// sending (forge.test bench on an Old 3DS: bursts and seconds at 0 KB/s).
// There are twice as many piece buffers as connections: a connection that finishes a piece
// ahead of the one being written starts the next piece at once instead of waiting for its
// turn. Measured on an Old 3DS with forge.speed against Catbox (32 MB part, 4 connections):
// 4 buffers left connections idle 12-60% of the time and gave 458-525 KB/s; 8 buffers kept
// them busy, 542-594 KB/s.
#ifndef FETCH_CONNECTIONS
#define FETCH_CONNECTIONS 4
#endif
#ifndef FETCH_SLOTS
#define FETCH_SLOTS (2 * FETCH_CONNECTIONS)
#endif
#ifndef FETCH_BOOST
#define FETCH_BOOST 0x2F  // receiver priority while bytes flow (the interface runs at 0x30); 0: off
#endif
#ifndef FETCH_PIECE
#define FETCH_PIECE (1024u * 1024u)
#endif
#define FETCH_PARALLEL_MIN (2u * FETCH_PIECE)

typedef struct {
    CURL *c;
    char *buf;                  // FETCH_PIECE bytes
    u64 start, end;             // file offsets [start, end); set by the receiving thread
    u32 got, sent;              // bytes received (receiver) / handed to the sink (decoder): atomic
    bool busy, status, partial;         // a request is running; its response is 206 for our start
    char range[48];
} Piece;
static struct { CURLM *m; Piece p[FETCH_SLOTS]; int slots; Dl *d; u64 pos; bool sink_failed; } pool;  // pos: atomic
// The receiver and the decoder share the counts through acquire/release atomics:
//  - receiver: copies bytes into buf, then publishes got (release).
//  - decoder: reads sent, then got (acquire); only with sent < got does it read start, which
//    the receiver wrote before publishing that got; after handing bytes over it publishes
//    pos, then sent (release).
//  - a slot is reused only when sent equals its size, resetting got, then sent, then start:
//    whoever sees the new sent sees the new got (0) too, so old bytes are never delivered.
#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

bool network_bulk;  // a parallel download is running (atomic; network.c reads it in benches)

// ---- decoder ----
static struct { Thread t; bool stop, drain, failed; } dec;  // flags: atomic
#ifdef FORGE_INSTALL_HOST_TEST
#include <pthread.h>
static pthread_t dec_host;
#define DEC_IDLE() usleep(1000)
#else
#define DEC_IDLE() svcSleepThread(3000000)  // 3 ms
#endif

// Hands every received byte that is next in line to the sink. True when it handed any.
static bool drain_ready(void) {
    bool any = false;
    for (bool moved = true; moved && !LOAD(dec.failed) && !LOAD(dec.stop);) {
        moved = false;
        for (int i = 0; i < pool.slots && !LOAD(dec.failed); i++) {
            Piece *p = &pool.p[i];
            u32 sent = LOAD(p->sent), got = LOAD(p->got);
            if (sent >= got || p->start + sent != LOAD(pool.pos)) continue;
            size_t n = got - sent, took = 0;
            BENCH_TIME(B_DELIVER_OUT, took = deliver(pool.d, p->buf + sent, n));
            if (took != n) { STORE(dec.failed, true); break; }
            STORE(pool.pos, LOAD(pool.pos) + n);
            STORE(p->sent, sent + (u32)n);  // last: a slot is reused once sent reaches its size
            moved = any = true;
        }
    }
    return any;
}

static void decoder_main(void *unused) {
    (void)unused;
    while (!LOAD(dec.stop) && !LOAD(dec.failed)) {
        if (drain_ready()) continue;
        if (LOAD(dec.drain)) break;  // the receiver has finished: nothing more will arrive
        DEC_IDLE();
    }
}
#ifdef FORGE_INSTALL_HOST_TEST
static void *decoder_host(void *a) { decoder_main(a); return NULL; }
#endif

static bool decoder_start(void) {
    memset(&dec, 0, sizeof dec);
#ifdef FORGE_INSTALL_HOST_TEST
    if (pthread_create(&dec_host, NULL, decoder_host, NULL)) return false;
    dec.t = (Thread)1;
#else
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    dec.t = threadCreate(decoder_main, NULL, 64 * 1024, prio < 0x3E ? prio + 1 : 0x3F, IS_NEW3DS ? 2 : -2, false);
    if (!dec.t && IS_NEW3DS) dec.t = threadCreate(decoder_main, NULL, 64 * 1024, prio < 0x3E ? prio + 1 : 0x3F, -2, false);
#endif
    return dec.t != NULL;
}

// drain: deliver what is already in line first; otherwise stop at once.
static void decoder_finish(bool drain) {
    if (!dec.t) { if (drain) drain_ready(); return; }
    if (drain) STORE(dec.drain, true); else STORE(dec.stop, true);
#ifdef FORGE_INSTALL_HOST_TEST
    pthread_join(dec_host, NULL);
#else
    threadJoin(dec.t, U64_MAX);
    threadFree(dec.t);
#endif
    dec.t = NULL;
}


static size_t piece_header(char *data, size_t size, size_t nmemb, void *user) {
    Piece *p = user;
    size_t len = size * nmemb;
    range_header(data, len, p->start, p->end - p->start, &p->status, &p->partial);
    return len;
}

static size_t piece_write(char *data, size_t size, size_t nmemb, void *user) {
    Piece *p = user;
    size_t len = size * nmemb;
    Dl *d = pool.d;
    if (!p->partial || len > p->end - p->start - p->got || (d->job && d->job->cancel) || LOAD(dec.failed)) return 0;
    if (len && d->job) d->job->waiting_connection = false;
    memcpy(p->buf + p->got, data, len);
    STORE(p->got, p->got + (u32)len);  // after the bytes it makes visible
    if (!dec.t) {  // no decoder thread: hand them over here
        drain_ready();
        if (LOAD(dec.failed)) { pool.sink_failed = true; return 0; }
    }
    return len;
}

static bool pool_open(void) {
    if (pool.m) return true;
    pool.m = curl_multi_init();
    if (!pool.m) return false;
    curl_multi_setopt(pool.m, CURLMOPT_MAXCONNECTS, (long)FETCH_CONNECTIONS * 2);
    curl_multi_setopt(pool.m, CURLMOPT_MAX_HOST_CONNECTIONS, (long)FETCH_CONNECTIONS);
    // The extra buffers are optional: with little memory free the pool works with fewer.
    for (pool.slots = 0; pool.slots < FETCH_SLOTS; pool.slots++) {
        Piece *p = &pool.p[pool.slots];
        p->c = curl_easy_init();
        p->buf = malloc(FETCH_PIECE);
        if (!p->c || !p->buf) {
            if (p->c) curl_easy_cleanup(p->c);
            free(p->buf);
            memset(p, 0, sizeof *p);
            break;
        }
    }
    return pool.slots > 0;
}

static void pool_close(void) {
    for (int i = 0; i < FETCH_SLOTS; i++) {
        Piece *p = &pool.p[i];
        if (p->c && p->busy && pool.m) curl_multi_remove_handle(pool.m, p->c);
        if (p->c) curl_easy_cleanup(p->c);
        free(p->buf);
        memset(p, 0, sizeof *p);
    }
    if (pool.m) curl_multi_cleanup(pool.m);
    pool.m = NULL;
    pool.slots = 0;
}

static bool piece_start(Piece *p, const char *url, u64 start, u64 end) {
    // In this order: the decoder never sees the new start with the old counts.
    STORE(p->got, 0);
    STORE(p->sent, 0);
    p->start = start; p->end = end; p->status = p->partial = false;
    snprintf(p->range, sizeof p->range, "%llu-%llu", (unsigned long long)start, (unsigned long long)(end - 1));
    CURL *c = p->c;
    curl_easy_reset(c);
    network_options(c);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 0L);
    curl_easy_setopt(c, CURLOPT_RANGE, p->range);
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "forge.store/1.0 (Nintendo 3DS)");
    curl_easy_setopt(c, CURLOPT_CAINFO, "romfs:/cacert.pem");
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 25L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 64L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_BUFFERSIZE, 128 * 1024L);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, piece_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, p);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, piece_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, p);
    curl_easy_setopt(c, CURLOPT_PRIVATE, p);
    if (curl_multi_add_handle(pool.m, c) != CURLM_OK) return false;
    p->busy = true;
    return true;
}

// Delivers bytes [from, from + count) of url to d's sink, in order, over several
// connections. CURLE_RANGE_ERROR before any byte: the server cannot serve ranges, use a
// single stream. Any other failure returns with d->written at the last delivered byte, so
// the caller resumes from there.
static CURLcode fetch_ranges(const char *url, Dl *d, u64 from, u64 count, char *err, size_t errn) {
    if (!url || strncmp(url, "https://", 8)) return CURLE_URL_MALFORMAT;
    if (!pool_open()) { pool_close(); return CURLE_OUT_OF_MEMORY; }
    u64 to = from + count, next = from;
    pool.d = d; pool.pos = from; pool.sink_failed = false;
    u64 written0 = d->written;  // the decoder owns d->written until it is joined
    CURLcode result = CURLE_OK;
    int busy = 0;
    for (int i = 0; i < pool.slots; i++) {  // nothing left over from an earlier file or attempt
        Piece *p = &pool.p[i];
        p->start = p->end = 0;
        p->got = p->sent = 0;
        p->partial = false;
    }
    decoder_start();  // without a thread the receiver hands the bytes over itself
    // While bytes flow the receiver runs just above the interface: it only copies them
    // (the decoder below does the work), so the sockets are read the moment data arrives.
    // A connection still negotiating TLS (1.5 s of CPU each on an Old 3DS) keeps it at its
    // normal priority, so opening connections never stalls the interface.
    s32 prio_before = 0x31;
    svcGetThreadPriority(&prio_before, CUR_THREAD_HANDLE);
    bool boosted = false;
    __atomic_store_n(&network_bulk, true, __ATOMIC_RELEASE);
    for (int i = 0; i < pool.slots && busy < FETCH_CONNECTIONS && next < to; i++) {
        u64 end = to - next > FETCH_PIECE ? next + FETCH_PIECE : to;
        if (!piece_start(&pool.p[i], url, next, end)) { result = CURLE_FAILED_INIT; break; }
        next = end;
        busy++;
    }
    d->last_tick = svcGetSystemTick();
    while (result == CURLE_OK && LOAD(pool.pos) < to) {
        int running = 0;
        CURLMcode performed;
        BENCH_TIME(B_PERFORM, performed = curl_multi_perform(pool.m, &running));
        if (performed != CURLM_OK) { result = CURLE_RECV_ERROR; break; }
        CURLMsg *msg;
        int left;
        while (result == CURLE_OK && (msg = curl_multi_info_read(pool.m, &left))) {
            if (msg->msg != CURLMSG_DONE) continue;
            Piece *p = NULL;
            curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, (char **)&p);
            BENCH_COUNT(long nc = 0; curl_easy_getinfo(p->c, CURLINFO_NUM_CONNECTS, &nc); bench_connects += nc; bench_pieces++);
            CURLcode transfer = msg->data.result; // message belongs to the multi handle
            curl_multi_remove_handle(pool.m, p->c);
            p->busy = false;
            busy--;
            if (pool.sink_failed || LOAD(dec.failed)) result = CURLE_WRITE_ERROR;
            else if (!p->partial && LOAD(pool.pos) == from) result = CURLE_RANGE_ERROR;
            else if (transfer != CURLE_OK) result = transfer;
            else if (p->got != p->end - p->start) result = CURLE_PARTIAL_FILE;
        }
        if (result == CURLE_OK && (pool.sink_failed || LOAD(dec.failed))) result = CURLE_WRITE_ERROR;
        // A free buffer (its piece handed over) takes the next piece while a connection is free.
        for (int i = 0; i < pool.slots && busy < FETCH_CONNECTIONS && next < to && result == CURLE_OK; i++) {
            Piece *p = &pool.p[i];
            if (p->busy || LOAD(p->sent) != p->end - p->start) continue;
            u64 end = to - next > FETCH_PIECE ? next + FETCH_PIECE : to;
            if (!piece_start(p, url, next, end)) { result = CURLE_FAILED_INIT; break; }
            next = end;
            busy++;
        }
        if (FETCH_BOOST && dec.t) {
            bool flowing = busy > 0;
            for (int i = 0; i < pool.slots; i++) if (pool.p[i].busy && !pool.p[i].got) flowing = false;
            if (flowing != boosted) {
                svcSetThreadPriority(CUR_THREAD_HANDLE, flowing ? FETCH_BOOST : prio_before);
                boosted = flowing;
            }
        }
        u64 pos = LOAD(pool.pos);
        if (quit || (d->job && d->job->cancel)) result = CURLE_ABORTED_BY_CALLBACK;
        else progress_at(d, written0 + (pos - from), 0);
        if (result != CURLE_OK || pos >= to) break;
        if (busy) BENCH_TIME(B_POLL, curl_multi_poll(pool.m, NULL, 0, 100, NULL));
        else svcSleepThread(10000000);  // all received: the decoder is finishing
    }
    for (int i = 0; i < pool.slots; i++) {
        Piece *p = &pool.p[i];
        if (p->busy) { curl_multi_remove_handle(pool.m, p->c); p->busy = false; }
    }
    __atomic_store_n(&network_bulk, false, __ATOMIC_RELEASE);
    if (boosted) svcSetThreadPriority(CUR_THREAD_HANDLE, prio_before);
    // A dropped connection keeps the bytes already in line (the caller resumes after them);
    // cancellation, a sink failure or a server without ranges stop at once.
    decoder_finish(result != CURLE_ABORTED_BY_CALLBACK && result != CURLE_WRITE_ERROR && result != CURLE_RANGE_ERROR);
    if (pool.sink_failed || dec.failed) result = CURLE_WRITE_ERROR;
    else if (result == CURLE_OK && pool.pos < to) result = CURLE_PARTIAL_FILE;
    progress_at(d, d->written, 0);
    if (result != CURLE_OK && result != CURLE_RANGE_ERROR && result != CURLE_ABORTED_BY_CALLBACK && !err[0])
        network_error(err, errn, curl_easy_strerror(result));
    pool.d = NULL;
    return result;
}

// A whole file whose size is known: several connections when the server serves ranges,
// otherwise the single stream of fetch(). Only used when the result is verified
// (pinned SHA-256), because each piece is a separate request.
static CURLcode fetch_fast(const char *url, Dl *d, char *err, size_t errn) {
    if (d->mem || !d->expected || !d->resumable || d->expected - d->written < FETCH_PARALLEL_MIN)
        return fetch(url, d, err, errn);
    for (;;) {
        if (quit || d->job->cancel) return CURLE_ABORTED_BY_CALLBACK;
        u64 before = d->written;
        CURLcode r = fetch_ranges(url, d, d->written, d->expected - d->written, err, errn);
        if (r == CURLE_OK) return r;
        if ((r == CURLE_RANGE_ERROR || r == CURLE_OUT_OF_MEMORY) && d->written == before) {
            pool_close(); // free the optional 8 MiB before opening a single connection
            err[0] = 0;
            return fetch(url, d, err, errn);
        }
        if (r == CURLE_ABORTED_BY_CALLBACK || r == CURLE_WRITE_ERROR || quit || d->job->cancel) return r;
        if (d->written > before) { err[0] = 0; continue; }  // progress: resume at once
        if (!connection_lost(r) && r != CURLE_PARTIAL_FILE) return r;
        if (!wait_connection(d->job)) return CURLE_ABORTED_BY_CALLBACK;
        err[0] = 0;
    }
}

#ifndef FORGE_ZIP_REQUEST_MAX
#define FORGE_ZIP_REQUEST_MAX (128u * 1024 * 1024)
#endif
#ifndef FORGE_RESUME_TRIES
#define FORGE_RESUME_TRIES 6
#endif
#ifndef FORGE_RESUME_WAIT
#define FORGE_RESUME_WAIT(n) svcSleepThread(1000000000LL * (n))  // 1 s, 2 s, ... between tries
#endif
// One range of an encrypted member: several connections when it is large enough.
static CURLcode member_fetch(const char *url, Dl *d, char *err, size_t errn) {
    u64 count = d->range_end - d->range_start;
    if (count < FETCH_PARALLEL_MIN) return fetch(url, d, err, errn);
    CURLcode r = fetch_ranges(url, d, d->range_file, count, err, errn);
    if ((r == CURLE_RANGE_ERROR || r == CURLE_OUT_OF_MEMORY) && d->written == d->range_start) {
        pool_close();
        err[0] = 0;
        return fetch(url, d, err, errn);
    }
    return r;
}
#ifndef FORGE_MEMBER_FETCH
#define FORGE_MEMBER_FETCH member_fetch  // host tests serve the ranges from fixture files
#endif
// Fetch an encrypted member in bounded ranges. A multi-part .forge archive is one
// stream: each part's slice continues the counter and DEFLATE state of the last.
static CURLcode fetch_member(const char *url, Dl *d, const ForgeZipMember *m, char *err, size_t errn) {
    char range[40];
    size_t count = m->parts ? json_array_size(m->parts) : 1;
    u64 base = 0;
    for (size_t part = 0; part < count; part++) {
        json_t *entry = m->parts ? json_array_get(m->parts, part) : NULL;
        const char *source = entry ? json_string_value(json_object_get(entry, "url")) : url;
        u64 end = entry ? base + (u64)json_integer_value(json_object_get(entry, "bytes")) : d->expected;
        if (!source || end > d->expected) { snprintf(err, errn, "Invalid encrypted resource part"); return CURLE_BAD_FUNCTION_ARGUMENT; }
        if (d->step && count > 1) { d->step->parts = (u8)count; d->step->part = (u8)(part + 1); }
        int stalled = 0;  // consecutive requests that added nothing
        while (d->written < end) {
            if (quit || d->job->cancel) return CURLE_ABORTED_BY_CALLBACK;
            d->range_start = d->written;
            u64 remaining = end - d->written;
            d->range_end = d->written + (remaining > FORGE_ZIP_REQUEST_MAX ? FORGE_ZIP_REQUEST_MAX : remaining);
            snprintf(range, sizeof range, "%llu-%llu", (unsigned long long)(m->offset + d->range_start - base),
                     (unsigned long long)(m->offset + d->range_end - base - 1));
            d->range = range;
            d->range_file = m->offset + d->range_start - base;
            u64 before = d->written;
            CURLcode result = FORGE_MEMBER_FETCH(source, d, err, errn);
            if (result == CURLE_OK && d->written == d->range_end) { stalled = 0; continue; }
            // Every accepted byte is already decrypted and written, so a dropped connection
            // resumes at d->written: a 1 GB resource never starts over for one bad moment.
            // Cancellation and decoder/SD failures (write errors) are final.
            if (result == CURLE_ABORTED_BY_CALLBACK || result == CURLE_WRITE_ERROR || quit || d->job->cancel)
                return result != CURLE_OK ? result : CURLE_ABORTED_BY_CALLBACK;
            stalled = d->written > before ? 0 : stalled + 1;
            if (stalled >= FORGE_RESUME_TRIES) {
                if (result == CURLE_OK) { snprintf(err,errn,"Incomplete encrypted resource range"); result = CURLE_PARTIAL_FILE; }
                return result;
            }
            FORGE_RESUME_WAIT(stalled);
        }
        base = end;
    }
    return d->written == d->expected ? CURLE_OK : CURLE_PARTIAL_FILE;
}

static bool download_to_file(Job *j, JobStep *st, const char *url, const char *path, u64 expected, const ForgeZipMember *member, const char *digest_pin) {
    if (expected > FILE_LIMIT) return fail(j, "File too large");  // SD space: checked once for the job
    TxFile *entry = tx_file(j, path);
    if (!entry) return false;
    entry->deleted = false;
    entry->digest[0] = 0;
    char partial[96];
    snprintf(partial, sizeof partial, "%s", entry->stage);
    FILE *f = fopen(partial, "wb");
    if (!f) {
        snprintf(j->error, sizeof j->error, "%.80s: %.40s", path + 5, strerror(errno));
        return false;
    }
    static char vbuf[256 * 1024];
    setvbuf(f, vbuf, _IOFBF, sizeof vbuf);
    // The SHA-256 is computed from the bytes as they reach the SD, so verification
    // needs no second pass over the file (minutes for the 1 GB game data packs).
    static mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts_ret(&sha, 0);
    Dl d = {.job = j, .step = st, .f = f, .resumable = digest_pin && strlen(digest_pin) == 64, .base = j->done_bytes, .expected = expected, .sha = &sha};
    if (member) {
        d.zip = malloc(sizeof *d.zip);
        if (!d.zip || !forge_zip_begin(d.zip, member, expected)) {
            free(d.zip); fclose(f); remove(partial); mbedtls_sha256_free(&sha);
            return fail(j, "Cannot open encrypted resource");
        }
        d.zip->sha = &sha;
        d.sha = NULL;  // the ciphertext is not the file
        d.expected = member->bytes;
    }
    CURLcode r = member ? fetch_member(url,&d,member,j->error,sizeof j->error)
                        : fetch_fast(url,&d,j->error,sizeof j->error);
    bool decoded = !d.zip || (d.zip->ended && d.zip->plain == expected);
    if (d.zip) { forge_zip_end(d.zip); free(d.zip); }
    bool disk_ok = durable_close(f);
    u8 digest[32];
    mbedtls_sha256_finish_ret(&sha, digest);
    mbedtls_sha256_free(&sha);
    if (r != CURLE_OK || !disk_ok || !decoded || j->cancel || !d.written || (d.expected && d.written != d.expected)) {
        if (r == CURLE_OK) fail(j, "Incomplete download or unexpected size");
        if (!disk_ok)
            snprintf(j->error, sizeof j->error, "SD write failed");
        remove(partial);
        return false;
    }

    j->done_bytes = d.base + d.written;
    for (int i = 0; i < 32; i++) sprintf(entry->digest + i * 2, "%02x", digest[i]);
    return true;
}

static bool release_url(char *out, size_t n, Job *j, const char *asset) {
    if (!j->app->repo || !asset || !*asset || !*j->tag) return false;
    CURL *c = curl_easy_init();
    if (!c) return false;
    char *tag = curl_easy_escape(c, j->tag, 0), *name = curl_easy_escape(c, asset, 0);
    bool ok = tag && name && checked(out, n, "https://github.com/%s/releases/download/%s/%s", j->app->repo, tag, name);
    curl_free(tag); curl_free(name); curl_easy_cleanup(c);
    return ok;
}

static void load_sums(Job *j) {
    sums[0] = 0;
    json_t *a = app_asset(j->app, j->release, "sums");
    const char *name = json_string_value(json_object_get(a, "name"));
    if (!name)
        return;
    char url[2048];
    if (!release_url(url, sizeof url, j, name)) return;
    Dl d = {.job = j, .mem = sums, .mem_cap = sizeof sums};
    char err[96];
    if (fetch(url, &d, err, sizeof err) != CURLE_OK)
        sums[0] = 0;
}

// ---- file digests --------------------------------------------------------------------------
// Reading a file back costs as much as downloading it again on a 3DS (1 GB data packs take
// minutes), so each file is hashed once:
// - files this job writes get their digest while the bytes are written (TxFile.digest);
// - files already on the SD keep theirs in HASH_CACHE, valid while the size and the
//   modification time stay the same. Staging files are never cached: their names repeat.
#define HASH_CACHE DATA_DIR "/file-hashes.json"
#define HASH_CACHE_MAX 6000
static json_t *hash_cache;
static bool hash_cache_dirty;

static bool hash_cacheable(const char *path) {
    return path && !strncmp(path, "sdmc:/", 6) && strncmp(path, TX_DIR "/", strlen(TX_DIR "/")) &&
           strncmp(path, DATA_DIR "/tmp/", strlen(DATA_DIR "/tmp/")) && strcmp(path, HASH_CACHE);
}

static bool file_stamp(const char *path, u64 *size, u64 *mtime) {
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) return false;
    *size = (u64)st.st_size;
#ifdef FORGE_INSTALL_HOST_TEST
    *mtime = (u64)st.st_mtimespec.tv_sec * 1000000000ULL + (u64)st.st_mtimespec.tv_nsec;
    return true;
#else
    return R_SUCCEEDED(archive_getmtime(path, mtime));
#endif
}

static json_t *hash_cache_get(void) {
    if (!hash_cache) {
        hash_cache = json_load_file(HASH_CACHE, 0, NULL);
        if (!json_is_object(hash_cache)) { json_decref(hash_cache); hash_cache = json_object(); }
    }
    return hash_cache;
}

static bool hash_cache_lookup(const char *path, char hex[65]) {
    u64 size, mtime;
    json_t *e = hash_cacheable(path) ? json_object_get(hash_cache_get(), path) : NULL;
    const char *h = json_string_value(json_object_get(e, "h"));
    if (!h || strlen(h) != 64 || !file_stamp(path, &size, &mtime) ||
        (u64)json_integer_value(json_object_get(e, "s")) != size ||
        (u64)json_integer_value(json_object_get(e, "m")) != mtime) return false;
    memcpy(hex, h, 65);
    return true;
}

static void hash_cache_put(const char *path, const char *hex) {
    u64 size, mtime;
    json_t *cache = hash_cacheable(path) && hex && strlen(hex) == 64 ? hash_cache_get() : NULL;
    if (!cache || !file_stamp(path, &size, &mtime)) return;
    if (json_object_size(cache) >= HASH_CACHE_MAX && !json_object_get(cache, path)) json_object_clear(cache);
    json_object_set_new(cache, path, json_pack("{s:s,s:I,s:I}", "h", hex, "s", (json_int_t)size, "m", (json_int_t)mtime));
    hash_cache_dirty = true;
}

static void hash_cache_save(void) {
    if (!hash_cache_dirty || !hash_cache) return;
    FILE *f = fopen(HASH_CACHE ".tmp", "wb");
    bool ok = f && json_dumpf(hash_cache, f, JSON_COMPACT) == 0;
    if (f && !durable_close(f)) ok = false;
    // FAT cannot rename over an existing file; a lost cache only costs one more hash pass.
    if (ok) { remove(HASH_CACHE); ok = !rename(HASH_CACHE ".tmp", HASH_CACHE); }
    if (!ok) remove(HASH_CACHE ".tmp");
    hash_cache_dirty = !ok;
}

// The digest this job computed while writing the file at `path` (its staged name, or its
// live name once published).
static const char *tx_digest(const char *path) {
    for (int i = 0; i < tx.count; ++i) {
        TxFile *e = tx_at(i);
        if (e->digest[0] && !e->deleted && !strcmp(e->published ? e->path : e->stage, path)) return e->digest;
    }
    return NULL;
}

static bool hash_file_bytes(const char *path, char hex[65], JobStep *st, volatile bool *cancel) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return false; }
    long total = ftell(f);
    if (total < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return false; }
    static u8 buf[256 * 1024];
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts_ret(&c, 0);
    long done = 0;
    size_t r;
    while ((r = fread(buf, 1, sizeof buf, f)) > 0 && !*cancel) {
        mbedtls_sha256_update_ret(&c, buf, r);
        done += r;
        st->progress = total ? (float)done / total : 1;
    }
    u8 out[32];
    mbedtls_sha256_finish_ret(&c, out);
    mbedtls_sha256_free(&c);
    bool ok = !ferror(f) && done == total && !*cancel;
    fclose(f);
    for (int i = 0; i < 32; i++)
        sprintf(hex + i * 2, "%02x", out[i]);
    return ok;
}

static bool sha256_file(const char *path, char hex[65], JobStep *st, volatile bool *cancel) {
    const char *known = tx_digest(path);
    if (known) { memcpy(hex, known, 65); st->progress = 1; return true; }
    if (hash_cache_lookup(path, hex)) { st->progress = 1; return true; }
    bool ok = hash_file_bytes(path, hex, st, cancel);
    if (ok) hash_cache_put(path, hex);
    return ok;
}

// ---- CIA ----------------------------------------------------------------------------------
static bool install_cia(Job *j, JobStep *st, const char *path, bool replace_title, Handle *pending) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(j->error, sizeof j->error, "%s", strerror(errno));
        return false;
    }
    if (fseek(f, 0, SEEK_END)) { fclose(f); return false; }
    long total = ftell(f);
    if (total <= 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return false; }
    j->phase = PHASE_WRITE;
    Handle h;
    Result r = replace_title ? AM_StartCiaInstallOverwrite(&h, MEDIATYPE_SD)
                             : AM_StartCiaInstall(MEDIATYPE_SD, &h);
    if (replace_title && R_FAILED(r))
        r = AM_StartCiaInstall(MEDIATYPE_SD, &h);
    if (R_FAILED(r)) {
        fclose(f);
        snprintf(j->error, sizeof j->error, "AM 0x%08lX", r);
        return false;
    }
    static u8 buf[256 * 1024];
    u64 off = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        u32 written = 0;
        r = FSFILE_Write(h, &written, off, buf, n, 0);
        if (R_FAILED(r) || j->cancel || written != n) {
            if (written != n)
                r = -1;
            break;
        }
        off += n;
        st->progress = (float)off / total;
    }
    if (ferror(f) || off != (u64)total)
        r = -1;
    fclose(f);
    if (R_FAILED(r) || j->cancel) {
        AM_CancelCIAInstall(h);
        if (!j->cancel)
            snprintf(j->error, sizeof j->error, "CIA 0x%08lX", r);
        return false;
    }
    // For an archive install keep AM cancellable until the same publication
    // boundary as a streamed CIA. Only a recovery install finishes immediately.
    if (pending) {
        *pending = h;
        return true;
    }
    j->phase = PHASE_FINISH;
    r = AM_FinishCiaInstall(h);
    if (R_FAILED(r)) {
        AM_CancelCIAInstall(h);
        snprintf(j->error, sizeof j->error, "CIA 0x%08lX", r);
        return false;
    }
    return true;
}

// Query AM before touching a title. An update needs a retained original CIA;
// arbitrary installed titles cannot be reconstructed from their metadata.
static bool cia_info(const char *path, AM_TitleInfo *info) {
    Handle file;
    if (R_FAILED(FSUSER_OpenFileDirectly(&file, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""),
                 fsMakePath(PATH_ASCII, path + 5), FS_OPEN_READ, 0))) return false;
    Result r = AM_GetCiaFileInfo(MEDIATYPE_SD, info, file);
    FSFILE_Close(file);
    return R_SUCCEEDED(r);
}

// Copies into this job's staged file `e`, recording the digest of the bytes written.
static bool copy_file(const char *source, TxFile *e) {
    e->digest[0] = 0;
    FILE *in = fopen(source, "rb");
    if (!in) return false;
    FILE *out = fopen(e->stage, "wb");
    if (!out) { fclose(in); return false; }
    static u8 buf[256 * 1024];
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts_ret(&c, 0);
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof buf, in))) {
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
        mbedtls_sha256_update_ret(&c, buf, n);
    }
    u8 digest[32];
    mbedtls_sha256_finish_ret(&c, digest);
    mbedtls_sha256_free(&c);
    if (ferror(in)) ok = false;
    if (fclose(in)) ok = false;
    if (!durable_close(out)) ok = false;
    if (ok) for (int i = 0; i < 32; i++) sprintf(e->digest + i * 2, "%02x", digest[i]);
    return ok;
}

// Modified personal data stays beside its replacement, outside the uninstall inventory.
static bool preserve_personal(Job *j, const char *path, const char *digest) {
    if (!*digest) return true;
    for (unsigned i=1; i<=1000; ++i) {
        char backup[PATH_CAP]; struct stat info;
        if (!checked(backup,sizeof backup,"%s.forge-backup-%u",path,i)) break;
        if (!stat(backup,&info) || tx_find(backup)) continue;
        if (errno!=ENOENT) break;
        TxFile *e=tx_file(j,backup);
        if (!e || !copy_file(path,e)) break;
        e->personal=true;
        char saved[65]; JobStep step={0};
        if (sha256_file(e->stage,saved,&step,&j->cancel) && !strcmp(saved,digest)) return true;
        break;
    }
    return fail(j,"Cannot preserve existing game data");
}

static bool title_present(u64 id, bool *present) {
    *present = false;
    u32 count = 0, got = 0;
    if (R_FAILED(AM_GetTitleCount(MEDIATYPE_SD, &count)) || count > 8192) return false;
    u64 *titles = calloc(count ? count : 1, sizeof *titles);
    if (!titles) return false;
    Result r = count ? AM_GetTitleList(&got, MEDIATYPE_SD, count, titles) : 0;
    if (R_SUCCEEDED(r) && got == count)
        for (u32 i = 0; i < got; ++i) if (titles[i] == id) *present = true;
    free(titles);
    return R_SUCCEEDED(r) && got == count;
}

static void tx_abandon(void) {
    // Preserve all on-disk recovery evidence while releasing the in-memory plan.
    tx_free_blocks(); json_decref(tx.dirs); memset(&tx, 0, sizeof tx);
}

static bool title_known(Job *j, u64 id) {
    for (int i = 0; i < j->nknown && i < 8; i++)
        if (j->known_titles[i] == id) return true;
    return false;
}

// A title version alone cannot distinguish two builds of the same homebrew release.
static bool same_recorded_cia(json_t *record, const char *cache, const char *candidate, volatile bool *cancel) {
    const char *expected = json_string_value(json_object_get(json_object_get(record, "hashes"), cache));
    if (!expected || strlen(expected) != 64) return false;
    JobStep step = {0};
    char hash[65];
    return sha256_file(candidate, hash, &step, cancel) && !strcasecmp(hash, expected) &&
           sha256_file(cache, hash, &step, cancel) && !strcasecmp(hash, expected);
}

static bool tx_mark(const char *path);
static u64 record_title(json_t *record);
static const char *str(json_t *o, const char *k);

// The release names the title its CIA must install (my ports and catalog CIAs).
static bool cia_bound_ok(Job *j, u64 title) {
    const char *bound=json_string_value(json_object_get(j->release,"forgeTitleId"));
    json_t *cia_asset=app_asset(j->app,j->release,"cia");
    if (!bound && !json_object_get(cia_asset,"o3ds") &&
        cia_asset==json_object_get(json_object_get(j->release,"assets"),"cia"))
        bound=json_string_value(json_object_get(j->release,"ciaTitle"));
    return !bound || strtoull(bound,NULL,16)==title;
}

// Before AM sees the title: only an application, the one the release names, and never
// another app's title that happens to share its ID.
static bool cia_title_ok(Job *j, u64 title, u16 version) {
    if ((title >> 32) != 0x00040000) return fail(j, "Invalid CIA or unsupported non-application title");
    if (!cia_bound_ok(j, title)) return fail(j, "CIA title does not match its release");
    if (!title_present(title, &tx.had_title)) return fail(j, "Cannot inspect installed titles");
    if (tx.had_title && !title_known(j, title))
        return fail(j, "Another installed title uses this CIA's title ID; it was not replaced");
    tx.title_id = title;
    tx.new_version = version;
    AM_TitleInfo current;
    if (tx.had_title && R_SUCCEEDED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &tx.title_id, &current))) tx.old_version = current.version;
    // An update has no package to go back to: once AM commits, it is completed. A first
    // installation can still be undone by deleting the new title.
    tx.no_restore = tx.had_title;
    return true;
}

// The same CIA (same SHA-256) is installed and still on the console: nothing to download.
static bool cia_already_installed(Job *j, const char *want, u64 *out) {
    if (!want || strlen(want) != 64) return false;
    const char *t = str(j->release, "ciaTitle");
    u64 title = t && strlen(t) == 16 ? strtoull(t, NULL, 16) : record_title(j->record);
    if (!title) return false;
    json_t *hashes = json_object_get(j->record, "hashes");
    char key[PATH_CAP];
    snprintf(key, sizeof key, "title:%016llx", (unsigned long long)title);
    const char *got = json_string_value(json_object_get(hashes, key));
    if (!got) {  // records before 1.4.2 hashed the retained package instead
        snprintf(key, sizeof key, DATA_DIR "/cia-cache/%016llx.cia", (unsigned long long)title);
        got = json_string_value(json_object_get(hashes, key));
    }
    bool present;
    if (!got || strcasecmp(got, want) || !title_present(title, &present) || !present) return false;
    // FBI may have replaced or downgraded this title since the SD record
    // was written. A matching old receipt alone cannot prove the current version.
    json_t *version = json_object_get(j->release, "ciaVersion");
    json_t *cia = json_object_get(json_object_get(j->release, "assets"), "cia");
    if (json_is_integer(version) && app_asset(j->app, j->release, "cia") == cia) {
        AM_TitleInfo info;
        if (R_FAILED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &title, &info)) ||
            info.titleID != title || info.version != json_integer_value(version)) return false;
    }
    *out = title;
    return true;
}

// ---- CIA straight into the 3DS installer, as FBI's "Install from URL" does --------------------
// No temporary file and no second pass: each block goes to AM as it arrives, so the download
// and the installation are the same bytes and the same progress. AM checks the content
// hashes when the installation finishes; the catalog's SHA-256, computed on the way, is
// compared before that, so a wrong download never replaces the installed title.
#define CIA_BLOCK (256 * 1024)
struct CiaSink {
    Job *j;
    Handle am;
    bool open;
    u64 off;
    size_t len;
    u8 *buf;
};

static u32 le32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

// FBI's cia_get_title_id + tmd_get_title_id: the TMD follows the header, certificates and
// ticket (each 64-byte aligned); title ID at +0x4C and version at +0x9C after its signature.
static bool cia_head(const u8 *b, size_t n, u64 *title, u16 *version) {
    static const u32 sig[6] = {0x240, 0x140, 0x80, 0x240, 0x140, 0x80};
    if (n < 0x20) return false;
    u64 tmd = (((u64)le32(b) + 0x3f) & ~0x3fULL) + (((u64)le32(b + 8) + 0x3f) & ~0x3fULL) +
              (((u64)le32(b + 12) + 0x3f) & ~0x3fULL);
    if (tmd + 4 > n || b[tmd + 3] >= 6) return false;
    u64 at = tmd + sig[b[tmd + 3]];
    if (at + 0x9e > n) return false;
    u64 id = 0;
    for (int i = 0; i < 8; i++) id = id << 8 | b[at + 0x4c + i];
    *title = id;
    *version = (u16)(b[at + 0x9c] << 8 | b[at + 0x9d]);
    return true;
}

static bool cia_sink_open(struct CiaSink *k) {
    Job *j = k->j;
    u64 title = 0;
    u16 version = 0;
    bool parsed = cia_head(k->buf, k->len, &title, &version);
#ifdef FORGE_INSTALL_HOST_TEST
    if (!parsed && k->len >= 4 && !memcmp(k->buf, "CIA:", 4)) { host_cia_parse((const char *)k->buf, k->len, &title, &version); parsed = true; }
#endif
    if (!parsed) return fail(j, "Invalid CIA or unsupported non-application title");
    if (!cia_title_ok(j, title, version)) return false;
    Result r = tx.had_title ? AM_StartCiaInstallOverwrite(&k->am, MEDIATYPE_SD) : AM_StartCiaInstall(MEDIATYPE_SD, &k->am);
    if (tx.had_title && R_FAILED(r)) r = AM_StartCiaInstall(MEDIATYPE_SD, &k->am);
    if (R_FAILED(r)) return fail(j, "AM 0x%08lX", r);
    k->open = true;
    return true;
}

static bool cia_sink_flush(struct CiaSink *k) {
    if (!k->len) return true;
    if (!k->open && !cia_sink_open(k)) return false;
    u32 written = 0;
    Result r = FSFILE_Write(k->am, &written, k->off, k->buf, k->len, 0);
    if (R_FAILED(r) || written != k->len) return fail(k->j, "CIA 0x%08lX", R_FAILED(r) ? r : -1);
    k->off += k->len;
    k->len = 0;
    return true;
}

static bool cia_sink_write(struct CiaSink *k, const u8 *data, size_t len) {
    while (len) {
        size_t take = CIA_BLOCK - k->len < len ? CIA_BLOCK - k->len : len;
        memcpy(k->buf + k->len, data, take);
        k->len += take; data += take; len -= take;
        if (k->len == CIA_BLOCK && !cia_sink_flush(k)) return false;
    }
    return true;
}

static bool stream_cia(Job *j, JobStep *st, const char *url, const char *path, u64 expected, const char *want) {
    if (tx.cia_stream_pending) return fail(j, "Multiple CIA installs need separate transactions");
    static u8 block[CIA_BLOCK];
    static mbedtls_sha256_context sha;
    struct CiaSink k = {.j = j, .buf = block};
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts_ret(&sha, 0);
    Dl d = {.job = j, .step = st, .base = j->done_bytes, .expected = expected, .sha = &sha, .resumable = want && strlen(want) == 64, .cia = &k};
    j->streaming = true;
    CURLcode r = fetch_fast(url, &d, j->error, sizeof j->error);
    bool ok = r == CURLE_OK && !j->cancel && d.written && (!expected || d.written == expected);
    if (r == CURLE_OK && !ok && !j->cancel && !j->error[0]) fail(j, "Incomplete download or unexpected size");
    if (ok) ok = cia_sink_flush(&k) && k.open;
    u8 digest[32];
    char hex[65];
    mbedtls_sha256_finish_ret(&sha, digest);
    mbedtls_sha256_free(&sha);
    for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", digest[i]);
    if (ok && want && *want && strcasecmp(hex, want)) ok = fail(j, "Downloaded file failed SHA-256 verification");
    j->streaming = false;
    if (!ok) {
        if (k.open) AM_CancelCIAInstall(k.am);
        return false;
    }
    // AM has the verified bytes, but publishing the title must wait for its game files.
    tx.cia_stream_handle = k.am;
    tx.cia_stream_pending = true;
    j->done_bytes = d.base + d.written;
    snprintf(tx.cia_streamed, sizeof tx.cia_streamed, "%s", path);
    memcpy(tx.cia_digest, hex, 65);
    return true;
}

static bool finish_streamed_cia(Job *j) {
    if (!tx.cia_stream_pending) return true;
    if (j->cancel) return false;
    if (!tx_mark(TX_CIA_STARTED)) return fail(j, "Cannot record CIA installation");
    j->no_cancel = true;
    Result result = AM_FinishCiaInstall(tx.cia_stream_handle);
    if (R_FAILED(result)) return fail(j, "CIA 0x%08lX", result);
    tx.cia_stream_pending = false;
    tx.cia_attempted = true;
    j->cancel = false;
    tx_mark(TX_CIA_FINISHED);
    return true;
}

// The catalog path the plan's installCia step reads.
static bool cia_target(Job *j, const char *path) {
    char file[PATH_CAP];
    for (int i = 0; i < j->nsteps; i++) {
        json_t *s = j->steps[i].raw;
        if (str(s, "type") && !strcmp(str(s, "type"), "installCia") &&
            sd_path(file, sizeof file, str(s, "file")) && !strcmp(file, path)) return true;
    }
    return false;
}

static bool cia_restore(Job *j) {
    if (!tx.cia_attempted) return true;
    if (!tx.had_title) {
        bool present;
        if (!title_present(tx.title_id, &present)) return false;
        return !present || R_SUCCEEDED(AM_DeleteUserTitle(MEDIATYPE_SD, tx.title_id));
    }
    TxFile *cache = tx_find(tx.cia_cache);
    if (!cache || !cache->had_old) return false;
    Job restore = {0};
    JobStep step = {0};
    bool ok = install_cia(&restore, &step, cache->backup, true, NULL);
    if (!ok) fail(j, "CIA restore failed; original package retained in " TX_DIR);
    return ok;
}

static bool title_state(u64 id, bool *present, u16 *version) {
    *version = 0;
    if (!title_present(id, present)) return false;
    AM_TitleInfo info;
    if (*present) {
        if (R_FAILED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &id, &info))) return false;
        *version = info.version;
    }
    return true;
}

static bool tx_mark(const char *path) {
    FILE *f = fopen(path, "wb");
    return f && durable_close(f);
}

// ---- recovery of an interrupted installation ----------------------------------------------
static bool exists(const char *p) {
    struct stat st;
    return !stat(p, &st);
}

// Only names this installer gives its files: TX_DIR/NNNN.new or NNNN.old.
static bool tx_own_file(const char *p, const char *suffix) {
    size_t n = strlen(TX_DIR "/");
    if (!p || strncmp(p, TX_DIR "/", n) || strlen(p) != n + 8) return false;
    for (int i = 0; i < 4; i++)
        if (p[n + i] < '0' || p[n + i] > '9') return false;
    return !strcmp(p + n + 4, suffix);
}

// A live path an installation may change (the rule tx_file applies).
static bool tx_live_path(const char *p) {
    size_t n = strlen(DATA_DIR "/");
    if (!safe_path(p) || !strcmp(p, "sdmc:/")) return false;
    return strncmp(p, DATA_DIR "/", n) || !strncmp(p + n, "tmp/", 4) || !strncmp(p + n, "cia-cache/", 10);
}

typedef struct {
    const char *path, *stage, *backup;
    bool publish, remove;
} TxEntry;

// The inventory lives on the SD: act on it only when every entry has the shape we write.
static bool tx_entry(json_t *v, bool legacy, TxEntry *e) {
    e->path = json_string_value(json_object_get(v, "path"));
    e->stage = json_string_value(json_object_get(v, "stage"));
    e->backup = json_string_value(json_object_get(v, "backup"));
    if (!tx_live_path(e->path) || !tx_own_file(e->stage, ".new") || !tx_own_file(e->backup, ".old")) return false;
    if (legacy) {  // version 1.0: deleted intermediates and %TMP% were never published
        e->publish = !json_is_true(json_object_get(v, "deleted")) && strncmp(e->path, DATA_DIR "/tmp/", strlen(DATA_DIR "/tmp/"));
        e->remove = false;
    } else {
        e->publish = json_is_true(json_object_get(v, "publish"));
        e->remove = json_is_true(json_object_get(v, "remove"));
    }
    return true;
}

// Some saved record already holds this exact file (its SHA-256 matches).
static bool saved_describes(json_t *saved, const char *path) {
    char hash[65];
    volatile bool never = false;
    JobStep step = {0};
    bool hashed = false;
    const char *id;
    json_t *record;
    json_object_foreach(saved, id, record) {
        const char *want = json_string_value(json_object_get(json_object_get(record, "hashes"), path));
        if (!want || strlen(want) != 64) continue;
        if (!hashed && !(hashed = sha256_file(path, hash, &step, &never))) return false;
        if (!strcasecmp(hash, want)) return true;
    }
    return false;
}

// Puts the previous bytes back. A published entry's staged file existed when the inventory
// was written, so a missing one was moved to its live path: that file is the new version.
// Like tx_finish, it moves the new file back to its staged name first and deletes nothing:
// a cut during recovery leaves a state the next recovery reads the same way.
static bool tx_undo(const TxEntry *e, bool legacy, json_t *saved) {
    bool backup = exists(e->backup);
    // 1.0 inventories have no commit id: a record already describing the live file means that
    // installation was committed and only its cleanup was cut short.
    if (legacy && backup && exists(e->path) && saved_describes(saved, e->path))
        return !remove(e->backup) || errno == ENOENT;
    // 1.0 inventories cannot tell a new file from an untouched one: only a path with a backup
    // certainly changed. Anything else is left exactly as it is.
    bool replaced = legacy ? backup : e->publish && !exists(e->stage);
    if (replaced && exists(e->path) && rename(e->path, e->stage)) return false;
    return !backup || !rename(e->backup, e->path);
}

// Removes the folders this installation created, deepest first, when they are empty again.
static void tx_drop_created_dirs(void) {
    FILE *f = fopen(TX_DIRS, "rb");
    if (!f) return;
    enum { MAX_DIRS = 64 };
    char (*lines)[PATH_CAP] = malloc(MAX_DIRS * sizeof *lines);  // the worker's stack is small
    int count = 0;
    while (lines && count < MAX_DIRS && fgets(lines[count], PATH_CAP, f)) {
        lines[count][strcspn(lines[count], "\r\n")] = 0;
        if (safe_path(lines[count]) && strcmp(lines[count], "sdmc:/") && strcmp(lines[count], "sdmc:/3ds") &&
            strcmp(lines[count], DATA_DIR))
            count++;
    }
    fclose(f);
    while (count--) rmdir(lines[count]);  // never recursive: a folder with anything in it stays
    free(lines);
}

// Removes the staging folder's own files (staged, backups, inventory, markers) and the
// folder. After a completion the inventory goes last, so a cut never strands a backup without
// it; after an undo it goes first, so the staged new files never look published. The CIA
// markers are part of the decision and always outlive the inventory.
static int tx_clear_rank(const char *name, bool inventory_first) {
    bool inventory = !strcmp(name, "recovery.json");
    bool marker = !strcmp(name, "cia-started") || !strcmp(name, "cia-finished") || !strcmp(name, "data-finished");
    if (inventory_first) return inventory ? 0 : 1;
    return inventory ? 1 : marker ? 2 : 0;
}

static bool tx_clear(bool inventory_first) {
    DIR *d = opendir(TX_DIR);
    if (!d) return errno == ENOENT;
    char (*names)[64] = NULL;
    int count = 0, cap = 0;
    bool ok = true;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (strlen(e->d_name) >= 64) { ok = false; continue; }
        if (count == cap) {
            int grown = cap ? cap * 2 : 32;
            void *more = grown <= 4 * TX_LIMIT + 64 ? realloc(names, grown * sizeof *names) : NULL;
            if (!more) { ok = false; break; }
            names = more;
            cap = grown;
        }
        strcpy(names[count++], e->d_name);
    }
    closedir(d);
    char path[PATH_CAP];
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < count; i++) {
            if (tx_clear_rank(names[i], inventory_first) != pass) continue;
            snprintf(path, sizeof path, TX_DIR "/%s", names[i]);
            if (remove(path) && errno != ENOENT) ok = false;
        }
    free(names);
    if (ok && rmdir(TX_DIR) && errno != ENOENT) ok = false;
    return ok;
}

static bool tx_has_backup(void) {
    DIR *d = opendir(TX_DIR);
    if (!d) return false;
    bool found = false;
    struct dirent *e;
    while (!found && (e = readdir(d))) {
        size_t n = strlen(e->d_name);
        found = n > 4 && !strcmp(e->d_name + n - 4, ".old");
    }
    closedir(d);
    return found;
}

static void remove_dirs(json_t *dirs);

// Decides from the SD alone. The installed record is the commit point: an installation is
// complete once its record carries the inventory's transaction id, an uninstallation once
// its record is gone. Anything earlier is undone, so the previous version stays.
static bool tx_settle(json_t *journal, bool *completed) {
    bool legacy = json_is_array(journal);
    json_t *list = legacy ? journal : json_object_get(journal, "files");
    if (!json_is_array(list) || (!legacy && json_integer_value(json_object_get(journal, "format")) != 2)) return false;
    size_t count = json_array_size(list);
    TxEntry *entries = calloc(count ? count : 1, sizeof *entries);
    if (!entries) return false;
    for (size_t i = 0; i < count; i++)
        if (!tx_entry(json_array_get(list, i), legacy, &entries[i])) { free(entries); return false; }
    json_t *saved = installed_saved();
    bool forward = false, drop_title = false, reinstall = false, ok = true;
    u64 title = 0;
    if (!legacy) {
        const char *kind = json_string_value(json_object_get(journal, "kind"));
        const char *app = json_string_value(json_object_get(journal, "app"));
        const char *id = json_string_value(json_object_get(journal, "transaction"));
        const char *hex = json_string_value(json_object_get(journal, "title"));
        bool uninstall = kind && !strcmp(kind, "uninstall");
        json_t *record = app && *app ? json_object_get(saved, app) : NULL;
        const char *committed_id = json_string_value(json_object_get(record, "transaction"));
        // An unreadable record never counts as committed: then nothing is deleted.
        forward = saved && app && *app && (uninstall ? !record : id && *id && committed_id && !strcmp(committed_id, id));
        if (kind && !strcmp(kind, "repair") && !hex) forward = exists(TX_REPAIRED);
        char *end = NULL;
        title = hex && strlen(hex) == 16 ? strtoull(hex, &end, 16) : 0;
        if (title && (*end || (title >> 32) != 0x00040000)) title = 0;
        if (!forward && title) {
            bool present, had = json_is_true(json_object_get(journal, "hadTitle"));
            bool restore = json_is_true(json_object_get(journal, "restore"));
            bool started = exists(TX_CIA_STARTED), finished = exists(TX_CIA_FINISHED);
            u16 version, before = (u16)json_integer_value(json_object_get(journal, "oldVersion"));
            u16 after = (u16)json_integer_value(json_object_get(journal, "newVersion"));
            if (!title_state(title, &present, &version)) { json_decref(saved); free(entries); return false; }
            bool touched = started || finished;
            if (uninstall) reinstall = had && !present;  // deleted: put it back from its restored package
            else if (!had) drop_title = touched && present && version == after;
            else if (restore) reinstall = touched && !(present && version == before && before != after);
            // No package to go back to: once AM committed, complete the update instead.
            else forward = finished || (started && present && version == after && after != before);
        }
    }
    if (forward) {
        // Older installs could commit the CIA before placing its data. Finish moving
        // any files still staged before clearing the recovery inventory.
        for (size_t i = 0; i < count && ok; i++) {
            TxEntry *e = &entries[i];
            if (!e->publish || !exists(e->stage)) continue;
            if (!mkdirs(e->path, true)) { ok = false; break; }
            if (exists(e->path) && (exists(e->backup) ? remove(e->path) : rename(e->path, e->backup))) ok = false;
            else if (rename(e->stage, e->path)) ok = false;
        }
        for (size_t i = count; ok && i-- > 0;) {
            if (remove(entries[i].backup) && errno != ENOENT) ok = false;
            if (remove(entries[i].stage) && errno != ENOENT) ok = false;
        }
        if (ok) remove_dirs(json_object_get(journal, "dirs"));
    } else {
        for (size_t i = count; i-- > 0;)
            if (!tx_undo(&entries[i], legacy, saved)) ok = false;
        if (ok) tx_drop_created_dirs();
        if (ok && drop_title) AM_DeleteUserTitle(MEDIATYPE_SD, title);
        if (ok && reinstall) {
            char package[PATH_CAP];
            snprintf(package, sizeof package, DATA_DIR "/cia-cache/%016llx.cia", (unsigned long long)title);
            // Earlier versions could enter AM for an identical package. After undo, the
            // cache holds the previous CIA and the staged file holds its replacement.
            const char *app = json_string_value(json_object_get(journal, "app"));
            json_t *record = json_object_get(saved, app);
            bool present; u16 version;
            if (title_state(title, &present, &version) && present && version == json_integer_value(json_object_get(journal, "oldVersion"))) {
                for (size_t i = 0; i < count && reinstall; i++) {
                    volatile bool cancel = false;
                    if (entries[i].publish && !strcmp(entries[i].path, package))
                        reinstall = !same_recorded_cia(record, package, entries[i].stage, &cancel);
                }
            }
            if (reinstall) {
                Job restore = {0};
                JobStep step = {0};
                LightLock_Lock(&lock);
                restoring = &restore;
                if (quit) restore.cancel = true;
                LightLock_Unlock(&lock);
                ok = install_cia(&restore, &step, package, true, NULL);
                LightLock_Lock(&lock);
                restoring = NULL;
                LightLock_Unlock(&lock);
                if (!ok) printf("Recovery: CIA restore failed: %s\n", restore.error);
            }
        }
    }
    json_decref(saved);
    free(entries);
    *completed = forward;
    return ok;
}

static void tx_recover(void) {
    struct stat st;
    if (stat(TX_DIR, &st)) return;
    bool ok = S_ISDIR(st.st_mode), completed = false;
    // Each start that begins settling counts. One that never ends (the console was switched
    // off or reset while a CIA was being restored) must not hold every later start's queue:
    // after TX_RECOVER_TRIES the transaction is set aside like one that cannot be settled.
    if (ok) {
        int tries = 0;
        FILE *f = fopen(TX_TRIES, "r");
        if (f) { if (fscanf(f, "%d", &tries) != 1) tries = 0; fclose(f); }
        if (tries >= TX_RECOVER_TRIES) ok = false;
        else if ((f = fopen(TX_TRIES, "w"))) { fprintf(f, "%d\n", tries + 1); durable_close(f); }
    }
    if (ok) {
        json_t *journal = json_load_file(TX_JOURNAL, JSON_REJECT_DUPLICATES, NULL);
        // Without a readable inventory nothing was published (it is durable before the first
        // live change); backups would contradict that, so then nothing is guessed.
        if (journal) ok = tx_settle(journal, &completed);
        else if ((ok = !tx_has_backup())) tx_drop_created_dirs();
        json_decref(journal);
        if (ok) ok = tx_clear(!completed);
    }
    if (ok) return;  // silent: the next installation simply starts fresh
    if (quit) return;  // the store is closing: the next start settles it
    // Keep what could not be settled for inspection, out of the next installation's way.
    char kept[96];
    for (int n = 1; n < 100; n++) {
        snprintf(kept, sizeof kept, TX_KEPT "%d", n);
        if (exists(kept)) continue;
        if (rename(TX_DIR, kept)) kept[0] = 0;
        break;
    }
    printf("Recovery: an interrupted installation could not be settled; kept as %s\n", kept[0] ? kept : "(not moved)");
}

// ---- archives ----------------------------------------------------------------------------------
/** Tiny matcher for the catalog's input patterns: ^ anchor, .* wildcard, \. escapes. */
static bool match_here(const char *re, const char *s) {
    if (!*re || *re == '$')
        return !*re || !*s;
    if (re[0] == '.' && re[1] == '*') {
        for (const char *t = s;; t++) {
            if (match_here(re + 2, t))
                return true;
            if (!*t)
                return false;
        }
    }
    if (re[0] == '\\' && re[1] == 'd' && re[2] == '+') {
        while (*s >= '0' && *s <= '9') if (match_here(re + 3, ++s)) return true;
        return false;
    }
    char want = re[0];
    int adv = 1;
    if (want == '\\' && re[1]) {
        want = re[1];
        adv = 2;
    }
    if (*s && (want == '.' && adv == 1 ? true : *s == want))
        return match_here(re + adv, s + 1);
    return false;
}

static bool pattern_match(const char *re, const char *s) {
    if (!re || !*re)
        return true;
    if (*re == '^')
        return match_here(re + 1, s);
    for (; *s; s++)
        if (match_here(re, s))
            return true;
    return false;
}

static bool extract(Job *j, JobStep *st, const char *archive_path, const char *input, const char *out, bool personal) {
    if (!archive_path || !safe_path(out)) return fail(j, "Invalid archive path");
    struct archive *a = archive_read_new();
    if (!a) return fail(j, "%s", T("install.outOfRam"));
    archive_read_support_format_all(a);
    archive_read_support_filter_all(a);
    bool ok = archive_read_open_filename(a, archive_path, 64 * 1024) == ARCHIVE_OK;
    if (!ok) { fail(j, "Cannot open archive"); archive_read_free(a); return false; }
    bool to_dir = out[strlen(out) - 1] == '/';
    // Universal-DB also names folder outputs without a trailing slash.
    const char *prefix = input && input[0] == '^' ? input + 1 : input;
    size_t prefix_len = prefix && !strpbrk(prefix, "\\.*+?[]()$|") ? strlen(prefix) : 0;
    struct archive_entry *e;
    static char buf[128 * 1024];
    int files = 0, header = ARCHIVE_EOF;
    struct stat ast;
    if (stat(archive_path, &ast)) ok = false;
    while (ok && !j->cancel && (header = archive_read_next_header(a, &e)) == ARCHIVE_OK) {
        const char *name = archive_entry_pathname(e);
        char validated[PATH_CAP];
        if (!name || !*name || !checked(validated, sizeof validated, "sdmc:/%s", name) || !safe_path(validated) ||
            archive_entry_hardlink(e) || archive_entry_symlink(e) ||
            (archive_entry_filetype(e) != AE_IFREG && archive_entry_filetype(e) != AE_IFDIR)) {
            ok = fail(j, "Unsafe archive entry"); break;
        }
        if (archive_entry_filetype(e) == AE_IFDIR || !pattern_match(input, name)) {
            if (archive_read_data_skip(a) < ARCHIVE_OK) ok = fail(j, "Damaged archive");
            continue;
        }
        char dest[PATH_CAP];
        bool folder = !to_dir && prefix_len && !strncmp(name, prefix, prefix_len) && name[prefix_len] == '/';
        bool path_ok = to_dir ? checked(dest, sizeof dest, "%s%s", out, name) :
                       folder ? checked(dest, sizeof dest, "%s/%s", out, name + prefix_len + 1) :
                                checked(dest, sizeof dest, "%s", out);
        if (!path_ok || !safe_path(dest) || (!to_dir && !folder && files)) {
            ok = fail(j, "Archive output ambiguous or path too long"); break;
        }
        char prior[65]="";
        if (personal) {
            struct stat existing;
            if (!stat(dest,&existing)) {
                const char *want=json_string_value(json_object_get(json_object_get(st->raw,"members"),name));
                if (!S_ISREG(existing.st_mode) || (want && !sha256_file(dest,prior,st,&j->cancel))) {
                    ok=fail(j,"Cannot inspect existing personal resource");break;
                }
                if (!want || !strcasecmp(prior,want)) {
                    if(archive_read_data_skip(a)<ARCHIVE_OK){ok=false;break;}
                    files++; continue;
                }
            } else if (errno!=ENOENT) {ok=fail(j,"Cannot inspect personal resource");break;}
        }
        if(!preserve_personal(j,dest,prior)){ok=false;break;}
        la_int64_t size = archive_entry_size(e);
        // SD space for the unpacked files was counted before the job downloaded anything.
        if (size < 0 || (u64)size > FILE_LIMIT) {
            ok = fail(j, "Archive entry too large"); break;
        }
        TxFile *entry = tx_file(j, dest);
        if (!entry) { ok = false; break; }
        entry->deleted = false;
        entry->personal = personal;
        strcpy(entry->replace_hash,prior);
        entry->digest[0] = 0;
        FILE *f = fopen(entry->stage, "wb");
        if (!f) { ok = fail(j, "Cannot stage archive entry"); break; }
        la_ssize_t n = 0;
        u64 written = 0;
        mbedtls_sha256_context c;
        mbedtls_sha256_init(&c);
        mbedtls_sha256_starts_ret(&c, 0);
        while (!j->cancel && (n = archive_read_data(a, buf, sizeof buf)) > 0) {
            if ((u64)n > (u64)size - written || fwrite(buf, 1, (size_t)n, f) != (size_t)n) { ok = false; break; }
            mbedtls_sha256_update_ret(&c, (const u8 *)buf, (size_t)n);
            written += n;
        }
        u8 digest[32];
        mbedtls_sha256_finish_ret(&c, digest);
        mbedtls_sha256_free(&c);
        // Always close even when archive_read_data failed.
        bool closed = durable_close(f);
        if (n < 0 || !closed || written != (u64)size || j->cancel) ok = false;
        if (!ok) { fail(j, "Archive/SD write interrupted"); break; }
        for (int i = 0; i < 32; i++) sprintf(entry->digest + i * 2, "%02x", digest[i]);
        files++;
        st->progress = ast.st_size ? fminf(1, archive_filter_bytes(a, -1) / (float)ast.st_size) : 0.5f;
    }
    if (header != ARCHIVE_EOF || j->cancel) ok = false;
    archive_read_free(a);
    if (!ok && !j->error[0]) fail(j, "Damaged or interrupted archive");
    if (ok && !files) fail(j, "No matching files in archive");
    st->extracted=files;
    return ok && files > 0;
}

// ---- job ----------------------------------------------------------------------------------------
static const char *str(json_t *o, const char *k) { return json_string_value(json_object_get(o, k)); }

static bool verify_download(Job *j,JobStep *st,const char *path,const char *expected) {
    if(!expected||!*expected)return true; // older releases use their SHA256SUMS step
    if(strlen(expected)!=64)return fail(j,"Invalid SHA-256 metadata");
    char digest[65];const char *staged=tx_read(path);
    if(!staged||!sha256_file(staged,digest,st,&j->cancel)||strcasecmp(digest,expected))return fail(j,"Downloaded file failed SHA-256 verification");
    return true;
}

// Hash on the install worker. The UI never reads game data to decide what to queue.
static bool matches_file(Job *j, JobStep *step, const char *path, const char *want) {
    char digest[65];
    return want && strlen(want)==64 && sha256_file(path,digest,step,&j->cancel) && !strcasecmp(digest,want);
}

static bool local_download(Job *j, JobStep *step, char path[PATH_CAP]) {
    json_t *s=step->raw;
    if(!sd_path(path,PATH_CAP,str(s,"output")))return false;
    if(json_is_true(json_object_get(s,"personal"))) {
        const char *dir=str(s,"unpackTo");
        if(!dir)return matches_file(j,step,path,str(s,"sha256"));
        json_t *members=json_object_get(s,"members"),*hash;
        if(!json_object_size(members))return false;
        const char *name;
        json_object_foreach(members,name,hash){
            if(!checked(path,PATH_CAP,"sdmc:%s%s",dir,name) || !safe_path(path) ||
               !matches_file(j,step,path,json_string_value(hash)))return false;
        }
        return true;
    }
    json_t *asset=str(s,"asset")?app_asset(j->app,j->release,str(s,"asset")):s;
    return matches_file(j,step,path,str(asset,"sha256"));
}

// Only skip a complete download/verify/extract/delete sequence with final SD outputs.
static int archive_sequence(Job *j,int first,char key[PATH_CAP]) {
    JobStep *step=&j->steps[first];
    const char *path=str(step->raw,"output");
    if(!step->bytes || !path || strncmp(path,"%TMP%/",6) || first+2>=j->nsteps)return -1;
    json_t *asset=str(step->raw,"asset")?app_asset(j->app,j->release,str(step->raw,"asset")):step->raw;
    const char *hash=str(asset,"sha256");
    if(!hash || strlen(hash)!=64)return -1;
    int at=first+1;
    if(!strcmp(str(j->steps[at].raw,"type"),"verifySha256")){
        const char *file=str(j->steps[at++].raw,"file");
        if(!file || strcmp(file,path))return -1;
    }
    json_t *ex=j->steps[at].raw;
    const char *file=str(ex,"file"),*out=str(ex,"output"),*input=str(ex,"input");
    if(at+1>=j->nsteps || strcmp(str(ex,"type"),"extractFile") || !file || strcmp(file,path) ||
       !out || !*out || strchr(out,'%'))return -1;
    json_t *del=j->steps[at+1].raw;
    if(strcmp(str(del,"type"),"deleteFile") || !str(del,"file") || strcmp(str(del,"file"),path))return -1;
    // Later filesystem operations may need staged outputs, even when identical live files exist.
    for(int k=at+2;k<j->nsteps;k++){
        json_t *later=j->steps[k].raw;
        const char *src=str(later,"old");
        if(!src)src=str(later,"file");
        if(src && !strncmp(src,out,strlen(out)))return -1;
    }
    return checked(key,PATH_CAP,"archive:%s:%s:%s",hash,out,input?input:"")?at:-1;
}

static bool archive_present(Job *j,JobStep *step,json_t *files) {
    if(!json_object_size(files))return false;
    const char *path;json_t *hash;
    json_object_foreach(files,path,hash)
        if(!safe_path(path) || !matches_file(j,step,path,json_string_value(hash)))return false;
    return true;
}

// ---- game files already on the SD ------------------------------------------------------------
// A personal file is never downloaded again when the SD already has it, and the player's own
// files are never moved, renamed or rewritten:
// 1. the exact bytes at its own path (SHA-256, cached by size and modification time);
// 2. a file the port reads under any name, revision or header, judged only by the catalog rules
//    that pin the contents (exact sizes or CRC-32): nothing is written at all;
// 3. the exact bytes under another name, beside it or in a usual ROM folder: copied on the SD.
// Only files of the exact size are read, at most SAME_BUDGET of them for each file.
#define SAME_DIRS 24
#define SAME_BUDGET 6
static char *local_source[INSTALL_MAX_STEPS];  // step index -> file to copy instead of downloading
static u64 local_serial;                       // the job those answers belong to
static char same_dirs[SAME_DIRS][PATH_CAP];
static int nsame;

static void local_sources_clear(void) {
    for (int i = 0; i < INSTALL_MAX_STEPS; i++) { free(local_source[i]); local_source[i] = NULL; }
    local_serial = 0;
}

static const char *step_local_source(Job *j, JobStep *st) {
    if (!local_serial || j->serial != local_serial || st < j->steps || st >= j->steps + INSTALL_MAX_STEPS) return NULL;
    return local_source[st - j->steps];
}

static bool personal_file(json_t *s) {
    const char *type = str(s, "type");
    return type && !strcmp(type, "downloadUrl") && json_is_true(json_object_get(s, "personal")) && !str(s, "unpackTo");
}

// The requirement the port reads at this file's path ("/3ds/Starwing/starfox.sfc"), or in this
// file's folder when the port takes any file there ("/3ds/StarHaven/").
static json_t *step_requirement(Job *j, const char *output) {
    size_t i; json_t *r;
    const char *slash = output ? strrchr(output, '/') : NULL;
    if (!j->app || !slash) return NULL;
    json_array_foreach(json_object_get(j->app->j, "requires"), i, r) {
        const char *p = str(r, "path");
        size_t n = p ? strlen(p) : 0;
        if (n && (!strcasecmp(p, output) || (p[n - 1] == '/' && n == (size_t)(slash - output + 1) && !strncasecmp(p, output, n))))
            return r;
    }
    return NULL;
}

static void same_dir_add(const char *rel) {
    char dir[PATH_CAP];
    size_t n = rel ? strlen(rel) : 0;
    if (!n || rel[0] != '/' || strstr(rel, "..") || strchr(rel, '*') || strchr(rel, ':') || nsame >= SAME_DIRS ||
        !checked(dir, sizeof dir, "sdmc:%s%s", rel, rel[n - 1] == '/' ? "" : "/")) return;
    for (int i = 0; i < nsame; i++) if (!strcasecmp(same_dirs[i], dir)) return;
    memcpy(same_dirs[nsame++], dir, strlen(dir) + 1);
}

// Folders directly inside one ("/roms/" -> "/roms/snes/", "/roms/n64/", ...).
static void same_dir_children(const char *rel) {
    char folder[PATH_CAP], child[PATH_CAP], full[PATH_CAP];
    if (!checked(folder, sizeof folder, "sdmc:%s", rel)) return;
    folder[strlen(folder) - 1] = 0;  // opendir wants no trailing slash
    DIR *d = opendir(folder);
    struct dirent *e;
    while (d && nsame < SAME_DIRS && (e = readdir(d))) {
        struct stat st;
        if (e->d_name[0] == '.' || !checked(child, sizeof child, "%s%s/", rel, e->d_name) ||
            !checked(full, sizeof full, "%s/%s", folder, e->d_name) || stat(full, &st) || !S_ISDIR(st.st_mode)) continue;
        same_dir_add(child);
    }
    if (d) closedir(d);
}

static bool same_bytes_in(Job *j, JobStep *st, const char *dir, const char *exact, u64 size, const char *want,
                          int *budget, char found[PATH_CAP]) {
    char folder[PATH_CAP], path[PATH_CAP];
    size_t n = strnlen(dir, sizeof folder - 1);
    memcpy(folder, dir, n);
    folder[n] = 0;
    if (n > 6 && folder[n - 1] == '/') folder[n - 1] = 0;
    DIR *d = opendir(folder);
    if (!d) return false;
    bool ok = false;
    struct dirent *e;
    while (!ok && !j->cancel && *budget > 0 && (e = readdir(d))) {
        struct stat info;
        if (e->d_name[0] == '.' || !checked(path, sizeof path, "%s%s", dir, e->d_name) || !strcasecmp(path, exact) ||
            !strncasecmp(path, DATA_DIR "/", strlen(DATA_DIR "/")) || stat(path, &info) || !S_ISREG(info.st_mode) ||
            (u64)info.st_size != size) continue;
        --*budget;
        char digest[65];
        if (sha256_file(path, digest, st, &j->cancel) && !strcasecmp(digest, want)) {
            memcpy(found, path, strlen(path) + 1);
            ok = true;
        }
    }
    closedir(d);
    st->progress = 0;
    return ok;
}

static bool same_bytes_elsewhere(Job *j, JobStep *st, json_t *req, const char *exact, char found[PATH_CAP]) {
    json_t *s = st->raw;
    const char *want = str(s, "sha256"), *out = str(s, "output");
    json_int_t size = json_integer_value(json_object_get(s, "size"));
    if (!want || strlen(want) != 64 || size <= 0 || !out) return false;
    nsame = 0;
    char folder[PATH_CAP];
    const char *slash = strrchr(out, '/');
    if (slash && (size_t)(slash - out + 1) < sizeof folder) {
        memcpy(folder, out, (size_t)(slash - out + 1));
        folder[slash - out + 1] = 0;
        same_dir_add(folder);
    }
    json_t *rule, *dir, *one;
    size_t i, k;
    json_array_foreach(json_object_get(req, "detect"), i, rule) {
        dir = json_object_get(rule, "dir");
        if (json_is_string(dir)) same_dir_add(json_string_value(dir));
        else json_array_foreach(dir, k, one) same_dir_add(json_string_value(one));
    }
    static const char *const usual[] = {"/", "/3ds/", "/roms/", "/ROMs/", "/Download/", "/Downloads/"};
    for (size_t u = 0; u < sizeof usual / sizeof *usual; u++) same_dir_add(usual[u]);
    same_dir_children("/roms/");
    int budget = SAME_BUDGET;
    for (int d = 0; d < nsame && budget > 0 && !j->cancel; d++)
        if (same_bytes_in(j, st, same_dirs[d], exact, (u64)size, want, &budget, found)) return true;
    return false;
}

// Copies the file found under another name into place; the original stays as it is.
static bool copy_found(Job *j, JobStep *st, const char *path, const char *want) {
    const char *from = step_local_source(j, st);
    TxFile *e = from && want ? tx_file(j, path) : NULL;
    if (!e) return false;
    if (copy_file(from, e) && !strcasecmp(e->digest, want)) return true;
    remove(e->stage);  // the download starts from an empty file
    return false;
}

// Universal-DB converts downloadRelease into a repository + filename pattern.
// Resolve that step once, on the job's private script, before budgeting SD space,
// comparing local copies or streaming a CIA into AM. A retry keeps this URL.
static bool bind_latest_asset(Job *j, json_t *step, json_t *release) {
    const char *match = str(step, "match");
    const char *tag = str(step,"releaseTag"), *published = str(release,"tag_name");
    if (!match || !*match || strlen(match) > 512 || json_is_true(json_object_get(release, "draft")) ||
        (tag ? (!published || strcmp(tag,published)) : json_is_true(json_object_get(release, "prerelease"))))
        return fail(j, "Invalid release metadata");
    size_t i;
    json_t *candidate, *selected = NULL;
    bool ambiguous = false;
    json_array_foreach(json_object_get(release, "assets"), i, candidate) {
        const char *name = str(candidate, "name");
        if (!name || !*name || strlen(name) > 255) continue;
        if (!strcmp(name, match)) { selected = candidate; ambiguous = false; break; }
        if (!json_is_true(json_object_get(step,"exact")) && pattern_match(match, name)) {
            if (selected) ambiguous = true;
            selected = candidate;
        }
    }
    if (ambiguous) return fail(j, "Multiple release assets match");
    if (!selected) return fail(j, "Release asset not found");
    const char *state = str(selected,"state");
    if (state && strcmp(state,"uploaded")) return fail(j,"Release asset is not ready");
    const char *source = str(selected, "browser_download_url");
    json_t *size = json_object_get(selected, "size");
    json_int_t bytes = json_integer_value(size);
    if (!source || strncmp(source, "https://github.com/", 19) || strlen(source) >= 2048 ||
        !json_is_integer(size) || bytes <= 0 || (u64)bytes > FILE_LIMIT) return fail(j, "Invalid release asset");
    // Only a converted Universal-DB size is an estimate. Curated pins remain authoritative.
    const char *origin = j->app ? str(j->app->j, "source") : NULL;
    json_int_t pinned_size = json_integer_value(json_object_get(step,"size"));
    if ((!origin || strcmp(origin,"universal")) && pinned_size && pinned_size != bytes)
        return fail(j, "Release size differs from catalog");
    const char *pin = str(step, "sha256"), *digest = str(selected, "digest");
    if (pin && (strlen(pin) != 64 || strspn(pin,"0123456789abcdefABCDEF") != 64))
        return fail(j, "Invalid catalog SHA-256");
    if (digest && *digest) {
        if (strncmp(digest,"sha256:",7) || strlen(digest+7) != 64 ||
            strspn(digest+7,"0123456789abcdefABCDEF") != 64) return fail(j,"Invalid GitHub SHA-256");
        if (pin && strcasecmp(pin, digest+7)) return fail(j,"Release SHA-256 differs from catalog");
        if (!pin && json_object_set_new(step, "sha256", json_string(digest+7))) return fail(j,"%s",T("install.outOfRam"));
    }
    if (json_object_set(step,"size",size) || json_object_set(step,"url",json_object_get(selected,"browser_download_url")))
        return fail(j,"%s",T("install.outOfRam"));
    return true;
}

static bool resolve_latest(Job *j, json_t *step) {
    const char *repo = str(step, "repo");
    char url[384];
    const char *tag = str(step,"releaseTag");
    if (!repo || !*repo || !str(step,"match") || json_object_get(step,"zipMember") ||
        json_is_true(json_object_get(step,"personal")) ||
        (tag && strcmp(tag,"continuous")) ||
        !checked(url, sizeof url, "https://api.github.com/repos/%s/releases/%s", repo,
                 tag ? "tags/continuous" : "latest"))
        return fail(j, "Missing release source");
    if (!net_ok) return fail(j, "Wi-Fi");
    Dl d = {.job = j, .mem_cap = 128 * 1024};
    d.mem = calloc(1, d.mem_cap);
    if (!d.mem) return fail(j, "%s", T("install.outOfRam"));
    CURLcode result = fetch(url, &d, j->error, sizeof j->error);
    json_t *release = result == CURLE_OK ? json_loadb(d.mem, d.mem_len, JSON_REJECT_DUPLICATES, NULL) : NULL;
    free(d.mem);
    if (result != CURLE_OK) return false;
    bool ok = release ? bind_latest_asset(j, step, release) : fail(j, "Cannot read GitHub release");
    json_decref(release);
    return ok;
}

static bool prepare_downloads(Job *j) {
    u64 wire=0,space=0;
    j->last_download=-1;
    local_sources_clear();
    local_serial=j->serial?j->serial:~0ULL;
    for(int i=0;i<j->nsteps && !j->cancel;i++){
        JobStep *step=&j->steps[i];
        if(!step->bytes)continue;
        json_t *s=step->raw,*asset=str(s,"asset")?app_asset(j->app,j->release,str(s,"asset")):s;
        const char *direct = str(s,"url");
        if (asset == s && (!direct || !*direct) && str(s,"type") && !strcmp(str(s,"type"),"downloadUrl") &&
            !resolve_latest(j,s)) return false;
        char local[PATH_CAP];
        char receipt[PATH_CAP];
        int extract_at=archive_sequence(j,i,receipt);
        if(extract_at>=0){
            json_t *files=json_object_get(json_object_get(j->record,"hashes"),receipt);
            if(archive_present(j,step,files)){
                for(int k=i;k<=extract_at;k++)j->steps[k].reuse=true;
                continue;
            }
        }
        char out[PATH_CAP];
        u64 installed_title;
        if(sd_path(out,sizeof out,str(s,"output")) && !json_is_true(json_object_get(s,"personal")) && cia_target(j,out)){
            const char *want=str(asset,"sha256");
            if((step->reuse=cia_already_installed(j,want,&installed_title))){
                tx.title_id=installed_title;tx.had_title=true;
                snprintf(tx.cia_streamed,sizeof tx.cia_streamed,"%s",out);
                snprintf(tx.cia_digest,sizeof tx.cia_digest,"%s",want);
                continue;
            }
        }else step->reuse=local_download(j,step,local);
        char exact[PATH_CAP],found[PATH_CAP];
        if(!step->reuse && personal_file(s) && !j->cancel && sd_path(exact,sizeof exact,str(s,"output"))){
            json_t *req=step_requirement(j,str(s,"output"));
            if(req && app_requirement_trusted(req,exact,found,sizeof found)){
                step->reuse=true;  // the port already reads the player's own file
                snprintf(step->result,sizeof step->result,"%s",T("install.step.found"));
            }else if(same_bytes_elsewhere(j,step,req,exact,found)){
                local_source[i]=strdup(found);
                if(local_source[i]){
                    space+=(u64)json_integer_value(json_object_get(s,"size"));
                    continue;
                }
            }
        }
        if(step->reuse && !json_is_true(json_object_get(s,"personal"))){
            char path[PATH_CAP];
            if(!sd_path(path,sizeof path,str(s,"output")))return fail(j,"Invalid download path");
            TxFile *e=tx_file(j,path);
            if(!e || !copy_file(local,e) || !verify_download(j,step,path,str(asset,"sha256")))
                return fail(j,"Cannot stage verified local file");
        }
        if(step->reuse)continue;
        j->last_download=i;
        u64 bytes=forge_wire_size(asset);
        if(!bytes)j->unknown_size=true;
        wire+=bytes;
        u64 size=(u64)json_integer_value(json_object_get(asset,"size"));
        // An archive that is unpacked holds its files and itself until it is published.
        space+=json_object_get(s,"unpackTo")?2*size:size;
    }
    j->total_bytes=wire;
    if (j->cancel) return false;
    // The only SD free-space request of the installation: nothing starts unless it all fits.
    u64 free_bytes=sd_free_bytes();
    if (free_bytes >= space + 1024 * 1024) return true;
    char need[24], left[24];
    fmt_size_install(need,sizeof need,space); fmt_size_install(left,sizeof left,free_bytes);
    tvars(j->error,sizeof j->error,T("install.noSpace"),"need",need,"free",left);
    return false;
}

static bool run_step(Job *j, JobStep *st) {
    json_t *s = st->raw;
    const char *type = str(s, "type");
    char path[PATH_CAP], path2[PATH_CAP], url[2048];
    if (!type) return fail(j, "Missing install operation");
    if (st->reuse) return true;
    if (!strcmp(type, "mkdir")) {
        if (!sd_path(path, sizeof path, str(s, "directory"))) return fail(j, "Invalid or oversized catalog path");
        return mkdirs(path, false) || fail(j, "Cannot create directory");
    }
    if (!strcmp(type, "downloadUrl")) {
        bool personal=json_is_true(json_object_get(s,"personal"));
        const char *unpack=str(s,"unpackTo");
        if(unpack && (!personal || !json_object_get(s,"zipMember") ||
            !sd_path(path2,sizeof path2,unpack) ||
            (strncmp(path2,"sdmc:/3ds/",10) ? strcmp(path2,"sdmc:/vb/")!=0 : strlen(path2)<=10) ||
            path2[strlen(path2)-1]!='/')) return fail(j,"Invalid personal archive destination");
        char prior[65]="";
        if(personal && !unpack) {
            if(!sd_path(path,sizeof path,str(s,"output")))return fail(j,"Invalid personal-resource path");
            struct stat existing;
            if(!stat(path,&existing)) {
                if(!S_ISREG(existing.st_mode))return fail(j,"Personal-resource path is not a regular file");
                const char *want=str(s,"sha256");
                if(want && !sha256_file(path,prior,st,&j->cancel))return fail(j,"Cannot check personal resource");
                if(!want || !strcasecmp(prior,want)){st->progress=1;return true;}
            } else if(errno!=ENOENT)return fail(j,"Cannot inspect personal-resource path");
        }
        const char *direct = str(s, "url");
        if (!direct || !*direct) return fail(j, "Missing release source");
        if (!checked(url, sizeof url, "%s", direct)) return fail(j, "URL too long");
        if (!sd_path(path, sizeof path, str(s, "output"))) return fail(j, "Invalid or oversized catalog path");
        if(unpack && strncmp(path,DATA_DIR "/tmp/",strlen(DATA_DIR "/tmp/")))return fail(j,"Invalid personal archive staging path");
        json_int_t size = json_integer_value(json_object_get(s, "size"));
        if (size < 0) return fail(j, "Invalid download size");
        json_t *zip = json_object_get(s,"zipMember");
        if (!personal && !zip && !unpack && cia_target(j, path))
            return stream_cia(j, st, url, path, (u64)size, str(s, "sha256"));
        ForgeZipMember member;
        if(zip&&(!str(s,"sha256")||!forge_zip_member(zip,&member)))return fail(j,"Invalid encrypted resource");
        if(!preserve_personal(j,path,prior))return false;
        if(personal && !unpack && copy_found(j,st,path,str(s,"sha256"))){
            TxFile *e=tx_find(path);
            if(!e)return fail(j,"Missing personal-resource transaction");
            e->personal=true;strcpy(e->replace_hash,prior);
            snprintf(st->result,sizeof st->result,"%s",T("install.step.found"));
            st->progress=1;
            return true;
        }
        if(!download_to_file(j, st, url, path, (u64)size, zip?&member:NULL,str(s,"sha256")))return false;
        if(!verify_download(j,st,path,str(s,"sha256")))return false;
        if(unpack){
            // A new phase: the row names it and loses the part counter, and the finished
            // download's speed and time left are no longer shown.
            char label[sizeof st->label];
            tvars(label,sizeof label,T("install.step.extract"),"name",str(s,"name")?str(s,"name"):"",NULL,NULL);
            memcpy(st->label,label,sizeof label);
            st->parts=0; st->progress=0; j->speed=0;
            pool_close();  // the 8 MB of download buffers are not needed while unpacking
            return extract(j,st,tx_read(path),NULL,path2,true);
        }
        if(personal){TxFile *e=tx_find(path);if(!e)return fail(j,"Missing personal-resource transaction");e->personal=true;strcpy(e->replace_hash,prior);}
        return true;
    }
    if (!strcmp(type, "downloadRelease")) {
        json_t *asset = app_asset(j->app, j->release, str(s, "asset"));
        if (!release_url(url, sizeof url, j, str(asset, "name"))) return fail(j, "Missing release asset or URL too long");
        if (!sd_path(path, sizeof path, str(s, "output"))) return fail(j, "Invalid or oversized catalog path");
        json_int_t size = json_integer_value(json_object_get(asset, "size"));
        if (size < 0) return fail(j, "Invalid download size");
        if (cia_target(j, path)) return stream_cia(j, st, url, path, (u64)size, str(asset, "sha256"));
        return download_to_file(j, st, url, path, (u64)size, NULL,str(asset,"sha256"))&&verify_download(j,st,path,str(asset,"sha256"));
    }
    if (!strcmp(type, "verifySha256")) {
        if (!sd_path(path, sizeof path, str(s, "file"))) return fail(j, "Invalid or oversized catalog path");
        if (!sums[0])
            load_sums(j);
        const char *name = strrchr(path, '/');
        name = name ? name + 1 : path;
        const char *alias=NULL,*alias_hash=NULL;
        // Verification must bind the digest to this download's original asset name.
        size_t si;
        json_t *step;
        json_array_foreach(j->script ? j->script : app_install_steps(j->app, j->cia), si, step) {
            if (!str(step, "type") || strcmp(str(step, "type"), "downloadRelease"))
                continue;
            if (!sd_path(path2, sizeof path2, str(step, "output"))) return fail(j, "Invalid or oversized catalog path");
            if (!strcmp(path, path2)) {
                json_t *asset=app_asset(j->app,j->release,str(step,"asset"));
                const char *asset_name=str(asset,"name");
                alias=str(asset,"sumsName");alias_hash=str(asset,"sha256");
                if (asset_name && *asset_name)
                    name = asset_name;
                break;
            }
        }
        char hex[65];
        const char *staged = tx_read(path);
        bool streamed = tx.cia_streamed[0] && !strcmp(path, tx.cia_streamed);
        if (streamed) memcpy(hex, tx.cia_digest, 65);
        else if (!staged || !sha256_file(staged, hex, st, &j->cancel)) {
            snprintf(j->error, sizeof j->error, "Cannot read file for SHA-256");
            return false;
        }
        if (!sums[0]) {
            snprintf(j->error, sizeof j->error, "SHA256SUMS unavailable; verification incomplete");
            return false;
        }
        for (const char *line = sums; *line;) {
            const char *end = strchr(line, '\n');
            if (!end)
                end = line + strlen(line);
            if (end - line > 65 && !strncasecmp(line, hex, 64) && (line[64] == ' ' || line[64] == '\t')) {
                const char *filename = line + 64;
                while (filename < end && (*filename == ' ' || *filename == '\t'))
                    filename++;
                if (*filename == '*')
                    filename++;
                const char *last = end;
                if (last > filename && last[-1] == '\r')
                    last--;
                size_t length=(size_t)(last-filename);
                if ((length==strlen(name) && !memcmp(filename,name,length)) ||
                    (alias && alias_hash && !strcasecmp(hex,alias_hash) && length==strlen(alias) && !memcmp(filename,alias,length))) {
                    snprintf(st->result, sizeof st->result, "%s", T("install.step.verified"));
                    return true;
                }
            }
            line = *end ? end + 1 : end;
        }
        snprintf(j->error, sizeof j->error, "SHA-256 ≠ %s", name);
        return false;
    }
    if (!strcmp(type, "extractFile")) {
        if (!sd_path(path, sizeof path, str(s, "file"))) return fail(j, "Invalid or oversized catalog path");
        if (!sd_path(path2, sizeof path2, str(s, "output"))) return fail(j, "Invalid or oversized catalog path");
        int before=tx.count;
        pool_close();  // no download runs while unpacking: give its buffers back first
        if(!extract(j, st, tx_read(path), str(s, "input"), path2,false))return false;
        int first=j->cur-1;
        if(first>=0 && !strcmp(str(j->steps[first].raw,"type"),"verifySha256"))first--;
        char receipt[PATH_CAP];
        if(first>=0 && archive_sequence(j,first,receipt)==j->cur && st->extracted==tx.count-before && before<tx.count){
            json_t *files=json_object();
            bool ok=files!=NULL;
            for(int k=before;ok && k<tx.count;k++){
                char hash[65];
                ok=tx_publishes(tx_at(k)) && sha256_file(tx_at(k)->stage,hash,st,&j->cancel) &&
                   !json_object_set_new(files,tx_at(k)->path,json_string(hash));
            }
            if(ok)json_object_set(j->hashes,receipt,files);
            json_decref(files);
        }
        return !j->cancel;
    }
    if (!strcmp(type, "installCia")) {
        if (!sd_path(path, sizeof path, str(s, "file"))) return fail(j, "Invalid or oversized catalog path");
        if (tx.cia_path[0]) return fail(j, "Multiple CIA installs need separate transactions");
        strcpy(tx.cia_path, path);
        tx.cia_step = st;
        char digest[65];
        if (tx.cia_streamed[0] && !strcmp(path, tx.cia_streamed)) {
            memcpy(digest, tx.cia_digest, 65);  // installed while it downloaded, or already installed
        } else {
            // A CIA that came out of an archive: installed from its extracted file.
            const char *staged = tx_read(path);
            AM_TitleInfo info;
            if (!staged || !cia_info(staged, &info)) return fail(j, "Invalid CIA or unsupported non-application title");
            if (!cia_title_ok(j, info.titleID, info.version) || !sha256_file(staged, digest, st, &j->cancel)) return false;
            if (tx.cia_stream_pending) return fail(j, "Multiple CIA installs need separate transactions");
            if (!install_cia(j, st, staged, tx.had_title, &tx.cia_stream_handle)) return false;
            tx.cia_stream_pending = true;
            j->phase = PHASE_STEPS;
        }
        char title[32];
        snprintf(title, sizeof title, "title:%016llx", (unsigned long long)tx.title_id);
        if (json_array_append_new(j->files, json_string(title)) || json_object_set_new(j->hashes, title, json_string(digest)))
            return fail(j, "%s", T("install.outOfRam"));
        return true;
    }
    if (!strcmp(type, "deleteFile")) {
        if (!sd_path(path, sizeof path, str(s, "file"))) return fail(j, "Invalid or oversized catalog path");
        TxFile *e = tx_find(path);
        // Catalog cleanup can only delete this transaction's intermediates.
        if (e) e->deleted = true;
        return true;
    }
    if (!strcmp(type, "rmdir")) {
        if (!sd_path(path, sizeof path, str(s, "directory"))) return fail(j, "Invalid or oversized catalog path");
        // Never remove pre-existing user directories. Empty created directories are
        // removed by rollback; cleanup is intentionally non-recursive.
        return true;
    }
    if (!strcmp(type, "move")) {
        if (!sd_path(path, sizeof path, str(s, "old"))) return fail(j, "Invalid or oversized catalog path");
        if (!sd_path(path2, sizeof path2, str(s, "new"))) return fail(j, "Invalid or oversized catalog path");
        TxFile *old = tx_find(path);
        if (!old || old->deleted) return fail(j, "Move source is not staged by this job");
        char source[96], digest[65];
        strcpy(source, old->stage);
        strcpy(digest, old->digest);
        TxFile *dest = tx_file(j, path2);
        if (!dest) return false;
        if (!strcasecmp(path, path2)) return true;
        if (rename(source, dest->stage)) return fail(j, "Cannot move staged file");
        tx_find(path)->deleted = true;
        dest->deleted = false;
        strcpy(dest->digest, digest);
        return true;
    }
    if (!strcmp(type, "requireFile") || !strcmp(type, "checkFile")) {
        json_t *req = NULL;
        size_t i;
        json_t *r;
        json_array_foreach(json_object_get(j->app->j, "requires"), i, r) if (str(r, "id") && str(s, "ref") && !strcmp(str(r, "id"), str(s, "ref"))) req = r;
        const char *p = str(req, "path");
        if (!p) {
            st->state = STEP_WARN;
            snprintf(st->result, sizeof st->result, "%s", LJ(json_object_get(req, "help")));
            j->warnings++;
            return true;
        }
        TxFile *personal=sd_path(path,sizeof path,p)?tx_find(path):NULL;
        if ((personal&&personal->personal&&!personal->deleted) || app_requirement_met(j->app, req)) {
            snprintf(st->result, sizeof st->result, "%s", T("install.step.found"));
        } else {
            st->state = STEP_WARN;
            tvars(st->result, sizeof st->result, T("install.step.missing"), "path", p, NULL, NULL);
            j->warnings++;
            j->missing++;
        }
        return true;
    }
    if (!strcmp(type, "dumpDsp")) {
        if (path_exists("sdmc:/3ds/dspfirm.cdc")) {
            snprintf(st->result, sizeof st->result, "%s", T("install.step.dspExists"));
        } else {
            if (!dsp_dump(st->result, sizeof st->result)) {
                st->state = STEP_WARN;
                j->warnings++;
                j->missing++;
            } else
                snprintf(st->result, sizeof st->result, "%s", T("settings.dspDone"));
        }
        return true;
    }
    snprintf(j->error, sizeof j->error, "Unsupported install step: %.80s", type);
    return false;
}

// AM committed the new title, but it is not recorded. Put the previous version back; with no
// package to restore it from, keep the verified new version complete instead.
static void tx_after_title(Job *j) {
    if (tx.no_restore) {
        tx_finish(j, true);
        fail(j, "Installed; its installed record could not be saved");
        j->state = JOB_FAILED;
        return;
    }
    bool restored = cia_restore(j);
    if (restored) restored = tx_finish(j, false);
    else tx_abandon();  // settled from the SD before the next installation
    j->state = j->cancel && restored ? JOB_CANCELLED : JOB_FAILED;
}

static bool removable_dir(const char *dir) {
    return safe_path(dir) && strcmp(dir, "sdmc:/") && strcmp(dir, "sdmc:/3ds") && strcmp(dir, DATA_DIR);
}

static void remove_dirs(json_t *dirs) {
    for (size_t i = json_array_size(dirs); i > 0; --i) {
        const char *dir = json_string_value(json_array_get(dirs, i - 1));
        if (removable_dir(dir)) rmdir(dir);  // never recursive: a folder with anything in it stays
    }
}

static void finish_record(Job *j) {
    // The JSON record belongs to the main thread. Retain backups until its
    // synchronous commit acknowledges success; shutdown can still cancel here.
    __atomic_store_n(&j->commit_pending, true, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&j->commit_ack, __ATOMIC_ACQUIRE) && !quit)
        svcSleepThread(1000000);
    bool saved = __atomic_load_n(&j->commit_ack, __ATOMIC_ACQUIRE) && j->commit_ok;
    __atomic_store_n(&j->commit_pending, false, __ATOMIC_RELEASE);
    if (!saved && tx.cia_attempted && !j->uninstall) { tx_after_title(j); return; }
    // Before the inventory goes: an interruption after this still completes the removal.
    if (saved && j->uninstall) remove_dirs(json_object_get(j->record, "dirs"));
    bool restored = saved || cia_restore(j);
    bool cleaned = restored && tx_finish(j, saved);
    if (!restored) tx_abandon();
    if (saved && !cleaned) j->warnings++;
    j->progress = saved ? 1 : j->progress;
    j->state = saved ? JOB_DONE : (j->cancel && cleaned ? JOB_CANCELLED : JOB_FAILED);
}

static bool hash_published(Job *j) {
    JobStep step = {0};
    for (int i = 0; i < tx.count; ++i) {
        TxFile *e = tx_at(i);
        if (!e->published) continue;
        if (e->personal) { hash_cache_put(e->path, e->digest); continue; }
        char hash[65];
        if (!sha256_file(e->path, hash, &step, &j->cancel) ||
            json_object_set_new(j->hashes, e->path, json_string(hash)))
            return fail(j, "Cannot record installed file integrity");
        hash_cache_put(e->path, hash);
    }
    return true;
}

static u64 record_title(json_t *record) {
    size_t i; json_t *v;
    json_array_foreach(json_object_get(record, "files"), i, v) {
        const char *p = json_string_value(v);
        if (!p || strncmp(p, "title:", 6) || strlen(p) != 22) continue;
        char *end; u64 id = strtoull(p + 6, &end, 16);
        if (!*end && (id >> 32) == 0x00040000) return id;
    }
    return 0;
}

// The record belongs to the main thread: it saves it (or forgets it) and acknowledges.
static bool commit_record(Job *j) {
    __atomic_store_n(&j->commit_pending, true, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&j->commit_ack, __ATOMIC_ACQUIRE) && !quit)
        svcSleepThread(1000000);
    bool saved = __atomic_load_n(&j->commit_ack, __ATOMIC_ACQUIRE) && j->commit_ok;
    __atomic_store_n(&j->commit_pending, false, __ATOMIC_RELEASE);
    return saved;
}

// A port's own file or folder: never the SD root, /3ds itself or the store's folder.
static bool purgeable(const char *p) {
    if (!safe_path(p) || strstr(p, "/..") || !strncasecmp(p, DATA_DIR, strlen(DATA_DIR))) return false;
    const char *rest = p + 6;  // after "sdmc:/"
    const char *slash = strchr(rest, '/');
    return slash && slash[1] && slash[1] != '/';  // at least one level below a top folder
}

static void delete_tree(const char *path, int depth) {
    struct stat st;
    if (depth > 12 || stat(path, &st)) return;
    if (!S_ISDIR(st.st_mode)) { remove(path); return; }
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        char child[PATH_CAP];
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (checked(child, sizeof child, "%s/%s", path, e->d_name)) delete_tree(child, depth + 1);
        }
        closedir(d);
    }
    rmdir(path);
}

// An installed archive may contain a default configuration subsequently edited
// by the player. Before removal read it again, even if its FAT timestamp and
// length still match the receipt. Legacy inventories only identify the launcher.
static bool unchanged_for_removal(Job *j, const char *path) {
    json_t *entry = json_object_get(json_object_get(j->record, "hashes"), path);
    if (!entry) {
        const char *ext = strrchr(path, '.');
        return ext && !strcasecmp(ext, ".3dsx");
    }
    const char *expected = json_string_value(entry);
    JobStep step = {0};
    char digest[65];
    return expected && strlen(expected) == 64 && hash_file_bytes(path, digest, &step, &j->cancel) &&
           !strcasecmp(expected, digest);
}

// FBI's deletetitle.c: AM_DeleteTitle, then AM_DeleteTicket. "Uninstall only" removes the
// app (the CIA title, or a 3DSX's own files); "uninstall and delete files" also removes
// every file the port uses: its data, the files downloaded with it and its folder.
static void run_uninstall(Job *j) {
    j->state = JOB_RUNNING;
    j->phase = PHASE_STEPS;
    u64 title = record_title(j->record);
    if (title) {
        bool present = false;
        if (!title_present(title, &present)) { fail(j, "Cannot inspect installed titles"); j->state = JOB_FAILED; return; }
        if (present && R_FAILED(AM_DeleteTitle(MEDIATYPE_SD, title))) {
            fail(j, "Cannot remove CIA title");
            j->state = JOB_FAILED;
            return;
        }
        AM_DeleteTicket(title);
        char legacy[PATH_CAP];  // the copy kept by forge.store before 1.4.2
        snprintf(legacy, sizeof legacy, DATA_DIR "/cia-cache/%016llx.cia", (unsigned long long)title);
        remove(legacy);
    }
    size_t i;
    json_t *v;
    if (!title || j->purge) {
        json_array_foreach(json_object_get(j->record, "files"), i, v) {
            const char *path = json_string_value(v);
            if (!path || !strncmp(path, "title:", 6) || !safe_path(path) ||
                !strncasecmp(path, DATA_DIR "/", strlen(DATA_DIR "/"))) continue;
            struct stat st;
            if (stat(path, &st)) {
                if (errno != ENOENT) j->warnings++;
                continue;
            }
            if (!S_ISREG(st.st_mode) || (!j->purge && !unchanged_for_removal(j, path))) {
                j->warnings++;
                continue;
            }
            if (remove(path) && errno != ENOENT) j->warnings++;
        }
    }
    json_array_foreach(j->purge, i, v) {
        const char *path = json_string_value(v);
        if (purgeable(path)) delete_tree(path, 0);
    }
    remove_dirs(json_object_get(j->record, "dirs"));
    bool saved = commit_record(j);
    j->progress = 1;
    if (!saved) { if (!j->error[0]) fail(j, "Cannot save installed record"); j->state = JOB_FAILED; return; }
    j->state = JOB_DONE;
}

static void run(Job *j) {
    j->state = JOB_RUNNING;
    sums[0] = 0;
    if (!tx_begin(j)) {
        if (tx.dirs) tx_finish(j, false);
        j->state = JOB_FAILED; return;
    }
    if (!prepare_downloads(j)) {
        tx_finish(j,false);j->state=j->cancel?JOB_CANCELLED:JOB_FAILED;return;
    }
    j->phase = PHASE_STEPS;
    // Downloads carry the progress in bytes (job_progress); the weights only matter for
    // installations that download nothing.
    float *weights = j->weight, total = 0;
    for (int i = 0; i < j->nsteps; i++) {
        weights[i] = !strcmp(str(j->steps[i].raw, "type"), "installCia") ? 3 : 0.4f;
        total += weights[i];
    }
    j->wtotal = total;
    for (int i = 0; i < j->nsteps && !j->cancel; i++) {
        JobStep *st = &j->steps[i];
        j->cur = i;
        st->state = STEP_ACTIVE;
        st->progress = 0;
        if (!net_ok && st->bytes && !st->reuse) {
            snprintf(j->error, sizeof j->error, "Wi-Fi");
            st->state = STEP_ERROR;
            tx_finish(j, false);
            j->state = JOB_FAILED;
            return;
        }
        u64 base = j->done_bytes;
        bool ok;
        do {
            restart_download = false;
            j->done_bytes = base;
            st->progress = 0;
            j->error[0] = 0;
            ok = run_step(j, st);
        } while (!ok && restart_download && !quit && !j->cancel);
        j->waiting_connection = false;
        if (j->cancel)
            break;
        if (!ok) {
            st->state = STEP_ERROR;
            memcpy(st->result, j->error, sizeof st->result - 1);
            if (tx.cia_attempted) { tx_after_title(j); return; }  // the new title stays
            tx_finish(j, false);
            j->state = JOB_FAILED;
            return;
        }
        if (st->state==STEP_ACTIVE)st->state=STEP_DONE;
        st->progress=1;
    }
    j->phase = PHASE_FINISH;
    if (j->cancel && !tx.cia_attempted) {
        bool restored = tx_finish(j, false);
        j->state = restored ? JOB_CANCELLED : JOB_FAILED;
        return;
    }
    j->cancel = false;
    // The data files were staged first; they take their places now (renames only).
    if (!tx_publish(j) || !hash_published(j) || !finish_streamed_cia(j)) {
        if (tx.cia_attempted) { tx_after_title(j); return; }
        bool restored = tx_finish(j, false);
        j->state = restored && j->cancel ? JOB_CANCELLED : JOB_FAILED;
        return;
    }
    if (j->repair_mask) {
        // No executable changed. Keep the installed record (including an external
        // installation's absence of a record) intact. Recovery follows this marker.
        j->no_cancel = true;
        if (j->cancel || !tx_mark(TX_DIR "/data-ready") || rename(TX_DIR "/data-ready", TX_REPAIRED)) {
            if (!j->cancel) fail(j, "Cannot finish data repair");
            bool restored = tx_finish(j, false);
            j->state = restored && j->cancel ? JOB_CANCELLED : JOB_FAILED;
            return;
        }
        if (!tx_finish(j, true)) j->warnings++;
        j->progress = 1;
        j->state = JOB_DONE;
        return;
    }
    finish_record(j);
}

#ifdef FT_RUN
// ---- forge.test download bench ----------------------------------------------------------------
// Downloads the step in bench_step.h (a real .forge resource) through download_to_file on the
// installer thread, exactly as an installation does, into this build's own DATA_DIR. The
// staged file is discarded at the end. An idle thread at the lowest priority measures the
// application core's spare time.
#include "bench_step.h"
volatile u64 bench_ticks[B_N];
volatile u32 bench_connects, bench_pieces, bench_requests;
volatile u64 bench_perform_max;
u64 bench_tick(void) { return svcGetSystemTick(); }
static volatile int bench_state;  // 0 idle, 1 queued, 2 running, 3 done
static Job bench_job;
static JobStep bench_step;
static char bench_text[160];
static Thread bench_idle;
static void bench_idle_main(void *unused) {
    (void)unused;
    u64 last = svcGetSystemTick();
    while (bench_state != 3 && !quit) {
        u64 t = svcGetSystemTick(), d = t - last;
        if (d < 4000) bench_ticks[B_IDLE] += d;  // a longer gap: another thread ran
        last = t;
    }
}
static void run_bench(void) {
    bench_state = 2;
    Job *j = &bench_job;
    json_error_t e;
    json_t *s = json_loads(BENCH_STEP, 0, &e);
    ForgeZipMember member;
    const char *path = DATA_DIR "/tmp/bench.bin";
    if (!s || !forge_zip_member(json_object_get(s, "zipMember"), &member)) snprintf(bench_text, sizeof bench_text, "bad step");
    else if (!net_ok) snprintf(bench_text, sizeof bench_text, "no network");
    else if (!tx_begin(j) || !mkdirs(path, true)) snprintf(bench_text, sizeof bench_text, "tx: %.120s", j->error);
    else {
        bench_step.bytes = true;
        snprintf(bench_step.label, sizeof bench_step.label, "%s", str(s, "name") ? str(s, "name") : "bench");
        j->steps[0] = bench_step;
        j->nsteps = 1; j->cur = 0; j->phase = PHASE_STEPS; j->state = JOB_RUNNING;
        j->total_bytes = (u64)json_integer_value(json_object_get(json_object_get(s, "zipMember"), "bytes"));
        bool ok = download_to_file(j, &j->steps[0], str(s, "url"), path, (u64)json_integer_value(json_object_get(s, "size")), &member, str(s, "sha256"));
        snprintf(bench_text, sizeof bench_text, "%s %.120s", ok ? "complete" : "stopped", j->error);
        tx_finish(j, false);
        pool_close();
    }
    json_decref(s);
    bench_state = 3;
}
void install_bench_start(void) {
    memset(&bench_job, 0, sizeof bench_job);
    bench_state = 1;
    bench_idle = threadCreate(bench_idle_main, NULL, 4096, 0x3F, 0, true);
    LightEvent_Signal(&wake);
}
bool install_bench_done(void) { return bench_state == 3; }
Job *install_bench_job(void) { return bench_state == 2 ? &bench_job : NULL; }
void install_bench_stop(void) { bench_job.cancel = true; }
u64 install_bench_bytes(void) { return bench_job.done_bytes; }
const char *install_bench_result(void) { return bench_text; }
#endif

// Queue order follows the serial, even after a long session reuses low slots.
static Job *first_queued(void) {
    Job *next = NULL;
    for (int i = 0; i < njobs; i++)
        if (jobs[i].state == JOB_QUEUED && (!next || jobs[i].serial < next->serial))
            next = &jobs[i];
    return next;
}

static void release_job(Job *j) {
    json_decref(j->files);
    json_decref(j->dirs);
    json_decref(j->hashes);
    json_decref(j->record);
    json_decref(j->release);
    json_decref(j->script);
    json_decref(j->purge);
}

// Called under lock. Never displace an active request or a completion the UI
// still needs to consume. Both installation and removal use the same policy.
static int reserve_slot(void) {
    if (njobs < MAX_JOBS) return njobs;
    int slot = MAX_JOBS;
    for (int i = 0; i < njobs; i++)
        if (jobs[i].reported && jobs[i].state >= JOB_DONE &&
            (slot == MAX_JOBS || jobs[i].serial < jobs[slot].serial)) slot = i;
    if (slot < MAX_JOBS) release_job(&jobs[slot]);
    return slot;
}

static void worker_main(void *arg) {
    (void)arg;
    tx_recover();  // an installation interrupted last time (power, crash) is settled first
    __atomic_store_n(&recovering, false, __ATOMIC_RELEASE);
    while (!quit) {
        LightEvent_Wait(&wake);
        for (;;) {
#ifdef FT_RUN
            if (bench_state == 1) { run_bench(); continue; }
#endif
            // The job is taken under the lock: from here on install_cancel() leaves it to
            // the job's own cancel flag, before that it cancels the queued job at once.
            LightLock_Lock(&lock);
            Job *next = first_queued();
            if (next && !quit) next->state = next->cancel ? JOB_CANCELLED : JOB_RUNNING;
            LightLock_Unlock(&lock);
            if (!next || quit)
                break;
            if (next->state == JOB_CANCELLED) continue;
            if (next->uninstall) run_uninstall(next);
            else run(next);
            // Download buffers (8 x 1 MB) and their connections are held only while a job
            // runs; kept for the whole session they left the rest of the store short of memory.
            pool_close();
            hash_cache_save();
        }
    }
}

// ---- public -------------------------------------------------------------------------------------
void install_init(void) {
#ifndef FORGE_INSTALL_HOST_TEST
    http_cache_init();
#endif
    amInit();
    soc_buf = memalign(0x1000, SOC_SIZE);
    net_ok = soc_buf && R_SUCCEEDED(socInit(soc_buf, SOC_SIZE));
    curl_global_init(CURL_GLOBAL_DEFAULT);
    LightLock_Init(&lock);
    LightEvent_Init(&wake, RESET_ONESHOT);
    __atomic_store_n(&recovering, true, __ATOMIC_RELEASE);
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    // New 3DS: the installer gets its own core. On the application core it only runs
    // while the interface waits for the screen, which made verification take minutes.
    worker = NULL;
#ifndef FORGE_INSTALL_HOST_TEST
    if (IS_NEW3DS) worker = threadCreate(worker_main, NULL, 64 * 1024, prio + 1, 2, false);
#endif
    // Old 3DS: the installer stays on the application core below the interface. Taking the
    // system core (APT_SetAppCpuTimeLimit) starved the HOME Menu, input and Wi-Fi: the whole
    // console became slow, HOME took ten seconds. Downloads speed up with the lid closed,
    // when nothing is drawn, not by taking CPU from the system.
    if (!worker) worker = threadCreate(worker_main, NULL, 64 * 1024, prio + 1, -2, false);
}

Thread install_worker_thread(void) { return worker; }

void install_stop(void) {
    for (int i = 0; i < njobs; i++)
        jobs[i].cancel = true;
    quit = true;
    LightLock_Lock(&lock);
    if (restoring) restoring->cancel = true;  // AM is cancelled cleanly; the next start retries
    LightLock_Unlock(&lock);
    LightEvent_Signal(&wake);
#ifndef FORGE_INSTALL_HOST_TEST
    reader_stop();
#endif
}

void install_exit(void) {
    install_stop();
#ifdef FORGE_INSTALL_HOST_TEST
    if (worker) {
        threadJoin(worker, U64_MAX);
        threadFree(worker);
    }
    reader_exit();
#else
    thread_reap(&worker);
    reader_exit();
    // Sockets, curl and the job records stay while any worker of the process is still
    // running past the shutdown deadline; the kernel reclaims them with the process.
    if (EXIT_ABANDONED) return;
#endif
    pool_close();
    curl_global_cleanup();
    if (net_ok)
        socExit();
    free(soc_buf);
    soc_buf = NULL;
    for (int i = 0; i < njobs; ++i) release_job(&jobs[i]);
    amExit();
}

static const char *step_key(const char *type) {
    if (!strcmp(type, "mkdir"))
        return "install.step.mkdir";
    if (!strcmp(type, "rmdir"))
        return "install.step.rmdir";
    if (!strcmp(type, "downloadRelease") || !strcmp(type, "downloadUrl"))
        return "install.step.download";
    if (!strcmp(type, "verifySha256"))
        return "install.step.verify";
    if (!strcmp(type, "extractFile"))
        return "install.step.extract";
    if (!strcmp(type, "installCia"))
        return "install.step.installCia";
    if (!strcmp(type, "deleteFile"))
        return "install.step.delete";
    if (!strcmp(type, "move"))
        return "install.step.move";
    if (!strcmp(type, "requireFile"))
        return "install.step.require";
    if (!strcmp(type, "checkFile"))
        return "install.step.check";
    if (!strcmp(type, "dumpDsp"))
        return "install.step.dsp";
    return NULL;
}

static Job *install_start_plan(App *a, bool cia, bool experimental, json_t *script, u64 repair_mask, bool files) {
    if (!a || !worker) {
        toast("Installer unavailable", DANGER);
        return NULL;
    }
    if (install_busy(a))
        return install_job(a);
    if(!repair_mask && !app_has_format(a,cia)){toast("This format is unavailable on this console",AMBER);return NULL;}
    if (!json_array_size(script) || json_array_size(script) > INSTALL_MAX_STEPS || json_is_true(json_object_get(a->j, "nativeUnsupported"))) {
        toast(S.lang == 0 ? "Este instalador necesita opciones adicionales." : "This installer requires additional choices.", AMBER);
        return NULL;
    }
    json_t *selected = app_release(a, experimental);
    const char *selected_tag = str(selected, "tag");
    if (!selected_tag || strlen(selected_tag) >= sizeof jobs[0].tag) {
        toast("Missing release or oversized version", DANGER); return NULL;
    }
    if (!install_model_matches(IS_NEW3DS,a->old_ok,selected)) {
        toast(T("confirm.blockedNew"), AMBER); return NULL;
    }
    size_t si;
    json_t *step;
    json_array_foreach(script, si, step) {
        const char *type = str(step, "type");
        if (!type || !step_key(type)) {
            toast("Unsupported install step", DANGER);
            return NULL;
        }
        if (!strcmp(type, "downloadRelease") || !strcmp(type, "downloadUrl")) {
            json_t *asset = !strcmp(type, "downloadUrl") ? step : app_asset(a, selected, str(step, "asset"));
            json_int_t size = json_integer_value(json_object_get(asset, "size"));
            if (size < 0 || (u64)size > FILE_LIMIT) { toast("Unsupported download size", DANGER); return NULL; }
        }

    }
    // Prepare private copies before evicting any slot. An allocation failure
    // must not lose a previous receipt or leave a half-initialized job in history.
    json_t *record = installed_record(a);
    json_t *snapshot = record ? json_deep_copy(record) : NULL;
    json_t *release_copy = json_deep_copy(selected), *script_copy = json_deep_copy(script);
    if ((record && !snapshot) || !release_copy || !script_copy) {
        json_decref(snapshot); json_decref(release_copy); json_decref(script_copy);
        toast(T("install.outOfRam"), DANGER);
        return NULL;
    }
    LightLock_Lock(&lock);
    int slot = reserve_slot();
    if (slot == MAX_JOBS) {
        LightLock_Unlock(&lock);
        json_decref(snapshot); json_decref(release_copy); json_decref(script_copy);
        return NULL;
    }
    Job *j = &jobs[slot];
    memset(j, 0, sizeof *j);
    j->serial = ++job_serial;
    j->repair_mask = repair_mask;
    j->app = a;
    // Titles this app is known to use: an earlier installation's, then the catalog's.
    u64 recorded = record_title(snapshot);
    if (recorded) j->known_titles[j->nknown++] = recorded;
    j->nknown += app_title_ids(a, j->known_titles + j->nknown, 8 - j->nknown);
    j->record = snapshot;
    j->cia = cia;
    j->with_files = files;
    j->experimental = app_release_experimental(a, selected);
    j->release = release_copy;
    j->script = script_copy;
    const char *tag = str(j->release, "tag");
    snprintf(j->tag, sizeof j->tag, "%s", tag ? tag : "unknown");
    size_t i;
    json_t *s;
    json_array_foreach(j->script, i, s) {
        const char *type = str(s, "type");
        const char *key = step_key(type);
        if (!key)
            continue;
        JobStep *st = &j->steps[j->nsteps++];
        st->raw = s;
        st->bytes = !strcmp(type, "downloadRelease") || !strcmp(type, "downloadUrl");
        char tmp[160];
        if (st->bytes) {
            json_t *asset = !strcmp(type, "downloadUrl") ? s : app_asset(a, j->release, str(s, "asset"));
            snprintf(tmp, sizeof tmp, "%s", str(asset, "name") ? str(asset, "name") : "download");
            tvars(st->label, sizeof st->label, T(key), "name", tmp, NULL, NULL);
            j->total_bytes += forge_wire_size(asset);
        } else if (!strcmp(type, "mkdir") || !strcmp(type, "rmdir")) {
            tvars(st->label, sizeof st->label, T(key), "path", str(s, "directory"), NULL, NULL);
        } else if (!strcmp(type, "deleteFile") || !strcmp(type, "extractFile")) {
            const char *f = str(s, "file");
            tvars(st->label, sizeof st->label, T(key), "name", f ? (strrchr(f, '/') ? strrchr(f, '/') + 1 : f) : "", NULL, NULL);
        } else if (!strcmp(type, "move")) {
            const char *f = str(s, "new");
            tvars(st->label, sizeof st->label, T(key), "name", f ? (strrchr(f, '/') ? strrchr(f, '/') + 1 : f) : "", NULL, NULL);
        } else if (!strcmp(type, "requireFile") || !strcmp(type, "checkFile")) {
            json_t *req = NULL;
            size_t k;
            json_t *r;
            json_array_foreach(json_object_get(a->j, "requires"), k, r) if (str(r, "id") && str(s, "ref") && !strcmp(str(r, "id"), str(s, "ref"))) req = r;
            tvars(st->label, sizeof st->label, T(key), "label", LJ(json_object_get(req, "label")), NULL, NULL);
        } else {
            snprintf(st->label, sizeof st->label, "%s", T(key));
        }
    }
    // Five or more personal downloads in a row show as one "Download ROMs" row.
    for (int first = 0; first < j->nsteps;) {
        int end = first;
        while (end < j->nsteps && j->steps[end].bytes && json_is_true(json_object_get(j->steps[end].raw, "personal")) &&
               !json_object_get(j->steps[end].raw, "unpackTo")) end++;
        if (end - first >= 5) {
            JobStep *lead = &j->steps[first];
            lead->group = end - first;
            char n[12];
            snprintf(n, sizeof n, "%d", lead->group);
            tvars(lead->label, sizeof lead->label, T("install.step.downloadRoms"), "n", n, NULL, NULL);
            for (int k = first + 1; k < end; k++) j->steps[k].leader = first + 1;
        }
        first = end > first ? end : first + 1;
    }
    j->state = JOB_QUEUED;
    if (slot == njobs)
        njobs++;
    LightLock_Unlock(&lock);
    LightEvent_Signal(&wake);
    return j;
}

Job *install_start_files(App *a,bool cia,bool experimental,bool files) {
    json_t *plan=a?forge_mode_plan_files(a->id,app_install_steps(a,cia),files):NULL;
    Job *j=install_start_plan(a,cia,experimental,plan,0,files);
    json_decref(plan);return j;
}
Job *install_start(App *a,bool cia,bool experimental) {return install_start_files(a,cia,experimental,true);}

// These bit positions refer only to the authenticated manifest (at most 56 steps).
// A required file may be a member of a bundle or any accepted name in a directory.
u64 install_repair_mask(App *a, bool cia, json_t *req) {
    const char *path = str(req, "path");
    if (!a || !path || !*path || !install_format_matches(req, cia)) return 0;
    size_t len = strlen(path), i;
    json_t *step;
    u64 mask = 0;
    json_array_foreach(forge_mode_data(a->id), i, step) {
        if (i >= 64 || !install_format_matches(step, cia)) continue;
        const char *dir = str(step, "unpackTo"), *out = str(step, "output");
        bool match = dir ? !strncasecmp(path, dir, strlen(dir)) &&
                           json_object_get(json_object_get(step, "members"), path + strlen(dir)) != NULL
                         : out && (path[len-1] == '/' ? !strncasecmp(path, out, len) : !strcasecmp(path, out));
        if (match) mask |= 1ULL << i;
    }
    return mask;
}

Job *install_repair(App *a, bool cia, bool experimental, u64 mask) {
    if (!a || !mask) return NULL;
    json_t *plan = json_array(), *step;
    if (!plan) return NULL;
    size_t i;
    u64 remaining = mask;
    json_array_foreach(forge_mode_data(a->id), i, step) {
        if (i >= 64 || !(mask & (1ULL << i))) continue;
        if (!install_format_matches(step, cia) || !json_is_true(json_object_get(step, "personal")) ||
            !str(step, "type") || strcmp(str(step, "type"), "downloadUrl") || json_array_append(plan, step)) break;
        remaining &= ~(1ULL << i);
    }
    Job *job = remaining ? NULL : install_start_plan(a, cia, experimental, plan, mask, true);
    json_decref(plan);
    return job;
}

Job *install_job(App *a) {
    Job *latest = NULL;
    for (int i = 0; i < njobs; i++) {
        if (jobs[i].app != a) continue;
        if (jobs[i].state == JOB_QUEUED || jobs[i].state == JOB_RUNNING) return &jobs[i];
        if (!latest || jobs[i].serial > latest->serial) latest = &jobs[i];
    }
    return latest;
}

Job *install_active(void) {
    for (int i = 0; i < njobs; i++)
        if (jobs[i].state == JOB_RUNNING)
            return &jobs[i];
    return first_queued();
}

bool install_busy(App *a) {
    Job *j = install_job(a);
    return j && (j->state == JOB_QUEUED || j->state == JOB_RUNNING);
}

// Real progress only: the bytes downloaded (data files and the CIA, which installs while it
// downloads) over the bytes to download. Nothing is estimated; 100 % means done.
float job_progress(Job *j) {
    if (j->state == JOB_DONE)
        return 1;
    if (j->state == JOB_QUEUED)
        return 0;
    if (!j->uninstall && j->unknown_size)
        return -1;
    if (!j->uninstall && j->total_bytes)
        return clampf((float)j->done_bytes / j->total_bytes, 0, .99f);
    if (j->wtotal <= 0)
        return 0;
    float done = 0;
    for (int i = 0; i < j->nsteps; i++) {
        if (i < j->cur)
            done += j->weight[i];
        else if (i == j->cur)
            done += j->weight[i] * clampf(j->steps[i].progress, 0, 1);
    }
    return clampf(done / j->wtotal, 0, .99f);
}

int job_percent(Job *j) {
    if(j->state==JOB_DONE)return 100;
    float p = job_progress(j);
    return p < 0 ? -1 : (int)(p * 100);
}

const char *job_activity(Job *j) {
    if(j->state==JOB_QUEUED)return T(install_recovering()?"install.recovering":"install.queued");
    if(j->waiting_connection)return T("install.waitConnection");
    if(j->phase==PHASE_CHECK)return T(j->state==JOB_CANCELLED?"install.cancelled":"install.checkSD");
    if(j->phase==PHASE_FINISH)return T("install.finalizing");
    if(j->phase==PHASE_WRITE || j->streaming)return T("install.title");
    JobStep *st=j->cur>=0 && j->cur<j->nsteps?&j->steps[j->cur]:NULL;
    if(j->phase==PHASE_PREPARE){
        if(st && st->state==STEP_ACTIVE && !strcmp(str(st->raw,"type"),"dumpDsp"))return st->label;
        return T("install.preparing");
    }
    if(j->cia && st && st->bytes)return T("status.downloading");
    return st?st->label:T("install.preparing");
}

void install_cancel(Job *j) {
    if (!j || j->no_cancel || __atomic_load_n(&j->commit_pending, __ATOMIC_ACQUIRE)) return;
    LightLock_Lock(&lock);
    j->cancel = true; // publication/record boundary cannot be interrupted after acknowledgment
    // Not taken by the worker yet: nothing of it ran, so it ends now. Waiting for the
    // worker would leave it in the queue for as long as the worker is busy elsewhere.
    if (j->state == JOB_QUEUED) j->state = JOB_CANCELLED;
    LightLock_Unlock(&lock);
}
bool install_recovering(void) { return __atomic_load_n(&recovering, __ATOMIC_ACQUIRE); }

void install_poll(void (*on_done)(Job *)) {
    for (int i = 0; i < njobs; i++) {
        Job *j = &jobs[i];
        if (__atomic_load_n(&j->commit_pending, __ATOMIC_ACQUIRE) && !j->commit_ack) {
            j->commit_ok = !j->cancel && (j->uninstall ? installed_forget(j->app) :
                installed_commit_transaction(j->app, j->tag, j->experimental, j->cia, j->files, j->dirs, j->hashes,
                                             j->transaction));
            if (!j->commit_ok) fail(j, "Cannot save installed record; reverting files");
            __atomic_store_n(&j->commit_ack, true, __ATOMIC_RELEASE);
        }
        bool finished = j->state >= JOB_DONE;
        if (finished && !j->reported) {
            j->reported = true;
            if (on_done)
                on_done(j);
        }
        if (!finished)
            j->reported = false;
    }
}

int install_count(void) { return njobs; }
Job *install_at(int i) { return i >= 0 && i < njobs ? &jobs[i] : NULL; }

u64 install_title_id(App *a) {
    u64 title = record_title(installed_record(a));
    AM_TitleInfo info;
    return title && R_SUCCEEDED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &title, &info)) ? title : 0;
}

// "delete_files": also every file of the port, chosen here on the main thread (the catalog
// and the personal manifest are not the worker's to read).
static json_t *port_files(App *a) {
    json_t *paths = json_array();
    char full[PATH_CAP];
    const char *folder = json_string_value(json_object_get(a->j, "folder"));
    bool shared = false;
    for (int i = 0; folder && i < NAPPS; i++)
        if (&APPS[i] != a && APPS[i].folder && !strcasecmp(APPS[i].folder, folder)) shared = true;
    if (folder && !shared && sd_path(full, sizeof full, folder)) {
        size_t n = strlen(full);
        if (n && full[n - 1] == '/') full[n - 1] = 0;
        json_array_append_new(paths, json_string(full));
    }
    size_t i;
    json_t *step;
    json_array_foreach(forge_mode_data(a->id), i, step) {
        const char *out = json_string_value(json_object_get(step, "unpackTo"));
        // An archive unpacked into the shared /vb/ folder owns only its members.
        if (out && !strncmp(out, "/vb/", 4)) {
            const char *name; json_t *hash;
            json_object_foreach(json_object_get(step, "members"), name, hash)
                if (checked(full, sizeof full, "sdmc:%s%s", out, name) && safe_path(full))
                    json_array_append_new(paths, json_string(full));
            continue;
        }
        if (!out) out = json_string_value(json_object_get(step, "output"));
        if (out && sd_path(full, sizeof full, out)) {
            size_t n = strlen(full);
            if (n && full[n - 1] == '/') full[n - 1] = 0;
            json_array_append_new(paths, json_string(full));
        }
    }
    return paths;
}

Job *install_uninstall(App *a, bool delete_files) {
    if (!a || !worker) return NULL;
    if (install_busy(a)) return install_job(a);
    json_t *record = installed_record(a);
    if (!record) return NULL;
    json_t *snapshot = json_deep_copy(record);
    if (!snapshot) return NULL;
    LightLock_Lock(&lock);
    int slot = reserve_slot();
    if (slot == MAX_JOBS) { LightLock_Unlock(&lock); json_decref(snapshot); return NULL; }
    Job *j = &jobs[slot];
    memset(j, 0, sizeof *j);
    j->app = a; j->record = snapshot; j->uninstall = true; j->serial = ++job_serial;
    j->purge = delete_files ? port_files(a) : NULL;
    j->cia = app_installed_cia(a);  // the summary shows the format being removed
    j->state = JOB_QUEUED;
    if (slot == njobs) njobs++;
    LightLock_Unlock(&lock);
    LightEvent_Signal(&wake);
    return j;
}
