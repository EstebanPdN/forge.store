#define MEDIA_HOST_TEST 1
#include "../source/media.c"
#include <fcntl.h>
#include "package.h"

#define WAIT_FOR(expr) do { uint64_t end = osGetTime() + 4000; while (!(expr)) { assert(osGetTime() < end); svcSleepThread(1000000); } } while (0)
static unsigned test_count;
static MediaItem item(unsigned i) { MediaItem out; assert(media_item(i, &out)); return out; }
static bool state(unsigned i, MediaState s) { MediaItem out; return media_item(i, &out) && out.state == s; }
static void digest(char hex[65]) {
    unsigned char d[32]; CC_SHA256(payload, sizeof payload, d);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
}
static void manifest(unsigned n) {
    char hash[65]; digest(hash);
    json_t *m = json_object();
    for (unsigned i = 0; i < n; i++) {
        char key[80], url[384]; snprintf(key, sizeof key, "app/video%u", i);
        snprintf(url, sizeof url, i&1?"https://raw.githubusercontent.com/example/port/commit/video%u":"https://github.com/example/video%u", i);
        json_object_set_new(m, key, json_pack("{s:s,s:s,s:i}", "url", url, "sha256", hash, "bytes", (int)sizeof payload));
    }
    assert(!json_dump_file(m, MEDIA_MANIFEST, 0)); json_decref(m);
}
static void finish(void) {
    media_exit();
    assert(!pthread_mutex_destroy(&q.lock));
    memset(&q, 0, sizeof q); memset(&watch, 0, sizeof watch);
}
static void fresh(unsigned n) {
    // The runner supplies a temporary working directory and removes it on exit.
    static int base = -1;
    if (base < 0) base = open(".", O_RDONLY);
    assert(base >= 0 && !fchdir(base));
    char tmp[] = "forge-media-test-XXXXXX";
    char *dir = mkdtemp(tmp); assert(dir); assert(!chdir(dir));
    memset(call_offset,0,sizeof call_offset);memset(call_written,0,sizeof call_written);
    calls = slow_started = 0; hold_transfer = bad_payload = test_full = false; fail_mode = 0;
    manifest(n);
}
static void start(void) { assert(media_start()); WAIT_FOR(!media_loading()); }
static void pass(const char *name) { printf("PASS %s\n", name); test_count++; }

