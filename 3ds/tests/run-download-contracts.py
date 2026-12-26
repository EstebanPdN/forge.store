"""Production download rules, Old/New format matrix and bounded retry schedulers.

Pass the optional path of a native converted Universal-DB array to check the live
catalog as well. No network, real SD, title service or private manifest needed.
"""
from pathlib import Path
import subprocess, tempfile, sys
base=Path(__file__).resolve().parents[1]
src=base/'source'
pre=(src/'github_prefetch.c').read_text()
sync=(src/'universal_sync.c').read_text()
head=r'''
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include "universal_rules.h"
#include "install_rules.h"
typedef int s32;
typedef void *Thread;
#define CUR_THREAD_HANDLE 0
static float NOW;
static struct {bool universal;} S;
static int launches;
static bool deny, busy;
static void svcGetThreadPriority(s32 *p, int h){*p=0x30;}
static Thread threadCreate(void (*fn)(void *), void *arg, int stack, int priority, int core, bool detached) {
    launches++;return deny ? NULL : &launches;
}
static int threadJoin(Thread t,int timeout){return 0;}
static void threadFree(Thread t){}
static void run(void *unused){}
static bool catalog_apply_universal(json_t *a){return a && json_array_size(a);}
static void *install_active(void){return busy?&busy:NULL;}
'''
prefetch=r'''
static struct {const char *repo;} APPS[128];
static int BUILTIN_APPS=128;
''' + pre[pre.index('static Thread worker;'):pre.index('static bool interrupted(')]+pre[pre.index('void github_prefetch_start('):pre.index('void github_prefetch_pause(')] +r'''
int main(void){
 char names[128][20];
 for(int i=0;i<128;i++){snprintf(names[i],20,"example/r%d",i);APPS[i].repo=names[i];}
 deny=true;
 for(int i=0;i<400;i++){NOW=i*30;github_prefetch_start();github_prefetch_start();assert(repo_count==128);}
 assert(launches==400);
 deny=false;NOW+=30;github_prefetch_start();assert(launches==401 && worker);
 github_prefetch_start();assert(launches==401);
 puts("PASS: 400 low-memory launches, bounded prefetch list, one worker on recovery");
}
'''
scheduler=sync[sync.index('static float retry_at;'):sync.index('typedef struct {char *data;')]+sync[sync.index('static bool stopped('):sync.index('static size_t receive(')]+sync[sync.index('bool universal_sync_pump('):sync.index('void universal_sync_stop(')]+r'''
int main(void){
 assert(!universal_sync_pump(true) && !launches);
 S.universal=true;deny=true;assert(!universal_sync_pump(true) && launches==1);
 deny=false;NOW=29;universal_sync_pump(true);assert(launches==1);
 NOW=30;busy=true;universal_sync_pump(true);assert(launches==1);
 busy=false;universal_sync_pump(true);assert(launches==2);
 ready=true;assert(!universal_sync_pump(true));NOW=149;universal_sync_pump(true);assert(launches==2);
 NOW=150;universal_sync_pump(true);assert(launches==3);
 ready=true;result=json_pack("[{}]");
 assert(!universal_sync_pump(false) && worker);
 assert(universal_sync_pump(true) && applied);
 NOW=1000;assert(!universal_sync_pump(true) && launches==3);
 puts("PASS: disabled, memory error, network loss, deferred result and recovery");
}
'''
matrix=r'''
static int check(json_t *list,bool universal,bool bundled){
 size_t i;json_t *app;int eligible[2][2]={{0}},restricted=0,unsupported=0,seen=0;
 json_array_foreach(list,i,app) {
    const char *id=udb_string(app,"id");
    if (json_is_true(json_object_get(app,"hidden"))) continue;
    if (universal) universal_prepare(app,64);
    bool old=universal?universal_old_ok(app):!json_is_false(json_object_get(json_object_get(app,"compat"),"o3ds"));
    json_t *plans=json_object_get(app,"install"),*rels=json_object_get(app,"releases");
    if(!old)restricted++;
    if(!strcmp(id,"udb-moonlight-streaming-client"))assert(old);
    if(!strcmp(id,"udb-sonic-mania")||!strcmp(id,"udb-sonic-robo-blast-2")||
       !strcmp(id,"udb-descry")||!strcmp(id,"udb-aahead-unofficial-telegram")){
       assert(!old);seen++;
    }
    if(!strcmp(id,"dusklight")||!strcmp(id,"worms")||!strcmp(id,"doom"))assert(!old);
    if(!strcmp(id,"gd3ds")) assert(!json_object_get(rels,"experimental"));
    if(json_is_true(json_object_get(app,"nativeUnsupported"))){unsupported++;continue;}
    const char *channel;json_t *release;
    json_object_foreach(rels,channel,release) {
        const char *format;json_t *steps;
        json_object_foreach(plans,format,steps) {
            bool cia=!strcmp(format,"cia");assert(cia||!strcmp(format,"3dsx"));
            assert(json_array_size(steps)>0&&json_array_size(steps)<=64);
            bool download=false;
            size_t n; json_t *op;
            json_array_foreach(steps,n,op){
                const char *type=udb_string(op,"type");
                if(!strcmp(type,"downloadRelease")){
                    assert(json_is_object(json_object_get(json_object_get(release,"assets"),udb_string(op,"asset"))));download=true;
                }
                if(!strcmp(type,"downloadUrl")){
                    const char *url=udb_string(op,"url");
                    assert(!strncmp(url,"https://",8)||(!*url&&*udb_string(op,"repo")&&*udb_string(op,"match")));
                    if(!strcmp(id,"udb-blockamok-remix") && !strcmp(udb_string(release,"tag"),"v1.21"))
                        assert(strstr(url,"-3dsx.zip")&&strlen(udb_string(op,"sha256"))==64);
                    if(!strcmp(id,"udb-conker-3ds-recomp")&&!cia&&!strcmp(udb_string(release,"tag"),"v0.3.2-r3"))
                        assert(strstr(url,"/conker-3ds-recomp-v0.3.2-r3.zip")&&strlen(udb_string(op,"sha256"))==64);
                    download=true;
                }
            }
            assert(download);
            for(int model=0;model<2;model++){
                bool format_ok=cia||model||!json_is_false(json_object_get(json_object_get(app,"compat"),"o3ds3dsx"));
                bool ok=format_ok&&install_model_matches(model,old,release);
                if(ok)eligible[model][cia]++;
                if(!strcmp(id,"starhaven")&&!model&&!cia)assert(!ok);
                if(!strcmp(id,"starwing"))assert(ok);
                if(!strcmp(id,"dusklight"))assert(ok==model);
            }
        }
    }
 }
 if(universal && bundled)assert(seen==4);
 printf("PASS: %zu entries, %d New-only, %d unsupported, eligible channel/formats Old CIA=%d 3DSX=%d, New CIA=%d 3DSX=%d\n",
        json_array_size(list),restricted,unsupported,eligible[0][1],eligible[0][0],eligible[1][1],eligible[1][0]);
 return 0;
}
int main(int argc,char **argv){
 for(int i=1;i<argc;i++){
    json_t *data=json_load_file(argv[i],JSON_REJECT_DUPLICATES,NULL);assert(data);
    check(i==3?data:json_object_get(data,"apps"),i>1,i==2);json_decref(data);
 }
}
'''
with tempfile.TemporaryDirectory() as tmp:
    for name,code in [('prefetch',prefetch),('sync',scheduler),('matrix',matrix)]:
        p=Path(tmp)/name
        p.with_suffix('.c').write_text(head+code)
        subprocess.run(['clang','-std=gnu11','-O1','-fsanitize=address,undefined','-I'+str(src),
                        '-I/opt/homebrew/include','-L/opt/homebrew/lib',p.with_suffix('.c'),'-ljansson','-o',p],check=True)
        args=[base/'romfs/catalog.json',base/'romfs/universal.json',*sys.argv[1:]] if name=='matrix' else []
        subprocess.run([p,*args],check=True)
