// Real network: installs Forge Mode resources from their sources with the production
// install.c (parallel ranges, .forge parts, decryption, unpacking, SHA-256) into a
// temporary sdmc:, then checks every file. Usage: personal-network MANIFEST.json APP...
#define FORGE_INSTALL_HOST_TEST
#include <stddef.h>
#include "../source/install.c"
#include <assert.h>
static bool path_exists(const char *p) { struct stat st; return !stat(p, &st); }
static void svcSleepThread(u64 ns) {
    struct timespec t = {ns / 1000000000ULL, ns % 1000000000ULL}; nanosleep(&t, NULL);
    if (host_auto_ack) install_poll(NULL);  // the main thread's acknowledgements
}
static bool same_file(const char *path, const char *want) {
    char hex[65]; JobStep st = {0}; bool cancel = false;
    return sha256_file(path, hex, &st, &cancel) && !strcasecmp(hex, want);
}
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    json_t *m = json_load_file(argv[1], 0, NULL);
    assert(m && argc > 2);
    mkdir("sdmc:", 0777); mkdir("sdmc:/3ds", 0777); mkdir(DATA_DIR, 0777); mkdir("sdmc:/vb", 0777);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    int failures = 0;
    for (int a = 2; a < argc; a++) {
        json_t *steps = json_object_get(m, argv[a]);
        if (!json_is_array(steps)) { printf("%-11s not in manifest\n", argv[a]); failures++; continue; }
        Job *j = &jobs[0];
        memset(j, 0, sizeof *j);
        App app = {.id = argv[a]};
        j->app = &app; j->script = json_deep_copy(steps); njobs = 1;
        net_ok = host_auto_ack = true;
        size_t i; json_t *s;
        json_array_foreach(j->script, i, s) { j->steps[i].raw = s; j->steps[i].bytes = true; j->nsteps++; }
        struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
        run(j);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double secs = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        int bad = j->state != JOB_DONE;
        u64 bytes = 0;
        json_array_foreach(steps, i, s) {
            const char *dir = json_string_value(json_object_get(s, "unpackTo"));
            bytes += json_integer_value(json_object_get(s, "size"));
            if (dir) {
                const char *name; json_t *h;
                json_object_foreach(json_object_get(s, "members"), name, h) {
                    char path[600]; snprintf(path, sizeof path, "sdmc:%s%s", dir, name);
                    if (!same_file(path, json_string_value(h))) { if (!bad) printf("  bad member %s\n", path); bad = 1; }
                }
            } else {
                char path[600]; snprintf(path, sizeof path, "sdmc:%s", json_string_value(json_object_get(s, "output")));
                if (!same_file(path, json_string_value(json_object_get(s, "sha256")))) { printf("  bad file %s\n", path); bad = 1; }
            }
        }
        printf("%-11s %s %7.1f MB in %6.1f s (%.1f MB/s)%s%s\n", argv[a], bad ? "FAIL" : "OK  ", bytes / 1048576.0, secs,
               bytes / 1048576.0 / (secs > 0 ? secs : 1), j->error[0] ? " - " : "", j->error);
        failures += bad;
        json_decref(j->script);
    }
    pool_close();
    curl_global_cleanup();
    return failures != 0;
}