// Resource packs share the worker: they come first, a wished-for pack jumps the queue,
// clearing keeps them and an installed pack costs nothing on the next launch.
static void pack_manifest(void) {
    char hash[65]; digest(hash);
    assert(!mkdir("romfs:", 0777) && !mkdir("packs", 0777));
    json_t *packs = json_array();
    for (int i = 0; i < 2; i++) {
        char id[16], file[96], rel[32], url[256];
        snprintf(id, sizeof id, "art-%d", i + 1);
        snprintf(file, sizeof file, "%s-%.12s.fpk", id, hash);
        snprintf(rel, sizeof rel, "gfx/p%d.ftx", i);
        snprintf(url, sizeof url, "https://raw.githubusercontent.com/example/store/store-packs/%s", file);
        json_array_append_new(packs, json_pack("{s:s,s:s,s:s,s:s,s:i,s:[[s,i,i]]}", "id", id, "file", file, "url", url,
                                               "sha256", hash, "bytes", (int)sizeof payload, "files", rel, 0, (int)sizeof payload));
    }
    json_t *m = json_pack("{s:i,s:o}", "format", 1, "packs", packs);
    assert(!json_dump_file(m, "romfs:/packs.json", 0)); json_decref(m);
    FILE *f = fopen("packs/old-000000000000.fpk", "wb"); assert(f); fputs("stale", f); fclose(f);
}
static int pack_scenarios(bool recover) {
    for (unsigned i = 0; i < sizeof payload; i++) payload[i] = (unsigned char)(i * 17 + 3);
    fresh(1); pack_manifest();
    char hash[65], corrupt[192], partial[192]; digest(hash);
    snprintf(corrupt, sizeof corrupt, "packs/art-1-%.12s.fpk", hash);
    snprintf(partial, sizeof partial, "packs/art-2-%.12s.fpk.part", hash);
    if (recover) {
        FILE *file = fopen(corrupt, "wb"); assert(file);
        payload[17] ^= 1;
        assert(fwrite(payload, 1, sizeof payload, file) == sizeof payload && !fclose(file));
        payload[17] ^= 1;
        file = fopen(partial, "wb"); assert(file);
        assert(fwrite(payload, 1, sizeof payload, file) == sizeof payload && !fclose(file));
        assert(asset_state("romfs:/gfx/p0.ftx", NULL) == ASSET_PENDING);
        assert(!asset_fopen("romfs:/gfx/p0.ftx"));
    }
    if (!recover) {
        char path[192];snprintf(path,sizeof path,"packs/art-1-%.12s.fpk.part",hash);
        FILE *f=fopen(path,"wb");assert(f && fwrite(payload,1,123,f)==123 && !fclose(f));
    }
    unsigned generation = asset_generation();
    asset_want(1);  // something on screen waits for the second pack
    start();
    WAIT_FOR(state(0, MEDIA_COMPLETED) && state(1, MEDIA_COMPLETED) && state(2, MEDIA_COMPLETED));
    assert(media_count() == 3 && !strcmp(item(0).appid, "pack") && !strcmp(item(2).appid, "app"));
    if (recover) {
        assert(calls == 2 && strstr(call_order[0], "art-1") && strstr(call_order[1], "video0"));
        assert(access(partial, F_OK));
        size_t length;
        unsigned char *repaired = asset_read("romfs:/gfx/p0.ftx", &length, sizeof payload);
        assert(repaired && length == sizeof payload && !memcmp(repaired, payload, length));
        free(repaired);
        pass("same-size corrupt pack withheld and replaced, valid interrupted pack recovered offline");
    } else {
        assert(call_offset[1]==123 && call_written[1]==sizeof payload-123);
        pass("pack resumes at the precise unaligned byte offset");
        assert(calls == 3 && strstr(call_order[0], "art-2") && strstr(call_order[1], "art-1") && strstr(call_order[2], "video0"));
    }
    assert(asset_pack_installed(0) && asset_pack_installed(1) && asset_generation() == generation + 2);
    assert(asset_state("romfs:/gfx/p1.ftx", NULL) == ASSET_READY);
    assert(access("packs/old-000000000000.fpk", F_OK) != 0);
    pass("packs before videos, wished-for pack first, publication, stale pack pruned");
    assert(media_clear()); WAIT_FOR(media_clear_poll() == 1);
    assert(state(0, MEDIA_COMPLETED) && state(1, MEDIA_COMPLETED) && state(2, MEDIA_CLEARED));
    assert(!access(item(0).path, F_OK) && !access(item(1).path, F_OK));
    pass("clearing previews keeps the store's resource packs");
    finish(); calls = 0; start();
    assert(state(0, MEDIA_COMPLETED) && state(1, MEDIA_COMPLETED));
    WAIT_FOR(state(2, MEDIA_COMPLETED));
    assert(calls == 1 && strstr(call_order[0], "video0"));
    pass("next launch: installed packs complete at once, no request");
    finish();
    printf("%u pack scenarios passed\n", test_count);
    return 0;
}
static void optional_video(void) {
    json_t *manifest = json_load_file(MEDIA_MANIFEST,0,NULL);
    assert(manifest && !json_object_set_new(json_object_get(manifest,"app/video0"),"onDemand",json_true()));
    assert(!json_dump_file(manifest,MEDIA_MANIFEST,0));
    json_decref(manifest);
}

static int optional_packs(bool universal) {
    fresh(2); pack_manifest(); optional_video();
    json_t *manifest = json_load_file("romfs:/packs.json",0,NULL);
    assert(manifest);
    json_t *packs=json_object_get(manifest,"packs");
    assert(!json_object_set_new(json_array_get(packs,1),"onDemand",json_true()));
    if (universal) {
        assert(!json_object_set_new(json_array_get(packs,0),"onDemand",json_true()));
        // One intact optional pack and one equally long corrupt copy.
        for (int i=0;i<2;i++) {
            char path[180];snprintf(path,sizeof path,"packs/%s",json_string_value(json_object_get(json_array_get(packs,i),"file")));
            FILE *f=fopen(path,"wb");assert(f);payload[0]^=i;
            assert(fwrite(payload,1,sizeof payload,f)==sizeof payload&&!fclose(f));payload[0]^=i;
        }
    }
    assert(!json_dump_file(manifest,"romfs:/packs.json",0));json_decref(manifest);
    if (!universal) hold_transfer=true;
    start();
    if (universal) {
        WAIT_FOR(state(3,MEDIA_COMPLETED));
        assert(asset_pack_installed(0) && !asset_pack_installed(1));
        assert(state(1,MEDIA_DEFERRED) && state(2,MEDIA_DEFERRED) && calls==1);
        media_package_refresh();assert(PKG.items==1 && PKG.progress==1);
        S.universal=true; media_pump();
        WAIT_FOR(state(1,MEDIA_COMPLETED));assert(asset_pack_installed(1) && calls==2);
        media_package_refresh();assert(PKG.items==3 && PKG.progress==1 && state(2,MEDIA_DEFERRED));
        pass("optional cached art verified offline, corrupt art requests only after Universal-DB activation");
    } else {
        WAIT_FOR(LOAD(slow_started));assert(state(0,MEDIA_DOWNLOADING));
        assert(state(1,MEDIA_DEFERRED) && state(2,MEDIA_DEFERRED) && state(3,MEDIA_QUEUED));
        assert(media_prioritize("app","video0"));asset_want(1);
        STORE(hold_transfer,false);
        WAIT_FOR(state(3,MEDIA_COMPLETED));
        assert(calls==4 && strstr(call_order[0],"art-1") && strstr(call_order[1],"video0") &&
               strstr(call_order[2],"art-2") && strstr(call_order[3],"video1"));
        pass("play request follows in-flight pack, before newly requested artwork and automatic clip");
    }
    finish(); printf("%u optional pack scenarios passed\n",test_count);
    return 0;
}

