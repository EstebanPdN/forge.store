"""Test slot scheduling and merge against the production C sources, without libctru."""
import pathlib, subprocess, tempfile, sys
root = pathlib.Path(__file__).resolve().parents[1]
shim = r'''
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "live_release.h"
#include "port_downloads.h"
typedef unsigned u32;
typedef struct {const char *repo; json_t *j; bool has_downloads; json_int_t downloads;} App;
static App APPS[3];
static int BUILTIN_APPS=3, requests, ttl, refreshes;
static float NOW;
static char path[256];
static bool installing;
static const char *reply, *failure;
static bool install_active(void){return installing;}
static bool reader_slot_busy(int slot){assert(slot==4);return false;}
static bool reader_request_slot_ttl(int slot,const char *p,bool raw,u32 age){
    assert(slot==4 && !raw);requests++;ttl=age;strcpy(path,p);return true;
}
static char *reader_take_slot(int slot,char *error,size_t n){
    assert(slot==4);error[0]=0;if(!reply)return NULL;
    if(failure){snprintf(error,n,"%s",failure);failure=NULL;}
    char *result=strdup(reply);reply=NULL;return result;
}
static void app_refresh_updated(App *app){refreshes++;}
'''
tests = r'''
static json_t *download_row(int id, int count) {
    return json_pack("{s:i,s:s,s:b,s:b,s:[{s:s,s:s,s:i}]}",
        "id",id,"tag_name","v1.0","prerelease",id%2,"draft",0,
        "assets","state","uploaded","name","game.cia","download_count",count);
}
static void check_downloads(void) {
    char formatted[24];
    format_downloads(formatted,0);assert(!strcmp(formatted,"0"));
    format_downloads(formatted,144164);assert(!strcmp(formatted,"144,164"));
    format_downloads(formatted,PORT_COUNT_MAX);assert(!strcmp(formatted,"9,007,199,254,740,991"));
    json_t *rows=json_array(), *entry;
    for(int i=1;i<=12;i++)json_array_append_new(rows,download_row(i,2));
    entry=json_array_get(rows,1);
    json_object_set_new(entry,"draft",json_true());
    json_t *files=json_object_get(json_array_get(rows,0),"assets");
    json_array_append_new(files,json_pack("{s:s,s:s,s:i}","name","QR.png","state","uploaded","download_count",35));
    json_array_append_new(files,json_pack("{s:s,s:s,s:i}","name","SUMS.txt","state","uploaded","download_count",6));
    json_array_append_new(files,json_pack("{s:s,s:s,s:i}","name","beta.3dsx","state","starter","download_count",999));
    App *pinned=&APPS[1];
    pinned->has_downloads=true;pinned->downloads=90;
    json_t *copy=json_deep_copy(pinned->j);
    NOW=3000;next_at=limited_until=0;
    catalog_sync_refresh(pinned);
    assert(!catalog_sync_pump() && waiting_app==1 && !strstr(path,"&page="));
    char *first=json_dumps(rows,0);
    reply=first;
    assert(!catalog_sync_pump() && continuation==1 && pinned->downloads==90);
    NOW+=2;installing=true;catalog_sync_pump();assert(waiting_app<0);
    installing=false;catalog_sync_pump();assert(waiting_app==1 && strstr(path,"&page=2"));
    json_t *last=json_array();
    json_array_append(last,json_array_get(rows,0)); // repeated release
    json_array_append_new(last,download_row(13,5));
    char *end=json_dumps(last,0);reply=end;
    assert(!catalog_sync_pump() && pinned->downloads==68);
    assert(json_equal(copy,pinned->j));
    free(end);json_decref(last);
    // A duplicate full page, invalid count or incomplete request cannot replace the total.
    for(int i=0;i<4;i++){
        NOW+=3;catalog_sync_refresh(pinned);catalog_sync_pump();
        assert(waiting_app==1);
        reply=first;catalog_sync_pump();
        NOW+=2;catalog_sync_pump();assert(waiting_app==1);
        if(i==0)reply=first;
        if(i==1){reply="[]";failure="Stale cache";}
        if(i==2)reply="[{}]";
        if(i==3){reply="[]";failure="GitHub: retry later";}
        catalog_sync_pump();assert(pinned->downloads==68 && continuation<0);
    }
    json_array_clear(rows);json_array_append_new(rows,download_row(42,-1));
    PortDownloads t={0};assert(!download_page(&t,rows));
    free(first);json_decref(rows);json_decref(copy);
    puts("PASS: full public asset totals, QR, extras, drafts, paging, duplicates, interruption and pinning");
}

int main(int argc,char **argv){
    json_t *app=json_load_file(argv[1],0,NULL),*list=json_load_file(argv[2],0,NULL);
    assert(app && list);
    APPS[0]=(App){"fixture/first",json_deep_copy(app)};
    APPS[1]=(App){"fixture/pinned",json_deep_copy(app)};
    json_object_set_new(APPS[1].j,"releasePinned",json_true());
    APPS[2]=(App){json_string_value(json_object_get(app,"repo")),app};
    assert(!catalog_sync_pump() && requests==1 && ttl==300);
    catalog_sync_refresh(&APPS[2]);
    assert(!catalog_sync_pump() && requests==1);
    installing=true;reply="[]";assert(!catalog_sync_pump() && requests==1);
    installing=false;assert(!catalog_sync_pump() && requests==2 && ttl==1);
    assert(strstr(path,APPS[2].repo));
    char *body=json_dumps(list,JSON_COMPACT);reply=body;
    assert(catalog_sync_pump() && refreshes==1);free(body);
    json_t *stable=json_object_get(json_object_get(app,"releases"),"stable");
    assert(!strcmp(json_string_value(json_object_get(stable,"tag")),"v1.1"));
    json_t *cia=json_object_get(json_object_get(stable,"assets"),"cia");
    assert(json_integer_value(json_object_get(cia,"size"))==16339392);
    assert(!strcmp(json_string_value(json_object_get(cia,"sha256")),
           "d837ff75c24c35e39f7fdfe8217f43c003d899c4b6ef9bc6312346245992318f"));
    assert(!json_object_get(stable,"ciaVersion"));
    catalog_sync_refresh(&APPS[1]);assert(priority_app<0);
    NOW=2;catalog_sync_pump();assert(requests==3 && waiting_app==2);
    reply="[]";catalog_sync_pump();NOW=1799;catalog_sync_pump();assert(requests==3);
    NOW=1800;catalog_sync_pump();assert(requests==4 && waiting_app==0);
    // An offline fallback is not evidence that a release was withdrawn.
    body=json_dumps(list,JSON_COMPACT);reply=body;failure="Stale cache";
    assert(!catalog_sync_pump() && refreshes==1);
    free(body);
    NOW=1802;assert(!catalog_sync_pump() && waiting_app==2);
    reply="[]";failure="GitHub: retry later";
    assert(!catalog_sync_pump() && limited_until==NOW+600);
    check_downloads();
    json_decref(list);for(int i=0;i<3;i++)json_decref(APPS[i].j);
    puts("PASS: Twilight v1.0 -> v1.1, digest, detail priority, install deferral, pinned entries, 30-minute cycle");
}
'''
import json
with tempfile.TemporaryDirectory() as tmp:
    p = pathlib.Path(tmp)
    code = (root/'source/catalog_sync.c').read_text()
    (p/'test.c').write_text(shim+code[code.index('// Slot 4'):]+tests)
    flags = ['clang','-std=gnu11','-I/opt/homebrew/include','-L/opt/homebrew/lib','-I'+str(root/'source'),
             '-fsanitize=address,undefined',str(root/'source/live_release.c'),'-ljansson']
    subprocess.run(flags+[str(p/'test.c'),'-o',str(p/'test')],check=True)
    if len(sys.argv)==3:
        inputs=sys.argv[1:]
    else:
        meta=json.loads((root.parent/'assets/reader-data/manifest.json').read_text())
        item=next(r for r in meta['responses'] if r['url'].endswith('/twilight-princess-3d/releases?per_page=12'))
        releases=json.loads((root.parent/item['file']).read_bytes()[20:])
        by_tag={r['tag_name']:r for r in releases}
        assets={k:dict(name=n,size=1) for k,n in [('cia','Twilight-Princess-3D-v1.0.cia'),('sums','SHA256SUMS.txt')]}
        app=dict(repo='EstebanPdN/twilight-princess-3d',releases=dict(stable=dict(tag='v1.0',date='2026-12-24',assets=assets,ciaVersion=1024)))
        (p/'app').write_text(json.dumps(app))
        (p/'releases').write_text(json.dumps([by_tag['v1.1'],by_tag['v1.0']]))
        inputs=[p/'app',p/'releases']
    subprocess.run([p/'test',*inputs],check=True)
    subprocess.run(flags+[str(root/'tests/live-release-test.c'),'-o',str(p/'merge')],check=True)
    subprocess.run([p/'merge'],check=True)
