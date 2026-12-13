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
typedef struct { const char *repo, *id; int stars, progress; bool has_stars; json_t *j; } App;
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