static void optional_trailer(void) {
    fresh(2); optional_video(); start();
    WAIT_FOR(state(1,MEDIA_COMPLETED));
    media_package_refresh();
    assert(state(0,MEDIA_DEFERRED) && calls==1 && PKG.items==1 && PKG.ready==1 &&
           PKG.progress==1 && PKG.bytes==sizeof payload && item(0).total==sizeof payload);
    media_retry_all();svcSleepThread(50000000);
    assert(calls==1 && state(0,MEDIA_DEFERRED));
    assert(media_request("app","video0"));WAIT_FOR(state(0,MEDIA_COMPLETED));
    assert(media_poll()==1 && *media_path() && calls==2);
    media_package_refresh();assert(PKG.items==2 && PKG.progress==1);
    pass("optional trailer excluded until playback, ordinary clip automatic");
    char path[256]; snprintf(path,sizeof path,"%s",media_path());
    finish();calls=0;start();WAIT_FOR(state(0,MEDIA_COMPLETED)&&state(1,MEDIA_COMPLETED));
    assert(!calls && media_path_ready(path));
    assert(!unlink(path) && media_recheck_video("app","video0"));
    WAIT_FOR(state(0,MEDIA_COMPLETED));assert(calls==1 && media_path_ready(path));
    finish();
    FILE *f=fopen(path,"r+b");assert(f);fputc(99,f);fclose(f);
    calls=0;start();WAIT_FOR(state(0,MEDIA_DEFERRED));
    assert(!calls && !media_path_ready(path));
    assert(media_prioritize("app","video0"));WAIT_FOR(state(0,MEDIA_COMPLETED));
    assert(calls==1 && media_path_ready(path));
    pass("optional cache hits, deletion and same-size corruption recovered only when requested");
    assert(media_clear());WAIT_FOR(media_clear_poll()==1);
    media_retry_all();WAIT_FOR(state(1,MEDIA_COMPLETED));
    assert(state(0,MEDIA_DEFERRED) && calls==2);
    media_package_refresh();assert(PKG.items==1 && PKG.progress==1);
    pass("cleared optional video stays outside retry-all");finish();

    fresh(1);optional_video();fail_mode=3;start();
    assert(media_request("app","video0"));
    WAIT_FOR(state(0,MEDIA_COMPLETED));assert(media_poll()==1 && calls==2);
    pass("optional video resumes after a transient failure");finish();
    fresh(1);optional_video();fail_mode=2;start();
    assert(media_request("app","video0"));WAIT_FOR(state(0,MEDIA_ERROR));
    assert(media_poll()==-1 && calls==1);finish();
    fresh(1);optional_video();hold_transfer=true;start();
    assert(media_request("app","video0"));WAIT_FOR(LOAD(slow_started));
    media_shutdown();assert(media_poll()==-2);finish();
    pass("optional video exits cleanly on permanent failure and shutdown");
}

