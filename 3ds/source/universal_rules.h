#pragma once
#include <jansson.h>
#include <strings.h>
#include <string.h>
#include <stdbool.h>

// Apply to all three sources: RomFS, the last SD snapshot and a live conversion.
// "3DS" is a family in Universal-DB. Only documented requirements exclude Old.
static inline bool universal_old_ok(json_t *entry) {
    static const char *const new_only[] = {
        "SaturnSH2x2/RSDKv5-Decompilation", "derrekr/srb2_3ds",
        "Memetrix/telegram-3ds", "patausx/descry"
    };
    const char *repo = json_string_value(json_object_get(entry, "repo"));
    if (repo) for (size_t i = 0; i < sizeof new_only / sizeof *new_only; i++)
        if (!strcasecmp(repo, new_only[i])) return false;
    return !json_is_false(json_object_get(json_object_get(entry, "compat"), "o3ds"));
}

static inline const char *udb_string(json_t *obj, const char *key) {
    const char *v = json_string_value(json_object_get(obj,key));
    return v ? v : "";
}

// Two store scripts still point to retired ZIP names. Match the exact known
// layout and release only. Never guess among source, CIA and 3DSX archives.
static inline void universal_archive(json_t *app) {
    json_t *steps = json_object_get(json_object_get(app,"install"),"3dsx");
    json_t *get = json_array_get(steps,0), *extract = json_array_get(steps,1);
    const char *tag = udb_string(json_object_get(json_object_get(app,"releases"),"stable"),"tag");
    if (json_array_size(steps)!=3 || strcmp(udb_string(get,"type"),"downloadUrl") ||
        *udb_string(get,"url") || *udb_string(get,"sha256") ||
        strcmp(udb_string(extract,"type"),"extractFile") ||
        strcmp(udb_string(get,"output"),udb_string(extract,"file"))) return;
    const char *url, *hash;
    int size;
    if (!strcmp(udb_string(app,"repo"),"Mode8fx/blockamok") && !strcmp(tag,"v1.21") &&
        !strcmp(udb_string(get,"repo"),"Mode8fx/BlockamokRemix") &&
        !strcmp(udb_string(get,"match"),"BlockamokRemix-v.*-3ds\\.zip") &&
        !strcmp(udb_string(extract,"input"),"^3ds/BlockamokRemix/BlockamokRemix.3dsx")) {
        url="https://github.com/Mode8fx/blockamok/releases/download/v1.21/BlockamokRemix-v1.2-3dsx.zip";
        hash="fe972c69cae5e6697c7f5336c16bc9352a2df086eb1d3ecb1617b93213c58a00";
        size=1870541;
    } else if (!strcmp(udb_string(app,"repo"),"Raihwy3/Conker3DSRecomp") &&
               !strcmp(tag,"v0.3.2-r3") && !strcmp(udb_string(get,"match"),"conker3dsrecomp.zip") &&
               !strcmp(udb_string(extract,"output"),"/") && !*udb_string(extract,"input")) {
        url="https://github.com/Raihwy3/Conker3DSRecomp/releases/download/v0.3.2-r3/conker-3ds-recomp-v0.3.2-r3.zip";
        hash="86713107e8ec1ea517d9f4eb2d874657ac746b4701a7c34fecfda26a5b91b7dd";
        size=10490462;
        // Keep the archive's readme and licenses out of the SD root.
        if (json_object_set_new(extract,"input",json_string("^3ds/ConkerRecomp")) ||
            json_object_set_new(extract,"output",json_string("/3ds/ConkerRecomp")) ||
            json_object_set_new(extract,"creates",json_pack("[{s:s,s:i},{s:s,s:i}]",
                "path","/3ds/ConkerRecomp/ConkerRecomp.3dsx","size",23956520,
                "path","/3ds/ConkerRecomp/ConkerRecomp.smdh","size",14016))) goto failed;
    } else return;
    if (json_object_set_new(get,"size",json_integer(size)) ||
        json_object_set_new(get,"sha256",json_string(hash)) ||
        json_object_set_new(get,"url",json_string(url))) goto failed;
    return;
failed:
    json_object_set_new(app,"nativeUnsupported",json_true());
}

// These URLs move under the same name. Resolve them at installation time
// instead of enforcing the snapshot's length on a different binary.
static inline bool universal_moving_asset(json_t *step, const char *url) {
    static const char continuous[] = "https://github.com/isledecomp/isle-portable/releases/download/continuous/";
    static const char latest[] = "https://github.com/RocketRobz/NTR_Forwarder/releases/latest/download/";
    const char *repo;
    if (!strncmp(url, continuous, sizeof continuous - 1)) {
        repo = "isledecomp/isle-portable";
        if (json_object_set_new(step,"releaseTag",json_string("continuous"))) return false;
    } else if (!strncmp(url, latest, sizeof latest - 1)) {
        repo = "RocketRobz/NTR_Forwarder";
    } else return true;
    const char *name = strrchr(url,'/') + 1;
    return *name && !json_object_set_new(step,"match",json_string(name)) &&
           !json_object_set_new(step,"exact",json_true()) &&
           !json_object_set_new(step,"repo",json_string(repo)) &&
           !json_object_set_new(step,"url",json_string(""));
}

static inline void universal_prepare(json_t *app, size_t max_steps) {
    universal_archive(app);
    const char *format; json_t *steps;
    json_object_foreach(json_object_get(app, "install"), format, steps) {
        if (json_array_size(steps) > max_steps)
            json_object_set_new(app, "nativeUnsupported", json_true());
        size_t i; json_t *step;
        json_array_foreach(steps, i, step) {
            if (strcmp(udb_string(step,"type"),"downloadUrl")) continue;
            const char *url = udb_string(step,"url");
            if (!strcmp(url,"http://nawiasdev.eu/tasmanquest/TasmanQuest.3dsx")) {
                if (json_object_set_new(step,"url",json_string("https://nawiasdev.eu/tasmanquest/TasmanQuest.3dsx")))
                    json_object_set_new(app,"nativeUnsupported",json_true());
            } else if (*url && strncmp(url,"https://",8)) {
                json_object_set_new(app,"nativeUnsupported",json_true());
            } else if (!*udb_string(step,"sha256")) {
                if (!universal_moving_asset(step,url))
                    json_object_set_new(app,"nativeUnsupported",json_true());
                url = udb_string(step,"url");
                // These fixed URLs have incorrect lengths in the upstream index.
                if (!strcmp(url,"https://github.com/LukeZGD/DDLC-LOVE/releases/download/v1.1.9/DDLC-3DS.zip"))
                    json_object_set_new(step,"size",json_integer(68107472));
                if (!strcmp(url,"https://github.com/LukeZGD/DDLC-LOVE/releases/download/v1.1.9/DDLC-3DS.cia"))
                    json_object_set_new(step,"size",json_integer(71181248));
            }
        }
    }
}
