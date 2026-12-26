#include "../source/live_release.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static const char *str(json_t *j,const char *key){return json_string_value(json_object_get(j,key));}
static json_t *base(void){return json_loads("{\"releases\":{\"stable\":{\"tag\":\"v4.0\",\"date\":\"2026-11-01\",\"assets\":{\"cia\":{\"name\":\"game-v4.0.cia\",\"size\":10,\"url\":\"https://example.com/v4.0/game-v4.0.cia\",\"sha256\":\"OLD\"},\"sums\":{\"name\":\"SHA256SUMS.txt\",\"size\":1}}}}}",0,NULL);}
static json_t *live(const char *tag,bool pre,const char *date){
    char name[128];snprintf(name,sizeof name,"game-%s.cia",tag);
    return json_pack("{s:s,s:b,s:s,s:[{s:s,s:i,s:s},{s:s,s:i}]}","tag_name",tag,"prerelease",pre,"published_at",date,"assets","name",name,"size",20,"digest","sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","name","SHA256SUMS.txt","size",2);
}
int main(void){
    json_t *app=base(),*rels=json_array();assert(app);json_array_append_new(rels,live("v4.0.1",false,"2026-11-08T00:00:00Z"));
    assert(live_release_merge(app,rels));json_t *stable=json_object_get(json_object_get(app,"releases"),"stable"),*cia=json_object_get(json_object_get(stable,"assets"),"cia");
    assert(!strcmp(str(stable,"tag"),"v4.0.1")&&!strcmp(str(cia,"name"),"game-v4.0.1.cia"));assert(!strcmp(str(cia,"url"),"https://example.com/v4.0.1/game-v4.0.1.cia"));assert(strlen(str(cia,"sha256"))==64);assert(!live_release_merge(app,rels));json_decref(app);json_decref(rels);
    app=base();rels=json_array();json_t *r=live("v5.0",false,"2026-11-09T00:00:00Z");json_array_remove(json_object_get(r,"assets"),1);json_array_append_new(rels,r);assert(!live_release_merge(app,rels));assert(!strcmp(str(json_object_get(json_object_get(app,"releases"),"stable"),"tag"),"v4.0"));json_decref(rels);
    rels=json_array();json_array_append_new(rels,live("store-media-v1",false,"2026-11-10"));r=live("v9.0",false,"2026-11-10");json_object_set_new(r,"draft",json_true());json_array_append_new(rels,r);assert(!live_release_merge(app,rels));json_decref(rels);
    rels=json_array();json_array_append_new(rels,live("v4.1-E1",true,"2026-11-09T00:00:00Z"));assert(live_release_merge(app,rels));assert(json_object_get(json_object_get(app,"releases"),"experimental"));json_decref(rels);json_decref(app);
    app=base();rels=json_array();json_array_append_new(rels,live("v3.0-pre",true,"2026-10-01"));assert(!live_release_merge(app,rels));json_decref(rels);
    rels=json_array();r=live("v5.0",false,"2026-11-09");json_object_del(json_array_get(json_object_get(r,"assets"),0),"digest");json_array_append_new(rels,r);assert(live_release_merge(app,rels));stable=json_object_get(json_object_get(app,"releases"),"stable");cia=json_object_get(json_object_get(stable,"assets"),"cia");assert(!json_object_get(cia,"sha256"));json_decref(rels);json_decref(app);
    app=base();stable=json_object_get(json_object_get(app,"releases"),"stable");cia=json_object_get(json_object_get(stable,"assets"),"cia");json_object_set_new(cia,"o3ds",json_pack("{s:s,s:i}","name","old-v4.0.cia","size",3));rels=json_array();r=live("v5.0",false,"2026-11-09");json_array_append_new(rels,r);assert(!live_release_merge(app,rels));json_array_append_new(json_object_get(r,"assets"),json_pack("{s:s,s:i}","name","old-v5.0.cia","size",4));assert(live_release_merge(app,rels));json_decref(rels);json_decref(app);
    app=base();rels=json_array();json_array_append_new(rels,live("../escape",false,"2026-11-09"));assert(!live_release_merge(app,rels));json_decref(rels);json_decref(app);
    // Same tag, replacement CIA, renamed file: update its digest and keep the curated notes.
    app=base();rels=json_array();r=live("v4.0",false,"2026-11-01T00:00:00Z");json_array_append_new(rels,r);
    json_t *file=json_array_get(json_object_get(r,"assets"),0);
    json_object_set_new(file,"name",json_string("game-repacked.cia"));
    json_object_set_new(file,"updated_at",json_string("2026-11-02T00:00:00Z"));
    json_object_set_new(file,"browser_download_url",json_string("https://example.com/v4.0/game-repacked.cia"));
    assert(live_release_merge(app,rels));assert(!live_release_merge(app,rels));
    stable=json_object_get(json_object_get(app,"releases"),"stable");cia=json_object_get(json_object_get(stable,"assets"),"cia");
    assert(!strcmp(str(cia,"name"),"game-repacked.cia") && !strcmp(str(cia,"url"),str(file,"browser_download_url")));
    json_object_set_new(file,"size",json_integer(5));json_object_set_new(file,"updated_at",json_string("2026-11-01T00:00:00Z"));
    assert(!live_release_merge(app,rels));json_decref(app);json_decref(rels);
    // Lower-case tag, capitalised files (platonovns/sh-3ds): sh-3ds-v0.9.1.1 -> sh-3ds-v0.9.5.
    app=json_loads("{\"releases\":{\"stable\":{\"tag\":\"sh-3ds-v0.9.1.1\",\"date\":\"2026-11-04\",\"assets\":{\"3dsx\":{\"name\":\"SH-3DS-v0.9.1.1.3dsx\",\"size\":1,\"url\":\"https://github.com/o/r/releases/download/sh-3ds-v0.9.1.1/SH-3DS-v0.9.1.1.3dsx\"},\"cia\":{\"name\":\"SH-3DS-v0.9.1.1.cia\",\"size\":1}}}}}",0,NULL);assert(app);
    rels=json_array();r=json_pack("{s:s,s:b,s:s,s:[{s:s,s:i,s:s},{s:s,s:i}]}","tag_name","sh-3ds-v0.9.5","prerelease",0,"published_at","2026-12-13T17:28:45Z","assets","name","SH-3DS-v0.9.5.3dsx","size",30,"browser_download_url","https://github.com/o/r/releases/download/sh-3ds-v0.9.5/SH-3DS-v0.9.5.3dsx","name","SH-3DS-v0.9.5.cia","size",20);json_array_append_new(rels,r);
    assert(live_release_merge(app,rels));stable=json_object_get(json_object_get(app,"releases"),"stable");
    assert(!strcmp(str(stable,"tag"),"sh-3ds-v0.9.5"));
    assert(!strcmp(str(json_object_get(json_object_get(stable,"assets"),"3dsx"),"name"),"SH-3DS-v0.9.5.3dsx"));
    assert(!strcmp(str(json_object_get(json_object_get(stable,"assets"),"3dsx"),"url"),"https://github.com/o/r/releases/download/sh-3ds-v0.9.5/SH-3DS-v0.9.5.3dsx"));
    assert(!strcmp(str(json_object_get(json_object_get(stable,"assets"),"cia"),"name"),"SH-3DS-v0.9.5.cia"));
    json_decref(app);json_decref(rels);
    // An incomplete upload and a missing digest without a sums asset cannot
    // displace a known-good release. A same-tag replacement must not borrow
    // the previous digest when a checksum file is available instead.
    app=base();rels=json_array();r=live("v5.0",false,"2026-11-09");json_array_append_new(rels,r);
    stable=json_object_get(json_object_get(app,"releases"),"stable");
    json_t *assets=json_object_get(stable,"assets");cia=json_object_get(assets,"cia");
    json_object_set_new(stable,"ciaTitle",json_string("000400000f53d190"));
    json_object_set_new(stable,"ciaVersion",json_integer(150));
    file=json_array_get(json_object_get(r,"assets"),0);
    json_object_set_new(file,"size",json_integer(0));assert(!live_release_merge(app,rels));
    json_object_set_new(file,"size",json_integer(20));
    json_object_set_new(file,"state",json_string("starter"));assert(!live_release_merge(app,rels));
    json_object_set_new(file,"state",json_string("uploaded"));
    json_t *sums=json_incref(json_object_get(assets,"sums"));json_object_del(assets,"sums");
    json_object_del(file,"digest");assert(!live_release_merge(app,rels));
    json_object_set_new(assets,"sums",sums);
    json_object_set_new(r,"tag_name",json_string("v4.0"));
    json_object_set_new(file,"name",json_string("game-v4.0.cia"));
    json_object_set_new(file,"size",json_integer(10));
    json_object_set_new(file,"updated_at",json_string("2026-11-09T03:00:00Z"));
    assert(live_release_merge(app,rels));
    stable=json_object_get(json_object_get(app,"releases"),"stable");
    assert(!json_object_get(json_object_get(json_object_get(stable,"assets"),"cia"),"sha256"));
    assert(!json_object_get(stable,"ciaVersion") && !strcmp(str(stable,"_previousCiaTitle"),"000400000f53d190"));
    json_decref(app);json_decref(rels);
    // A public list with fewer than twelve entries and the known stable
    // version is conclusive. A full page, bad row, or missing fallback is not.
    app=base();rels=json_array();r=live("v4.0",false,"2026-11-01T00:00:00Z");
    json_array_append_new(rels,r);
    json_t *beta=live("nightly-2.1",true,"2026-11-03T00:00:00Z");
    json_array_append(rels,beta);assert(live_release_merge(app,rels));
    json_t *channels=json_object_get(app,"releases");
    assert(json_object_get(channels,"experimental"));
    json_array_remove(rels,1);json_array_append_new(rels,json_object());
    assert(!live_release_merge(app,rels)&&json_object_get(channels,"experimental"));
    json_array_remove(rels,1);
    while(json_array_size(rels)<12)json_array_append(rels,r);
    assert(!live_release_merge(app,rels)&&json_object_get(channels,"experimental"));
    while(json_array_size(rels)>1)json_array_remove(rels,1);
    assert(live_release_merge(app,rels)&&!json_object_get(channels,"experimental"));
    assert(!strcmp(str(json_object_get(app,"withdrawnExperimental"),"tag"),"nightly-2.1"));
    json_array_append_new(rels,beta);
    assert(!live_release_merge(app,rels)&&!json_object_get(channels,"experimental"));
    json_object_set_new(beta,"published_at",json_string("2026-11-08T12:00:00Z"));
    assert(live_release_merge(app,rels)&&json_object_get(channels,"experimental"));
    json_object_del(channels,"stable");json_array_clear(rels);
    assert(!live_release_merge(app,rels)&&json_object_get(channels,"experimental"));
    json_decref(app);json_decref(rels);
    puts("PASS: live releases, exact retagging, any-case tags, immutable fallback, complete assets, variants, digests, media/drafts, channel dates");
}