static void resume_scenarios(void) {
    fresh(1); fail_mode=6; start(); WAIT_FOR(state(0,MEDIA_COMPLETED));
    assert(calls==2 && call_offset[1]==2048 && call_written[0]+call_written[1]==sizeof payload);
    pass("cut after 2 KiB resumes once, only remaining bytes transferred"); finish();

    for (int mode=7;mode<=9;++mode) {
        fresh(1); fail_mode=mode; hold_transfer=true;start();WAIT_FOR(LOAD(slow_started));
        char part[272];MediaItem m=item(0);snprintf(part,sizeof part,"%s.part",m.path);
        finish();struct stat st;assert(!stat(part,&st) && st.st_size==1024);
        hold_transfer=false;start();WAIT_FOR(state(0,MEDIA_COMPLETED));
        assert(calls==3 && call_offset[1]==1024 && !call_written[1] &&
               !call_offset[2] && call_written[2]==sizeof payload && item(0).attempts==1);
        assert(access(part,F_OK) && media_path_ready(m.path));
        finish();
    }
    pass("restart preserves partial, ignored Range, mismatched 206 and 416 safely start over");

    fresh(1);hold_transfer=true;start();WAIT_FOR(LOAD(slow_started));
    char part[272];MediaItem m=item(0);snprintf(part,sizeof part,"%s.part",m.path);
    finish();FILE *file=fopen(part,"r+b");assert(file);fputc(payload[0]^1,file);assert(!fclose(file));
    hold_transfer=false;start();WAIT_FOR(state(0,MEDIA_COMPLETED));
    assert(calls==3 && call_offset[1]==1024 && call_written[1]==sizeof payload-1024 &&
           !call_offset[2] && call_written[2]==sizeof payload && item(0).attempts==1);
    assert(access(part,F_OK) && media_path_ready(m.path));
    pass("corrupt prefix fails whole-file SHA-256, falls back to one clean GET");finish();
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "priority")) return optional_packs(false);
    if (argc > 1 && !strcmp(argv[1], "universal")) return optional_packs(true);
    if (argc > 1 && !strcmp(argv[1], "packs")) return pack_scenarios(false);
    if (argc > 1 && !strcmp(argv[1], "corrupt")) return pack_scenarios(true);
    assert(media_url_allowed("https://raw.githubusercontent.com/EstebanPdN/port/commit/assets/store-media/test.fvid"));
    assert(media_url_allowed("https://github.com/owner/repo/releases/download/v1/test.fvid"));
    assert(!media_url_allowed(NULL)&&!media_url_allowed("http://raw.githubusercontent.com/x"));
    assert(!media_url_allowed("https://raw.githubusercontent.com.evil.test/x")&&!media_url_allowed("https://raw.githubusercontent.com@evil.test/x"));
    assert(!media_url_allowed("https://github.com.evil.test/x")&&!media_url_allowed("file:///tmp/video"));
    for (unsigned i = 0; i < sizeof payload; i++) payload[i] = (unsigned char)(i * 17 + 3);
    resume_scenarios();
    optional_trailer();
    fresh(1); fail_thread_start = true;
    assert(!media_start() && !media_loading() && strstr(media_queue_error(), "memory"));
    fail_thread_start = false;
    assert(!media_start() && !calls);
    q.retry_start = 0; start(); WAIT_FOR(state(0, MEDIA_COMPLETED));
    assert(!*media_queue_error() && calls == 1);
    pass("worker creation failure backs off and recovers without a restart"); finish();

    fresh(3); hold_transfer = true; start(); WAIT_FOR(LOAD(slow_started));
    assert(media_count() == 3); assert(!media_path_ready(item(0).path));
    char path[256]; assert(!media_ready_path("app", "video0", path, sizeof path));
    assert(media_prioritize("app", "video2"));
    assert(media_request("app", "video0")); media_cancel(); assert(media_poll() == -2);
    __atomic_store_n(&hold_transfer, false, __ATOMIC_RELEASE);
    WAIT_FOR(state(0, MEDIA_COMPLETED) && state(1, MEDIA_COMPLETED) && state(2, MEDIA_COMPLETED));
    assert(calls == 3 && strstr(call_order[1], "video2") && strstr(call_order[2], "video1"));
    assert(media_ready_path("app", "video0", path, sizeof path) && media_path_ready(path));
    assert(!media_ready_path("app", "video0", path, 2));
    assert(media_take_ready() && !media_take_ready());
    assert(media_request("app", "video0") && media_poll() == 1 && *media_path());
    pass("auto-all, priority, partial never ready, navigation cancel preserves queue, ready watcher");
    finish(); calls = 0; media_set_paused(true); start();
    for (unsigned i = 0; i < 3; i++) {
        assert(state(i, MEDIA_VERIFYING) && item(i).received == item(i).total);
        assert(!media_path_ready(item(i).path));
    }
    assert(calls == 0);
    media_set_paused(false);
    WAIT_FOR(state(0, MEDIA_COMPLETED) && state(1, MEDIA_COMPLETED) && state(2, MEDIA_COMPLETED));
    assert(calls == 0); pass("next-launch cache hits are SHA-256 verified without downloads");
    assert(media_clear()); assert(!media_path_ready(item(0).path)); WAIT_FOR(media_clear_poll() == 1);
    assert(access(item(0).path, F_OK) != 0); assert(media_start());
    for (int i = 0; i < 50; i++) { media_pump(); svcSleepThread(1000000); }
    assert(calls == 0 && state(0, MEDIA_CLEARED));
    assert(media_request("app", "video1") && media_poll() == -2);
    assert(media_retry("app", "video1")); WAIT_FOR(state(1, MEDIA_COMPLETED));
    assert(calls == 1 && state(0, MEDIA_CLEARED));
    pass("async clear invalidates and deletes; no start/pump/detail redownload; explicit single retry");
    finish();

    fresh(1); hold_transfer = true; start(); WAIT_FOR(LOAD(slow_started));
    media_set_paused(true); WAIT_FOR(state(0, MEDIA_QUEUED)); assert(item(0).attempts == 0);
    unsigned before = calls; svcSleepThread(50000000); assert(calls == before);
    __atomic_store_n(&hold_transfer, false, __ATOMIC_RELEASE); media_set_paused(false);
    WAIT_FOR(state(0, MEDIA_COMPLETED)); assert(calls == 2 && item(0).attempts == 1);
    assert(call_offset[1]==1024 && call_written[0]+call_written[1]==sizeof payload);
    pass("installer pause aborts/requeues without spending retry budget and resumes"); finish();

    fresh(1); hold_transfer = true; start(); WAIT_FOR(LOAD(slow_started));
    uint64_t t = now_ms(); assert(media_clear()); assert(now_ms() - t < 100);
    WAIT_FOR(media_clear_poll() == 1); assert(state(0, MEDIA_CLEARED));
    assert(access(item(0).path, F_OK)); char part[272]; snprintf(part, sizeof part, "%s.part", item(0).path); assert(access(part, F_OK));
    pass("clear cancels in-flight transfer without main-thread join or partial residue"); finish();

    fresh(1); fail_mode = 1; start(); WAIT_FOR(state(0, MEDIA_ERROR) && item(0).attempts == 3);
    before = calls; svcSleepThread(150000000); assert(calls == 3 && calls == before);
    assert(!media_path_ready(item(0).path));
    pass("offline failure bounded to three attempts, then stable error"); finish();

    fresh(1); fail_mode = 4; start(); WAIT_FOR(state(0, MEDIA_COMPLETED));
    assert(calls == 2 && item(0).attempts == 2);
    pass("short HTTP 200 without Content-Length retried and verified"); finish();

    fresh(1); fail_mode = 5; start(); WAIT_FOR(state(0, MEDIA_ERROR) && item(0).attempts == 3);
    assert(calls == 3 && !media_path_ready(item(0).path) && access(item(0).path, F_OK));
    pass("persistent truncated response never published, attempts bounded"); finish();

    fresh(1); fail_mode = 3;
    char hash[65]; digest(hash);
    json_t *entry = json_pack("{s:{s:s,s:s,s:i}}", "app/video0", "url",
        "https://raw.githubusercontent.com/EstebanPdN/forge.store/store-packs/test.fpk",
        "sha256", hash, "bytes", (int)sizeof payload);
    assert(!json_dump_file(entry, MEDIA_MANIFEST, 0)); json_decref(entry);
    start(); WAIT_FOR(state(0, MEDIA_COMPLETED));
    assert(calls == 2 && !strcmp(call_order[1], "https://github.com/EstebanPdN/forge.store/raw/store-packs/test.fpk"));
    pass("503 retries the same content through the repository URL"); finish();

    fresh(1); fail_mode = 10;
    entry = json_pack("{s:{s:s,s:s,s:i}}", "app/video0", "url",
        "https://raw.githubusercontent.com/EstebanPdN/forge.store/store-packs/test.fpk",
        "sha256", hash, "bytes", (int)sizeof payload);
    assert(!json_dump_file(entry, MEDIA_MANIFEST, 0)); json_decref(entry);
    start(); WAIT_FOR(state(0, MEDIA_COMPLETED));
    assert(calls==8 && item(0).attempts==8 && strstr(call_order[2],"/refs/heads/store-packs/"));
    pass("seven busy responses with bounded backoff, then verified completion"); finish();

    fresh(1); fail_mode = 2; start(); WAIT_FOR(state(0, MEDIA_ERROR)); svcSleepThread(150000000);
    assert(calls == 1 && item(0).attempts == 1 && strstr(item(0).error, "404"));
    pass("permanent HTTP 404 does not spin/retry"); finish();

    fresh(1); bad_payload = true; start(); WAIT_FOR(state(0, MEDIA_ERROR));
    assert(calls == 1 && strstr(item(0).error, "SHA-256") && access(item(0).path, F_OK));
    snprintf(part, sizeof part, "%s.part", item(0).path); assert(access(part, F_OK));
    pass("hash mismatch never publishes; part removed"); finish();

    fresh(1); test_full = true; start(); WAIT_FOR(state(0, MEDIA_ERROR));
    assert(calls == 0 && strstr(item(0).error, "space"));
    pass("SD-full fails before network request"); finish();

    fresh(1); start(); WAIT_FOR(state(0, MEDIA_COMPLETED));
    snprintf(path, sizeof path, "%s", item(0).path); finish();
    FILE *f = fopen(path, "r+b"); assert(f); fputc(99, f); fclose(f);
    calls = 0; start(); WAIT_FOR(state(0, MEDIA_COMPLETED)); assert(calls == 1);
    pass("same-size corrupt cached file is rejected and replaced"); finish();

    fresh(2); start(); WAIT_FOR(state(0, MEDIA_COMPLETED) && state(1, MEDIA_COMPLETED));
    assert(!unlink(item(0).path)); finish(); calls = 0;
    hold_transfer = true; slow_started = 0; start(); WAIT_FOR(LOAD(slow_started));
    assert(state(1, MEDIA_COMPLETED) && calls == 1);
    STORE(hold_transfer, false); WAIT_FOR(state(0, MEDIA_COMPLETED));
    for (int i = 0; i < 30; i++) {
        snprintf(path, sizeof path, MEDIA_CACHE "/old-%d.fvid%s", i, i % 2 ? ".part" : "");
        f = fopen(path, "wb"); assert(f); fclose(f);
    }
    f = fopen(MEDIA_CACHE "/user.part", "wb"); assert(f); fclose(f);
    assert(media_clear()); WAIT_FOR(media_clear_poll() == 1);
    for (int i = 0; i < 30; i++) {
        snprintf(path, sizeof path, MEDIA_CACHE "/old-%d.fvid%s", i, i % 2 ? ".part" : "");
        assert(access(path, F_OK));
    }
    assert(!access(MEDIA_CACHE "/user.part", F_OK));
    pass("cache reused before a stalled request, batched cleanup preserves unrelated partials"); finish();

    fresh(2); media_set_paused(true); start();
    svcSleepThread(30000000); assert(calls == 0 && state(0, MEDIA_QUEUED));
    assert(media_clear()); WAIT_FOR(media_clear_poll() == 1);
    media_retry_all(); media_set_paused(false);
    WAIT_FOR(state(0, MEDIA_COMPLETED) && state(1, MEDIA_COMPLETED));
    assert(calls == 2); pass("pause before start preserved and explicit retry-all resumes cleared entries"); finish();

    fresh(1); hold_transfer = true; start(); WAIT_FOR(LOAD(slow_started));
    assert(!mkdir(MEDIA_CACHE "/blocked.fvid", 0700));
    f = fopen(MEDIA_CACHE "/blocked.fvid/keep", "w"); assert(f); fputs("keep", f); fclose(f);
    assert(media_clear()); WAIT_FOR(media_clear_poll() == -1);
    assert(strstr(media_queue_error(), "could not") && !access(MEDIA_CACHE "/blocked.fvid/keep", F_OK));
    assert(state(0, MEDIA_CLEARED) && !media_path_ready(item(0).path));
    pass("clear reports removal failure without recursively deleting unrelated content"); finish();

    fresh(MEDIA_MAX_ITEMS + 1); start(); assert(media_count() == 0 && strstr(media_queue_error(), "Too many"));
    assert(calls == 0); pass("bounded manifest overflow is explicit error"); finish();
    fresh(1); f = fopen(MEDIA_MANIFEST, "w"); assert(f); fputs("{\"../escape\":{}}", f); fclose(f);
    start(); assert(media_count() == 0 && strstr(media_queue_error(), "key"));
    pass("unsafe manifest path cannot escape cache"); finish();
    printf("%u media queue scenarios passed\n", test_count);
}
