#!/usr/bin/env python3
"""Run the production catalog scheduler, star queries and FAT cache on a temporary SD."""
import pathlib, subprocess, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
src = (root/'source/catalog_remote.c').read_text()
# Replace libctru and HTTPS. Keep the production handoff, parsing, clock and cache.
core = src[src.index('#include <time.h>'):src.index('typedef struct { char *data;')]
core += src[src.index('static bool stopped('):src.index('static size_t receive(')]
core += src[src.index('static json_t *parse('):src.index('// One bounded HTTPS')]
core += 'static char *fetch(const char *, size_t *);\n'
core += src[src.index('// The remote worker owns'):]
shim = r'''
#include <assert.h>
#include <stdlib.h>
#include <jansson.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "reader_cache.c"
FILE *asset_fopen(const char *p) { return fopen(p,"rb"); }
#define MAX_APPS 512
#define DATA_DIR "."
#define CUR_THREAD_HANDLE 0
typedef int s32;
typedef bool Thread;
typedef struct { const char *repo, *id, *folder; bool needs_rom, needs_data; int stars, progress, icon; bool has_stars; json_t *j; } App;
static App APPS[MAX_APPS];
static int BUILTIN_APPS;
static json_t *CATALOG;
static float NOW;
static bool busy, hold, fail_start, offline;
static int queries, catalog, generation;
static void bg_wait(void){}
static void *install_active(void){return busy ? &busy : NULL;}
static bool install_busy(App *app){return busy;}
static void app_refresh_updated(App *app){}
static void svcGetThreadPriority(int *p,int h){}
static bool thread_done(Thread *t){if(hold)return false;*t=false;return true;}
static bool thread_reap(Thread *t){return thread_done(t);}
static Thread threadCreate(void (*fn)(void*),void *arg, int stack, int priority, int cpu, bool detached){
    if(fail_start)return false;
    fn(arg);return true;
}
'''
catalog = (root/'source/catalog.c').read_text()
shim += catalog[catalog.index('static bool sd_path(const char *p, char *out'):catalog.index('static bool nonempty_file(')]
shim += catalog[catalog.index('bool app_requirement_path('):catalog.index('bool app_requirement_trusted(')]
tests = r'''
static char *fetch(const char *url, size_t *n) {
    if(!strcmp(url,URL)){catalog++;return NULL;}
    if(!strcmp(url,SITE))return NULL;
    queries++;
    if(offline)return NULL;
    json_t *items=json_array();
    const char *at=url;
    while((at=strstr(at,"+repo:"))){
        at+=6;char repo[160];size_t k=strcspn(at,"+");assert(k<sizeof repo);
        memcpy(repo,at,k);repo[k]=0;
        int idx=-1;
        for(int i=0;i<BUILTIN_APPS;i++)if(!strcmp(stars_repo(APPS[i].j),repo))idx=i;
        assert(idx>=0);
        json_array_insert_new(items,0,json_pack("{s:s,s:i,s:b}","full_name",repo,
            "stargazers_count",idx+generation,"private",0));
    }
    assert(json_array_size(items)>0&&json_array_size(items)<=STAR_BATCH);
    json_t *obj=json_pack("{s:o}","items",items);
    char *body=json_dumps(obj,JSON_COMPACT);json_decref(obj);*n=strlen(body);return body;
}
int main(int argc,char **argv){
    json_t *data=json_load_file(argv[1],0,NULL);
    assert(data);CATALOG=data;
    size_t i;json_t *app;
    json_array_foreach(json_object_get(data,"apps"),i,app){
        const char *repo=json_string_value(json_object_get(app,"repo"));
        if(!repo)continue;
        App *a=&APPS[BUILTIN_APPS++];a->j=app;a->repo=repo;
        a->stars=99;a->has_stars=true;
        assert(star_repo_valid(stars_repo(a->j)));
    }
    // An older same-day catalog must not replace a live release or its install plan.
    App *target=&APPS[0]; target->id="fixture";
    json_t *saved=target->j;
    target->j=json_loads("{\"id\":\"fixture\",\"folder\":\"/new/\",\"releases\":{\"stable\":{\"tag\":\"v1.1\",\"date\":\"2026-12-25\",\"publishedAt\":\"2026-12-25T20:00:00Z\",\"ciaVersion\":1045,\"assets\":{\"cia\":{\"sha256\":\"abc\"}}}}}",0,NULL);
    json_t *remote=json_loads("{\"apps\":[{\"id\":\"fixture\",\"install\":{\"cia\":[{}]},\"releases\":{\"stable\":{\"tag\":\"v1.0\",\"date\":\"2026-12-25\",\"publishedAt\":\"2026-12-25T10:00:00Z\",\"assets\":{}}}}]}",0,NULL);
    assert(target->j && remote && !apply(remote));
    json_t *entry=json_array_get(json_object_get(remote,"apps"),0);
    json_object_del(json_object_get(entry,"releases"),"stable");
    assert(!apply(remote) && !json_object_get(target->j,"install"));
    json_t *same=json_deep_copy(json_object_get(target->j,"releases"));
    json_object_del(json_object_get(same,"stable"),"ciaVersion");
    json_object_set_new(entry,"releases",same);
    json_object_set_new(entry,"folder",json_string("/old/"));
    apply(remote);
    assert(!json_object_get(target->j,"install"));
    assert(json_integer_value(json_object_get(json_object_get(json_object_get(target->j,"releases"),"stable"),"ciaVersion"))==1045);
    json_decref(remote);json_decref(target->j);target->j=saved;target->id=NULL;
    // Reproduce the beta-to-stable rename with the shipped catalog, and keep
    // the app alive past disposal of the remote response.
    json_array_foreach(json_object_get(data,"apps"),i,app) {
        if(strcmp(json_string_value(json_object_get(app,"id")),"dusklight")) continue;
        target->id="dusklight";target->needs_rom=true;
        target->j=json_loads("{\"folder\":\"/3ds/DuskLight/\",\"requires\":[{\"id\":\"data\",\"path\":\"/3ds/DuskLight/zelda.twilight\"}],\"releases\":{\"experimental\":{\"tag\":\"beta-03\",\"date\":\"2026-12-13\"}}}",0,NULL);
        json_object_set_new(target->j,"repo",json_string("EstebanPdN/dusklight-3ds"));
        json_t *original=CATALOG;
        CATALOG=json_pack("{s:[o]}","apps",target->j);
        json_t *latest=json_deep_copy(app);
        remote=json_pack("{s:[o]}","apps",latest);
        busy=true;assert(!apply(remote));busy=false;
        assert(!json_object_get(json_object_get(target->j,"releases"),"stable"));
        assert(apply(remote));json_decref(remote);
        assert(target->needs_data && !target->needs_rom && !strcmp(target->folder,"/3ds/zeldatp/"));
        json_t *req=json_array_get(json_object_get(target->j,"requires"),0);
        char full[256];assert(app_requirement_path(req,full,sizeof full));
        assert(!strcmp(full,"sdmc:/3ds/zeldatp/data.twilight"));
        json_t *snapshot=json_deep_copy(target->j);
        latest=json_deep_copy(app);remote=json_pack("{s:[o]}","apps",latest);
        json_object_set_new(latest,"folder",json_string("/3ds/DuskLight/"));
        json_object_set_new(json_array_get(json_object_get(latest,"requires"),0),"path",json_string("/3ds/DuskLight/zelda.twilight"));
        assert(!apply(remote) && json_equal(snapshot,target->j));
        json_object_del(latest,"requires");
        assert(!apply(remote) && json_equal(snapshot,target->j));
        json_decref(remote);
        latest=json_deep_copy(app);remote=json_pack("{s:[o]}","apps",latest);
        req=json_array_get(json_object_get(latest,"requires"),0);
        json_t *rule=json_array_get(json_object_get(req,"detect"),0);
        json_object_set_new(rule,"dir",json_string("/3ds/DuskLight/"));
        assert(!apply(remote) && json_equal(snapshot,target->j));
        json_object_set_new(rule,"dir",json_string("/3ds/zeldatp/"));
        json_object_set_new(rule,"names",json_pack("[s]","zelda.twilight"));
        assert(!apply(remote) && json_equal(snapshot,target->j));
        json_object_set_new(rule,"names",json_pack("[s]","data.twilight"));
        json_object_set_new(req,"format",json_string("3dsx"));
        assert(!apply(remote) && json_equal(snapshot,target->j));
        json_object_del(req,"format");
        json_t *steps=json_object_get(json_object_get(latest,"install"),"cia");
        json_array_append_new(steps,json_pack("{s:s,s:s}","type","deleteFile","file","/3ds/zeldatp/data.twilight"));
        assert(!apply(remote) && json_equal(snapshot,target->j));
        json_object_del(latest,"install");
        json_object_set_new(json_object_get(json_object_get(latest,"releases"),"stable"),"tag",json_string("v9"));
        assert(!apply(remote) && json_equal(snapshot,target->j));
        json_decref(snapshot);json_decref(remote);json_decref(CATALOG);CATALOG=original;
        target->j=saved;target->id=NULL;target->folder=NULL;break;
    }
    assert(app);
    // A valid-looking id from another repository cannot take over a card.
    // The historical DuskLight repo is an explicit exception in either direction.
    target->id="dusklight";target->j=json_deep_copy(app);
    json_t *candidate=json_deep_copy(app);
    remote=json_pack("{s:[o]}","apps",candidate);
    json_t *release=json_object_get(json_object_get(candidate,"releases"),"stable");
    json_object_set_new(release,"tag",json_string("v99.0-test"));
    json_object_set_new(candidate,"repo",json_string("unrelated/project"));
    json_object_set(candidate,"starsRepo",json_object_get(app,"repo"));
    assert(!apply(remote) && json_equal(target->j,app));
    json_object_set_new(candidate,"repo",json_string("EstebanPdN/dusklight-3ds"));
    json_t *payloads=json_object_get(release,"assets");
    json_t *file=json_incref(json_object_get(payloads,"cia"));
    json_object_del(payloads,"cia");
    assert(!apply(remote) && json_equal(target->j,app));
    json_object_set_new(payloads,"cia",file);
    assert(apply(remote));
    json_decref(remote);
    json_t *channels=json_object_get(target->j,"releases");
    json_t *beta=json_deep_copy(json_object_get(channels,"stable"));
    json_object_set_new(beta,"tag",json_string("nightly-2.1"));
    json_object_set_new(beta,"publishedAt",json_string("2026-12-26T20:00:00Z"));
    json_object_set_new(channels,"experimental",beta);
    candidate=json_deep_copy(target->j);
    remote=json_pack("{s:[o]}","apps",candidate);
    json_t *old=json_deep_copy(remote);
    json_object_del(json_object_get(candidate,"releases"),"experimental");
    json_object_set_new(candidate,"withdrawnExperimental",json_pack("{s:s,s:s}","tag","nightly-2.1","publishedAt","2026-12-26T20:00:00Z"));
    assert(apply(remote) && !json_object_get(channels,"experimental"));
    json_decref(remote);
    assert(!apply(old) && !json_object_get(channels,"experimental"));
    beta=json_object_get(json_object_get(json_array_get(json_object_get(old,"apps"),0),"releases"),"experimental");
    json_object_set_new(beta,"publishedAt",json_string("2026-12-27T20:00:00Z"));
    assert(apply(old) && json_object_get(channels,"experimental"));
    json_decref(old);json_decref(target->j);target->j=saved;target->id=NULL;target->folder=NULL;
    assert(!star_repo_valid("abc/test+repo:foreign")&&!star_repo_valid("a/b/c"));
    assert(BUILTIN_APPS>9);
    busy=true;catalog_remote_pump(true);assert(!worker && !stars);
    busy=false;fail_start=true;catalog_remote_pump(true);assert(!worker && !stars);
    fail_start=false;NOW=5;catalog_remote_pump(true);catalog_remote_pump(true);
    assert(catalog==1 && !queries);
    int original=APPS[0].stars;hold=true;catalog_remote_pump(true);assert(worker && stars && APPS[0].stars==original);
    hold=false;catalog_remote_pump(true);assert(!worker && !stars);
    int batches=queries;assert(batches>0);
    for(int k=0;k<BUILTIN_APPS;k++)assert(APPS[k].stars==k);
    NOW+=1799;catalog_remote_pump(true);assert(queries==batches);
    generation=20;NOW++;catalog_remote_pump(true);catalog_remote_pump(true);
    assert(queries==2*batches && APPS[0].stars==20);
    // Restart without a network. A failed fetch must not erase the cache.
    APPS[0].stars=88;from_cache_done=false;next_at=stars_at=0;offline=true;
    catalog_remote_pump(true);assert(APPS[0].stars==20);
    catalog_remote_pump(true);catalog_remote_pump(true);assert(APPS[0].stars==20);
    const char *names[]={"a/b","e/f","g/h","i/j","k/l"};
    json_t *map=json_pack("{s:i,s:i}","a/b",12,"e/f",42);
    json_t *page=json_loads("{\"items\":[{\"full_name\":\"E/F\",\"stargazers_count\":0,\"private\":false},"
       "{\"full_name\":\"a/b\",\"stargazers_count\":-1,\"private\":false},"
       "{\"full_name\":\"g/h\",\"stargazers_count\":2147483648,\"private\":false},"
       "{\"full_name\":\"i/j\",\"stargazers_count\":42,\"private\":true},"
       "{\"full_name\":\"o/p\",\"stargazers_count\":7,\"private\":false}]}",0,NULL);
    assert(star_merge(map,names,5,page)==1 && json_integer_value(json_object_get(map,"e/f"))==0);
    assert(json_object_size(map)==2 && json_integer_value(json_object_get(map,"a/b"))==12);
    json_decref(page);json_decref(map);catalog_remote_exit();json_decref(data);
    printf("PASS: %d repos, %d requests, 30 minute refresh, worker handoff, offline restart, malformed counts\n",BUILTIN_APPS,batches);
}
'''
with tempfile.TemporaryDirectory(prefix='forge-stars-') as temp:
    p=pathlib.Path(temp)
    (p/'test.c').write_text(shim+core+tests)
    subprocess.run(['clang','-std=gnu11','-O1','-Wall','-Werror','-Wno-unused-parameter',
                    '-fsanitize=address,undefined','-I'+str(root/'source'),'-I/opt/homebrew/include',
                    '-L/opt/homebrew/lib',str(p/'test.c'),'-ljansson','-lz','-o',str(p/'test')],check=True)
    subprocess.run([str(p/'test'),str(root/'romfs/catalog.json')],cwd=p,check=True)
