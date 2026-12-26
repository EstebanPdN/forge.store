#define FORGE_INSTALL_HOST_TEST
#define FORGE_ZIP_REQUEST_MAX 1000u  // several ranges inside every fixture part
#define FORGE_MEMBER_FETCH fixture_fetch
#define FORGE_RESUME_WAIT(n) ((void)(n))
#include <stddef.h>
static int fixture_fetch(const char *url, void *d, char *err, size_t errn);
#include <curl/curl.h>
#include <stdlib.h>
static CURLM *test_multi_init(void) {return getenv("TEST_NO_PARALLEL_POOL") ? NULL : curl_multi_init();}
#define curl_multi_init test_multi_init
#include "../source/install.c"
#include <assert.h>
static bool path_exists(const char *p) {struct stat st;return !stat(p,&st);}
static Job *cancel_waiting;
static void svcSleepThread(u64 ns) {
    if (cancel_waiting) {
        assert(cancel_waiting->waiting_connection);
        assert(!strcmp(job_activity(cancel_waiting), "install.waitConnection"));
        install_cancel(cancel_waiting);
    }
    if (host_auto_ack) install_poll(NULL);
}
static void put(const char *p,const char*s) {FILE*f=fopen(p,"wb");assert(f);assert(fwrite(s,1,strlen(s),f)==strlen(s));assert(!fclose(f));}
static void equal(const char*p,const char*s) {char b[256]={0};FILE*f=fopen(p,"rb");assert(f);fread(b,1,sizeof b-1,f);fclose(f);assert(!strcmp(b,s));}
static Job make_job(void) {Job j={0};return j;}
static void clear_job(Job*j) {json_decref(j->files);json_decref(j->dirs);json_decref(j->hashes);json_decref(j->record);}
static void stage(Job*j,const char*path,const char*text) {TxFile*e=tx_file(j,path);assert(e);put(e->stage,text);}
static void archive_fixture(const char*file,bool bad) {
 struct archive*a=archive_write_new();archive_write_set_format_pax_restricted(a);assert(archive_write_open_filename(a,file)==ARCHIVE_OK);
 const char*names[]={"demo.3dsx",bad?"../escape":"data/file.bin"};
 for(int i=0;i<2;i++){struct archive_entry*e=archive_entry_new();archive_entry_set_pathname(e,names[i]);archive_entry_set_filetype(e,AE_IFREG);archive_entry_set_perm(e,0644);archive_entry_set_size(e,3);assert(archive_write_header(a,e)==ARCHIVE_OK);assert(archive_write_data(a,"new",3)==3);archive_entry_free(e);}
 assert(archive_write_close(a)==ARCHIVE_OK);archive_write_free(a);
}
// Game files already on the SD: never downloaded again, the player's files never touched.
// The URL points nowhere: any download attempt fails the scenario.
// True when the file was settled without the network; false when it would be downloaded
// (the download itself is not attempted).
static bool found_run(App *app, const char *out, const char *hash, long size) {
 Job j=make_job();j.app=app;j.serial=4242;
 json_t *s=json_pack("{s:s,s:b,s:s,s:s,s:s,s:I,s:s}","type","downloadUrl","personal",1,"name","rom.sfc",
                     "output",out,"url","https://127.0.0.1:1/never","size",(json_int_t)size,"sha256",hash);
 j.steps[0].raw=s;j.steps[0].bytes=true;j.nsteps=1;
 assert(tx_begin(&j));
 assert(prepare_downloads(&j));
 bool ok=j.steps[0].reuse||step_local_source(&j,&j.steps[0]);
 if(ok)ok=run_step(&j,&j.steps[0])&&tx_publish(&j);
 else assert(j.total_bytes==(u64)size);  // counted as a download
 assert(tx_finish(&j,ok));
 clear_job(&j);json_decref(s);local_sources_clear();
 return ok;
}
static void test_found_on_sd(void) {
 const char *rom="ROM BYTES OF THE PLAYER 0123456789";
 char hash[65];JobStep st={0};bool never=false;
 mkdirs("sdmc:/3ds/Port/",false);mkdirs("sdmc:/roms/snes/",false);
 put("sdmc:/hash.tmp",rom);assert(sha256_file("sdmc:/hash.tmp",hash,&st,&never));remove("sdmc:/hash.tmp");
 long size=(long)strlen(rom);
 App app={.id="port",.j=json_pack("{s:[{s:s,s:s}]}","requires","id","rom","path","/3ds/Port/game.sfc")};
 // 1. Another name in the port's folder: copied into place, the original stays.
 put("sdmc:/3ds/Port/My Game (USA).sfc",rom);
 assert(found_run(&app,"/3ds/Port/game.sfc",hash,size));
 equal("sdmc:/3ds/Port/game.sfc",rom);equal("sdmc:/3ds/Port/My Game (USA).sfc",rom);
 // 2. Already in place: nothing is read again or written.
 struct stat before,after;assert(!stat("sdmc:/3ds/Port/game.sfc",&before));
 assert(found_run(&app,"/3ds/Port/game.sfc",hash,size));
 assert(!stat("sdmc:/3ds/Port/game.sfc",&after));assert(before.st_mtime==after.st_mtime&&before.st_ino==after.st_ino);
 remove("sdmc:/3ds/Port/game.sfc");remove("sdmc:/3ds/Port/My Game (USA).sfc");
 // 3. In a usual ROM folder (/roms/snes/): copied, the original stays.
 put("sdmc:/roms/snes/zelda.SFC",rom);
 assert(found_run(&app,"/3ds/Port/game.sfc",hash,size));
 equal("sdmc:/3ds/Port/game.sfc",rom);equal("sdmc:/roms/snes/zelda.SFC",rom);
 remove("sdmc:/3ds/Port/game.sfc");remove("sdmc:/roms/snes/zelda.SFC");
 // 4. A different file under the port's name: kept as a backup beside the copy.
 put("sdmc:/3ds/Port/game.sfc","an older dump");put("sdmc:/3ds/Port/copy.sfc",rom);
 assert(found_run(&app,"/3ds/Port/game.sfc",hash,size));
 equal("sdmc:/3ds/Port/game.sfc",rom);equal("sdmc:/3ds/Port/game.sfc.forge-backup-1","an older dump");equal("sdmc:/3ds/Port/copy.sfc",rom);
 remove("sdmc:/3ds/Port/game.sfc");remove("sdmc:/3ds/Port/game.sfc.forge-backup-1");remove("sdmc:/3ds/Port/copy.sfc");
 // 5. Another revision or a headered ROM the port reads (catalog rules): untouched, no download.
 put("sdmc:/3ds/Port/Star Fox (Rev 1).smc","another good revision");host_trusted="sdmc:/3ds/Port/Star Fox (Rev 1).smc";
 assert(found_run(&app,"/3ds/Port/game.sfc",hash,size));
 assert(!path_exists("sdmc:/3ds/Port/game.sfc"));equal("sdmc:/3ds/Port/Star Fox (Rev 1).smc","another good revision");
 // ... but a damaged file under the port's own name is replaced, never trusted because of it.
 put("sdmc:/3ds/Port/game.sfc","cut");
 assert(!found_run(&app,"/3ds/Port/game.sfc",hash,size));
 equal("sdmc:/3ds/Port/game.sfc","cut");equal("sdmc:/3ds/Port/Star Fox (Rev 1).smc","another good revision");
 host_trusted=NULL;remove("sdmc:/3ds/Port/game.sfc");remove("sdmc:/3ds/Port/Star Fox (Rev 1).smc");
 // 6. Same size, other bytes, and files inside forge.store's own folder: never used.
 char decoy[64];snprintf(decoy,sizeof decoy,"%.*s",(int)size,"ROM BYTES OF ANOTHER GAME 01234567890");
 put("sdmc:/3ds/Port/decoy.sfc",decoy);mkdirs("sdmc:/3ds/forge-store/tmp/",false);put("sdmc:/3ds/forge-store/tmp/rom.sfc",rom);
 assert(!found_run(&app,"/3ds/Port/game.sfc",hash,size));
 assert(!path_exists("sdmc:/3ds/Port/game.sfc"));equal("sdmc:/3ds/Port/decoy.sfc",decoy);
 remove("sdmc:/3ds/Port/decoy.sfc");remove("sdmc:/3ds/forge-store/tmp/rom.sfc");
 json_decref(app.j);
 puts("PASS: game files on the SD are found by content or by the port's rules, copied, never moved or downloaded again");
}
static void test_forge_zip(void) {
    // Independent WinZip AES counter vector over raw-DEFLATE("Stream boundary fixture." x 30).
    const u8 cipher[] = {
        0xcc,0x9b,0x30,0xce,0x27,0xdd,0x14,0x54,0x1c,0x83,0xca,0x80,0x4a,0xd4,0xab,0xfc,
        0x06,0x3f,0x14,0xa3,0xc2,0xf8,0x03,0x86,0xc8,0x61,0xef,0xe9,0x7b,0xe5,0x48,0x99,0x80
    };
    const char word[]="Stream boundary fixture.";
    const size_t size=30*(sizeof word-1);
    ForgeZipMember member={0};
    for (size_t i=0;i<sizeof member.key;i++) member.key[i]=(u8)i;
    ForgeZipStream stream;
    FILE *file=tmpfile();assert(file);
    assert(forge_zip_begin(&stream,&member,size)); assert(stream.use_fast);  // the table AES matched the reference
    Dl download={.f=file,.zip=&stream,.range="32-64",.range_file=32,.range_end=sizeof cipher,.expected=sizeof cipher};
    char disabled[]="HTTP/2 200\r\n", html[]="<html>Disabled</html>";
    assert(on_range_header(disabled,1,sizeof disabled-1,&download)==sizeof disabled-1);
    assert(on_write(html,1,sizeof html-1,&download)==0);
    assert(download.written==0 && stream.block==0 && ftell(file)==0);
    char partial[]="HTTP/2 206\r\n";
    assert(on_range_header(partial,1,sizeof partial-1,&download)==sizeof partial-1);
    assert(!download.range_partial);
    char wrong[]="Content-Range: bytes 33-64/80\r\n";
    on_range_header(wrong,1,sizeof wrong-1,&download);
    assert(on_write(html,1,sizeof html-1,&download)==0 && download.written==0);
    char right[]="Content-Range: bytes 32-64/80\r\n";
    on_range_header(partial,1,sizeof partial-1,&download);
    on_range_header(right,1,sizeof right-1,&download);
    assert(download.range_partial);
    for (size_t i=0;i<sizeof cipher;i++) {
        char byte=(char)cipher[i];
        assert(on_write(&byte,1,1,&download)==1);
        if (i+1<sizeof cipher) assert(!stream.ended);
    }
    assert(download.written==sizeof cipher && stream.ended && stream.plain==size);
    u8 extra=0;
    assert(!forge_zip_write(&stream,file,&extra,1));
    rewind(file);
    for (size_t i=0;i<size;i++) assert(fgetc(file)==word[i%(sizeof word-1)]);
    assert(fgetc(file)==EOF);
    forge_zip_end(&stream);
    u8 data[sizeof cipher+1]={0};
    memcpy(data,cipher,sizeof cipher);
    assert(forge_zip_begin(&stream,&member,size));
    assert(!forge_zip_write(&stream,file,data,sizeof data)); // trailing input in same callback
    forge_zip_end(&stream);
    memcpy(data,cipher,sizeof cipher);
    assert(forge_zip_begin(&stream,&member,size-1));
    assert(!forge_zip_write(&stream,file,data,sizeof cipher));
    forge_zip_end(&stream);
    fclose(file);
}

// tools/forge-pack output (3 parts, 128-byte headers): the store must read the same stream.
static json_t *fixture;
static int fixture_corrupt=-1;
static int fixture_drops;  // responses cut halfway with a network error
static int fixture_dead;   // every response fails
static int fixture_fetch(const char *url, void *dl, char *err, size_t errn) {
    Dl *d=dl;
    unsigned index; unsigned long long first,last;
    assert(sscanf(url,"https://fixture/%u",&index)==1);
    assert(sscanf(d->range,"%llu-%llu",&first,&last)==2 && first<=last && first>=128);
    json_t *part=json_array_get(json_object_get(fixture,"parts"),index);
    char path[512];snprintf(path,sizeof path,"%s/%s",getenv("FORGE_FIXTURE_DIR"),json_string_value(json_object_get(part,"file")));
    FILE *f=fopen(path,"rb");assert(f);
    static char buf[4096];
    assert(!fseek(f,(long)first,SEEK_SET));
    size_t n=fread(buf,1,(size_t)(last-first+1),f);fclose(f);
    assert(n==last-first+1);
    if(fixture_corrupt>=0 && (unsigned)fixture_corrupt==index) buf[n/2]^=1;
    char status[]="HTTP/2 206\r\n";on_range_header(status,1,sizeof status-1,d);
    char reply[128];
    int len=snprintf(reply,sizeof reply,"Content-Range: bytes %llu-%llu/*\r\n",first,last);
    on_range_header(reply,1,(size_t)len,d);
    if(fixture_dead) return CURLE_COULDNT_CONNECT;
    size_t stop=n;bool drop=fixture_drops>0 && n>1;
    if(drop){fixture_drops--;stop=n/2;}
    for(size_t pos=0;pos<stop;){size_t take=stop-pos<97?stop-pos:97;if(on_write(buf+pos,1,take,d)!=take)return CURLE_WRITE_ERROR;pos+=take;}
    (void)err;(void)errn;return drop?CURLE_RECV_ERROR:CURLE_OK;
}
static bool fixture_decode(json_t *zip,u8 digest[32],u64 *plain) {
    ForgeZipMember member;
    if(!forge_zip_member(zip,&member))return false;
    ForgeZipStream stream;mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);mbedtls_sha256_starts_ret(&sha,0);
    FILE *file=tmpfile();assert(file);
    Job job={0};
    u64 size=(u64)json_integer_value(json_object_get(fixture,"size"));
    assert(forge_zip_begin(&stream,&member,size));stream.sha=&sha;
    Dl d={.job=&job,.f=file,.zip=&stream,.expected=member.bytes};
    char err[96]="";
    CURLcode r=fetch_member("https://unused/",&d,&member,err,sizeof err);
    bool ok=r==CURLE_OK && stream.ended;
    *plain=stream.plain;
    forge_zip_end(&stream);fclose(file);
    mbedtls_sha256_finish_ret(&sha,digest);mbedtls_sha256_free(&sha);
    return ok;
}
static void test_forge_parts(void) {
    char path[512];snprintf(path,sizeof path,"%s/fixture.json",getenv("FORGE_FIXTURE_DIR"));
    fixture=json_load_file(path,0,NULL);assert(fixture);
    json_t *parts=json_array();size_t i;json_t *p;
    json_array_foreach(json_object_get(fixture,"parts"),i,p){
        char url[64];snprintf(url,sizeof url,"https://fixture/%zu",i);
        json_array_append_new(parts,json_pack("{s:s,s:O}","url",url,"bytes",json_object_get(p,"bytes")));
    }
    json_t *zip=json_pack("{s:O,s:O,s:O,s:O}","offset",json_object_get(fixture,"offset"),"bytes",json_object_get(fixture,"bytes"),
                          "key",json_object_get(fixture,"key"),"parts",parts);
    u8 digest[32];u64 plain=0;char hex[65];
    assert(fixture_decode(zip,digest,&plain));
    for(int k=0;k<32;k++)sprintf(hex+2*k,"%02x",digest[k]);
    assert(plain==(u64)json_integer_value(json_object_get(fixture,"size")));
    assert(!strcmp(hex,json_string_value(json_object_get(fixture,"sha256"))));
    // Dropped connections resume where they stopped: same file, nothing downloaded twice.
    fixture_drops=5;
    assert(fixture_decode(zip,digest,&plain) && fixture_drops==0);
    for(int k=0;k<32;k++)sprintf(hex+2*k,"%02x",digest[k]);
    assert(!strcmp(hex,json_string_value(json_object_get(fixture,"sha256"))));
    // A source that never answers gives up after a bounded number of tries.
    fixture_dead=1;assert(!fixture_decode(zip,digest,&plain));fixture_dead=0;
    // A flipped ciphertext byte in the middle part never yields the expected file.
    fixture_corrupt=1;
    bool decoded=fixture_decode(zip,digest,&plain);
    for(int k=0;k<32;k++)sprintf(hex+2*k,"%02x",digest[k]);
    assert(!decoded || strcmp(hex,json_string_value(json_object_get(fixture,"sha256"))));
    fixture_corrupt=-1;
    // The manifest must describe exactly the archive: part lengths add up, URLs are https.
    json_t *bad=json_deep_copy(zip);
    json_object_set_new(json_array_get(json_object_get(bad,"parts"),2),"bytes",json_integer(1));
    assert(!forge_zip_member(bad,NULL));json_decref(bad);
    bad=json_deep_copy(zip);
    json_object_set_new(json_array_get(json_object_get(bad,"parts"),0),"url",json_string("http://fixture/0"));
    assert(!forge_zip_member(bad,NULL));json_decref(bad);
    bad=json_deep_copy(zip);json_object_set_new(bad,"parts",json_array());
    assert(!forge_zip_member(bad,NULL));json_decref(bad);
    // Open -> repair: select only the missing data, not an optional sibling,
    // the other format, the title or any steps from the public install plan.
    App app = {.id="repair", .old_ok=true, .j=json_pack("{s:{s:{s:s}}}","releases","stable","tag","v2")};
    json_t *req = json_pack("{s:s}","path","/3ds/demo/fixture.bin");
    assert(!install_repair_mask(&app,true,req));
    json_t *data = json_pack("{s:s,s:b,s:s,s:s,s:s,s:O,s:O,s:O,s:s}",
        "type","downloadUrl","personal",1,"name","fixture.bin","output","/3ds/demo/fixture.bin",
        "url","https://fixture/0","size",json_object_get(fixture,"size"),
        "sha256",json_object_get(fixture,"sha256"),"zipMember",zip,"format","cia");
    host_forge_data=json_pack("[{s:s},O,{s:s,s:{s:s}}]","output","/3ds/demo/optional",data,
                              "unpackTo","/3ds/demo/","members","nested/test.bin","hash");
    assert(install_repair_mask(&app,true,req)==2 && !install_repair_mask(&app,false,req));
    json_t *bundled=json_pack("{s:s}","path","/3ds/demo/nested/test.bin");
    assert(install_repair_mask(&app,true,bundled)==4);
    json_decref(bundled);
    worker=(Thread)1;net_ok=true;
    assert(!install_repair(&app,false,false,2) && !install_repair(&app,true,false,8));
    for(int attempt=0;attempt<3;attempt++) {
        if(attempt==2)assert(!remove("sdmc:/3ds/demo/fixture.bin"));
        Job *job=install_repair(&app,true,false,2);
        assert(job && job->repair_mask==2 && job->nsteps==1 && job->steps[0].bytes);
        run(job);
        assert(job->state==JOB_DONE && job->steps[0].reuse==(attempt==1));
        assert(!job->commit_pending && !job->commit_ack && !path_exists(HOST_RECORDS));
        assert(matches_file(job,&job->steps[0],"sdmc:/3ds/demo/fixture.bin",str(data,"sha256")));
        clear_job(job);json_decref(job->release);json_decref(job->script);
        memset(job,0,sizeof *job);njobs=0;
    }
    worker=NULL;net_ok=false;
    json_decref(req);json_decref(data);json_decref(app.j);json_decref(host_forge_data);host_forge_data=NULL;
    puts("PASS: data-only repair, reuse, deletion and re-download without title or record changes");
    json_decref(zip);json_decref(fixture);fixture=NULL;
}
static Job progress_job;
static void test_progress(void) {
    // The percentage is the bytes downloaded over the bytes to download, nothing else.
    progress_job=(Job){.cia=true,.state=JOB_RUNNING,.phase=PHASE_STEPS,.total_bytes=200};
    JobStep step={0};Dl dl={.job=&progress_job,.step=&step,.expected=100,.written=50,.base=100};
    assert(!on_progress(&dl,100,50,0,0) && job_percent(&progress_job)==75);
    dl.written=100;assert(!on_progress(&dl,100,100,0,0) && job_percent(&progress_job)==99);  // 100 % only when done
    progress_job.unknown_size=true;
    assert(!on_progress(&dl,0,50,0,0) && job_percent(&progress_job)==-1);
    progress_job.state=JOB_DONE;assert(job_percent(&progress_job)==100);
    progress_job=(Job){.state=JOB_RUNNING,.nsteps=1,.cur=0,.weight={1},.wtotal=1,.phase=PHASE_FINISH};
    progress_job.steps[0].progress=1;
    assert(job_percent(&progress_job)==99 && !strcmp(job_activity(&progress_job),"install.finalizing"));
    progress_job.state=JOB_DONE;assert(job_percent(&progress_job)==100);
}

// FBI's header walk: header, certificates and ticket are 64-byte aligned; the TMD's title ID
// and version follow its signature.
static void test_cia_head(void) {
    static u8 cia[0x3000];memset(cia,0,sizeof cia);
    u32 sizes[4]={0x2020,0xa00,0x350,0xb34};
    for(int i=0,at=0;i<4;i++,at+=(i==1?8:4)){u32 v=sizes[i];int o=i==0?0:i==1?8:i==2?12:16;cia[o]=v;cia[o+1]=v>>8;cia[o+2]=v>>16;cia[o+3]=v>>24;(void)at;}
    u32 tmd=0x2040+0xa00+0x380;cia[tmd+3]=1;  // RSA-2048: 0x140-byte signature block
    u8 id[8]={0x00,0x04,0x00,0x00,0x0f,0x53,0x65,0x00};memcpy(cia+tmd+0x140+0x4c,id,8);
    cia[tmd+0x140+0x9c]=0x04;cia[tmd+0x140+0x9d]=0x10;
    u64 title=0;u16 version=0;
    assert(cia_head(cia,sizeof cia,&title,&version) && title==0x000400000F536500ULL && version==0x0410);
    assert(!cia_head(cia,tmd+0x100,&title,&version));  // the TMD is not complete yet
    cia[tmd+3]=9;assert(!cia_head(cia,sizeof cia,&title,&version));
}

// The CIA goes to AM in 256 KB blocks as it arrives; AM opens once, after the header.
static void test_cia_stream(void) {
    host_title=0;host_am_starts=0;host_am_overwrites=0;
    Job job={.state=JOB_RUNNING,.release=json_pack("{s:s}","ciaTitle","0004000012345600")};
    static u8 block[CIA_BLOCK];struct CiaSink sink={.j=&job,.buf=block};
    static u8 body[CIA_BLOCK*2+1234];memset(body,'x',sizeof body);memcpy(body,"CIA:0004000012345600:3",22);
    for(size_t at=0;at<sizeof body;at+=16384){size_t n=sizeof body-at<16384?sizeof body-at:16384;assert(cia_sink_write(&sink,body+at,n));}
    assert(sink.open && host_am_starts==1 && sink.off==CIA_BLOCK*2);
    assert(cia_sink_flush(&sink) && sink.off==sizeof body);
    assert(AM_FinishCiaInstall(sink.am)==0 && host_title==0x0004000012345600ULL && host_version==3);
    // Another app's title with the same ID is never replaced.
    memset(&tx,0,sizeof tx);Job other={.state=JOB_RUNNING,.release=json_object()};struct CiaSink s2={.j=&other,.buf=block};
    assert(!cia_sink_write(&s2,body,sizeof body) && strstr(other.error,"Another installed title"));
    // The release names its title: a different CIA is refused before AM opens.
    memset(&tx,0,sizeof tx);host_title=0;Job wrong={.state=JOB_RUNNING,.release=json_pack("{s:s}","ciaTitle","0004000099999900")};
    struct CiaSink s3={.j=&wrong,.buf=block};host_am_starts=0;
    assert(!cia_sink_write(&s3,body,sizeof body) && host_am_starts==0 && strstr(wrong.error,"does not match"));
    json_decref(job.release);json_decref(other.release);json_decref(wrong.release);memset(&tx,0,sizeof tx);host_title=0;
}

static const char *disc_output = "sdmc:/3ds/zeldatp/data.twilight";
static void observe_disc_before_commit(bool finishing) {
    if (finishing) equal(disc_output, "verified data");
}

static void test_stream_commit_after_files(void) {
    for (int scenario = 0; scenario < 3; ++scenario) {
        Job job = make_job();
        assert(tx_begin(&job));
        stage(&job, disc_output, "verified data");
        assert(AM_StartCiaInstall(MEDIATYPE_SD, &tx.cia_stream_handle)==0);
        const char cia[] = "CIA:0004000012345600:3";
        u32 written = 0;
        assert(FSFILE_Write(tx.cia_stream_handle,&written,0,cia,sizeof cia,0)==0);
        tx.cia_stream_pending = true;
        host_am_observe = observe_disc_before_commit;
        host_am_fail_finish = scenario == 1;
        host_am_cancels = 0;
        if (scenario == 0) {
            host_rename_calls = 0;
            host_rename_fail_at = 1;
        }
        assert(!path_exists(disc_output) && !host_title);
        bool ok = tx_publish(&job) && finish_streamed_cia(&job);
        host_rename_fail_at = 0;
        assert(ok==(scenario==2));
        assert(tx_finish(&job,ok));
        assert(host_am_cancels==(ok?0:1));
        assert(path_exists(disc_output)==ok && (host_title!=0)==ok);
        if (ok) remove(disc_output);
        host_title = 0;
        host_am_observe = NULL;
        host_am_fail_finish = false;
        clear_job(&job);
    }
    puts("PASS: a streamed CIA is committed only after its data files reach the SD");
}

// The same CIA, recorded with its SHA-256 and still installed, is not downloaded again.
static void test_recorded_cia(void) {
    const char *want = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const char *keys[] = {"title:0004000012345600", DATA_DIR "/cia-cache/0004000012345600.cia"};  // 1.4.2 / earlier
    for (int i = 0; i < 4; i++) {
        Job job = make_job();
        json_decref(job.release);job.release = json_pack("{s:s}", "ciaTitle", "0004000012345600");
        job.record = json_pack("{s:{s:s}}", "hashes", keys[i & 1], i == 3 ? "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb" : want);
        host_title = i == 2 ? 0 : 0x0004000012345600ULL;
        u64 title = 0;
        bool same = cia_already_installed(&job, want, &title);
        assert(same == (i < 2) && (!same || title == 0x0004000012345600ULL));
        if (same) {
            json_object_set_new(job.release, "ciaVersion", json_integer(1045));
            host_version = 1024;
            assert(!cia_already_installed(&job, want, &title));
            host_version = 1045;
            assert(cia_already_installed(&job, want, &title));
        }
        json_decref(job.release);
        clear_job(&job);
    }
    host_title = 0;
}
// Each file is read once: digests of files already on the SD are kept while their size and
// modification time stay the same; any change makes the next check read it again.
static void test_hash_cache(void) {
    const char *path = "sdmc:/3ds/cached/data.bin";
    assert(mkdirs(path, true));
    put(path, "first contents");
    JobStep step = {0};
    volatile bool cancel = false;
    char a[65], b[65], c[65];
    assert(sha256_file(path, a, &step, &cancel));
    assert(hash_cache_lookup(path, b) && !strcmp(a, b));
    put(path, "other contents");  // same size, new bytes
    assert(!hash_cache_lookup(path, b));
    assert(sha256_file(path, c, &step, &cancel) && strcmp(a, c));
    hash_cache_save();
    json_decref(hash_cache); hash_cache = NULL;  // as after a restart
    assert(hash_cache_lookup(path, b) && !strcmp(b, c));
    // Staging names are reused by every installation: never cached.
    assert(!hash_cacheable(TX_DIR "/0000.new") && !hash_cacheable(DATA_DIR "/tmp/x.cia"));
    remove(path);
    assert(!hash_cache_lookup(path, b));
}

// Run the full installer against the loopback TLS server. Its second asset
// disconnects mid-body and then ignores Range, forcing a clean file restart.
static void test_restart(const char *url, const char *digest) {
    assert(!mkdir("sdmc:",0777) && !mkdir("sdmc:/3ds",0777) && !mkdir(DATA_DIR,0777));
    Job *j = &jobs[0];
    App app = {.id = "reconnect"};
    j->app = &app;
    j->script = json_array();
    njobs = 1;
    net_ok = host_auto_ack = true;
    for (int i = 0; i < 2; i++) {
        char source[160], path[80];
        snprintf(source, sizeof source, "%s/%d", url, i);
        snprintf(path, sizeof path, "/3ds/reconnect/%d", i);
        json_t *step = json_pack("{s:s,s:s,s:s,s:i,s:s}", "type", "downloadUrl", "url", source,
                                 "output", path, "size", 32768, "sha256", digest);
        json_array_append_new(j->script, step);
        j->steps[i].raw = step;
        j->steps[i].bytes = true;
        j->nsteps++;
    }
    run(j);
    if (j->state != JOB_DONE) fprintf(stderr, "restart test: %s\n", j->error);
    assert(j->state == JOB_DONE && j->done_bytes == 65536 && !j->waiting_connection);
    for (int i = 0; i < 2; i++) {
        char path[80], hex[65];
        snprintf(path, sizeof path, "sdmc:/3ds/reconnect/%d", i);
        assert(sha256_file(path, hex, &j->steps[i], &j->cancel) && !strcmp(hex, digest));
    }
    json_decref(j->script);
    clear_job(j);
}

// Several connections, pieces arriving out of order: the file must come out byte-exact.
static void test_parallel(const char *url, const char *digest, u64 size) {
    assert(!mkdir("sdmc:",0777) && !mkdir("sdmc:/3ds",0777) && !mkdir(DATA_DIR,0777));
    Job *j = &jobs[0];
    App app = {.id = "parallel"};
    j->app = &app;
    j->script = json_array();
    njobs = 1;
    net_ok = host_auto_ack = true;
    json_t *step = json_pack("{s:s,s:s,s:s,s:I,s:s}", "type", "downloadUrl", "url", url,
                             "output", "/3ds/parallel/file.bin", "size", (json_int_t)size, "sha256", digest);
    json_array_append_new(j->script, step);
    j->steps[0].raw = step; j->steps[0].bytes = true; j->nsteps = 1;
    host_space_queries = 0;
    run(j);
    if (j->state != JOB_DONE) fprintf(stderr, "parallel test: %s\n", j->error);
    // One SD free-space request for the whole job, none per received chunk.
    assert(host_space_queries <= 1);
    char hex[65];
    assert(j->state == JOB_DONE && j->done_bytes == size);
    assert(sha256_file("sdmc:/3ds/parallel/file.bin", hex, &j->steps[0], &j->cancel) && !strcmp(hex, digest));
    json_decref(j->script);
    clear_job(j);
    // Too little space: the job stops before any request, saying how much is missing.
    memset(j, 0, sizeof *j);
    j->app = &app; j->script = json_array(); njobs = 1;
    json_t *big = json_pack("{s:s,s:s,s:s,s:I,s:s}", "type", "downloadUrl", "url", url,
                            "output", "/3ds/parallel/again.bin", "size", (json_int_t)size, "sha256", digest);
    json_array_append_new(j->script, big);
    j->steps[0].raw = big; j->steps[0].bytes = true; j->nsteps = 1;
    host_free_space = size / 2;
    run(j);
    assert(j->state == JOB_FAILED && strstr(j->error, "noSpace") && access("sdmc:/3ds/parallel/again.bin", F_OK));
    host_free_space = UINT64_MAX;
    json_decref(j->script);
    clear_job(j);
    pool_close();
}

static void test_latest_asset(void) {
    const char *url = "https://github.com/example/demo/releases/download/v2/demo.3dsx";
    const char *digest = "sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    json_t *release = json_pack("{s:[{s:s,s:i},{s:s,s:i,s:s,s:s}]}",
        "assets","name","demo.3dsx.sha256","size",24,
        "name","demo.3dsx","size",3,"digest",digest,"browser_download_url",url);
    json_t *asset = json_array_get(json_object_get(release,"assets"),1);
    App app = {.j=json_pack("{s:s}","source","universal")};
    Job job = {.app=&app,.nsteps=1};
    json_t *info = json_pack("{s:s,s:s,s:s,s:s,s:i,s:s}", "type","downloadUrl","url","",
        "match","demo.3dsx","repo","example/demo","size",2097152,"output","/3ds/latest.3dsx");
    job.steps[0].raw = info; job.steps[0].bytes = true;
    assert(pattern_match("uxnds\\d+\\.zip","uxnds123.zip"));
    assert(!pattern_match("uxnds\\d+\\.zip","uxnds.zip"));
    assert(bind_latest_asset(&job,info,release)); // exact file beats .sha256 in the list
    assert(!strcmp(str(info,"url"),url) && !strcmp(str(info,"sha256"),digest+7));
    assert(json_integer_value(json_object_get(info,"size"))==3);
    host_free_space=1024*1024+3;
    assert(prepare_downloads(&job) && job.total_bytes==3 && !job.unknown_size);
    host_free_space=1024*1024+2;
    assert(!prepare_downloads(&job) && strstr(job.error,"noSpace"));
    host_free_space=UINT64_MAX;
    json_object_set_new(asset,"digest",json_string("sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
    assert(!bind_latest_asset(&job,info,release) && !strcmp(str(info,"sha256"),digest+7));
    json_object_set_new(asset,"digest",json_string("sha256:bad"));
    assert(!bind_latest_asset(&job,info,release));
    json_object_del(asset,"digest");
    assert(bind_latest_asset(&job,info,release) && !strcmp(str(info,"sha256"),digest+7));
    json_object_set_new(asset,"size",json_integer(0x80000000LL));
    assert(!bind_latest_asset(&job,info,release));
    json_object_set_new(asset,"size",json_integer(3));
    json_object_set_new(asset,"state",json_string("starter"));
    assert(!bind_latest_asset(&job,info,release));
    json_object_set_new(asset,"state",json_string("uploaded"));
    json_object_set_new(info,"releaseTag",json_string("continuous"));
    json_object_set_new(release,"prerelease",json_true());
    assert(!bind_latest_asset(&job,info,release));
    json_object_set_new(release,"tag_name",json_string("continuous"));
    assert(bind_latest_asset(&job,info,release));
    json_object_set_new(info,"match",json_string("demo.*"));
    assert(!bind_latest_asset(&job,info,release));
    json_object_set_new(info,"match",json_string("demo.3dsx"));
    assert(!tx_file(&job, "sdmc:/3DS/FORGE-STORE/installed.json"));
    assert(!tx_file(&job, "sdmc:/BOOT.FIRM"));
    json_object_del(app.j,"source");
    json_object_set_new(asset,"size",json_integer(42));
    assert(!bind_latest_asset(&job,info,release) && json_integer_value(json_object_get(info,"size"))==3);
    json_decref(release);json_decref(info);json_decref(app.j);
    puts("PASS: Universal-DB uses GitHub size and digest before SD budget, preserving curated metadata");
}

static void test_recycled_jobs(void) {
    App app = {.id="queue",.old_ok=true};
    app.j = json_loads("{\"install\":{\"cia\":[{\"type\":\"mkdir\",\"directory\":\"/3ds/queue/\"}]},\"releases\":{\"stable\":{\"tag\":\"v1\"}}}",0,NULL);
    assert(app.j);
    worker = (Thread)1;
    job_serial = njobs = MAX_JOBS;
    for (int i = 0; i < njobs; ++i) jobs[i] = (Job){.serial = i + 1, .state=JOB_QUEUED};
    jobs[0].state = JOB_DONE;
    assert(!install_start(&app,true,false)); // unreported
    jobs[0].reported = true;
    jobs[0].purge = json_array();
    json_t *held = json_incref(jobs[0].purge);
    assert(install_start(&app,true,false) == &jobs[0]);
    assert(held->refcount == 1);
    json_decref(held);
    assert(install_active() == &jobs[1]);
    install_cancel(&jobs[1]);
    assert(install_active() == &jobs[2]);
    jobs[1].reported = true;
    jobs[0].state = JOB_DONE;
    jobs[0].reported = true;
    host_record = json_pack("{s:s}", "version", "v1");
    assert(install_uninstall(&app,false) == &jobs[1]); // oldest serial wins
    assert(first_queued() == &jobs[2]);
    for (int i = 0; i < njobs; i++) release_job(&jobs[i]);
    memset(jobs,0,sizeof jobs);njobs=0;worker=NULL;
    json_decref(host_record);host_record=NULL;
    json_decref(app.j);
    puts("PASS: FIFO after slot reuse, completion delivery, uninstall cleanup");
}

int main(int argc, char **argv) {
 if (argc == 4) { test_parallel(argv[1], argv[2], strtoull(argv[3], NULL, 10)); return 0; }
 if (argc == 3) { test_restart(argv[1], argv[2]); return 0; }
 test_recycled_jobs();test_forge_zip();test_progress();
 Job offline = {.state = JOB_RUNNING};
 cancel_waiting = &offline;
 assert(!wait_connection(&offline) && offline.cancel);
 cancel_waiting = NULL;
 assert(connection_lost(CURLE_PARTIAL_FILE) && connection_lost(CURLE_RECV_ERROR));
 assert(!connection_lost(CURLE_WRITE_ERROR) && !connection_lost(CURLE_PEER_FAILED_VERIFICATION));
 Job rate_job={0};JobStep rate_step={0};
 Dl rate={.job=&rate_job,.step=&rate_step,.expected=100,.written=90,.last_bytes=70};
 rate.last_tick=svcGetSystemTick()-SYSCLOCK_ARM11;
 assert(on_progress(&rate,20,0,0,0)==0); // cURL started a new range or followed a redirect
 assert(rate_job.done_bytes==90 && rate_step.progress>.89f && rate_step.progress<.91f);
 assert(rate_job.speed>0 && rate_job.speed<21);
 assert(!mkdir("sdmc:",0777));assert(!mkdir("sdmc:/3ds",0777));assert(!mkdir(DATA_DIR,0777));
 test_latest_asset();
 test_forge_parts();
 test_cia_head();
 test_cia_stream();
 test_stream_commit_after_files();
 test_recorded_cia();
 test_hash_cache();
 const char *live="sdmc:/3ds/demo.3dsx";put(live,"old");
 char path[PATH_CAP];assert(sd_path(path,sizeof path,"%3DSX%/demo.3dsx"));assert(!strcmp(path,live));
 assert(!sd_path(path,sizeof path,"/../escape"));assert(!sd_path(path,sizeof path,"/bad:device"));assert(!sd_path(path,sizeof path,"/bad./file"));assert(!sd_path(path,sizeof path,"%UNKNOWN%/file"));
 char oversized[700];memset(oversized,'x',sizeof oversized-1);oversized[0]='/';oversized[sizeof oversized-1]=0;assert(!sd_path(path,sizeof path,oversized));
 Job j=make_job();assert(tx_begin(&j));stage(&j,live,"new");equal(live,"old");assert(tx_finish(&j,false));equal(live,"old");clear_job(&j);
 j=make_job();assert(tx_begin(&j));stage(&j,live,"new");stage(&j,"sdmc:/3ds/newdir/data.bin","data");assert(tx_publish(&j));equal(live,"new");assert(tx_finish(&j,false));equal(live,"old");assert(!path_exists("sdmc:/3ds/newdir"));clear_job(&j);
 j=make_job();assert(tx_begin(&j));stage(&j,live,"new");stage(&j,"sdmc:/3ds/missing.bin","new");remove(tx_find("sdmc:/3ds/missing.bin")->stage);assert(!tx_publish(&j));assert(tx_finish(&j,false));equal(live,"old");clear_job(&j);
 archive_fixture("good.tar",false);archive_fixture("bad.tar",true);
 JobStep step={0};j=make_job();assert(tx_begin(&j));assert(!extract(&j,&step,"bad.tar",NULL,"sdmc:/3ds/",false));assert(tx_finish(&j,false));equal(live,"old");assert(!path_exists("sdmc:/escape"));clear_job(&j);
 j=make_job();assert(tx_begin(&j));j.cancel=true;assert(!extract(&j,&step,"good.tar",NULL,"sdmc:/3ds/",false));assert(tx_finish(&j,false));equal(live,"old");clear_job(&j);
 j=make_job();assert(tx_begin(&j));assert(extract(&j,&step,"good.tar",NULL,"sdmc:/3ds/",false));equal(live,"old");assert(tx_publish(&j));assert(tx_finish(&j,true));equal(live,"new");clear_job(&j);
 // Authenticated personal archives fill missing files and preserve existing copies.
 j=make_job();assert(tx_begin(&j));
 assert(extract(&j,&step,"good.tar",NULL,"sdmc:/3ds/",true));assert(!tx_find(live));
 assert(extract(&j,&step,"good.tar",NULL,"sdmc:/vb/",true));assert(tx_find("sdmc:/vb/demo.3dsx")->personal);
 assert(tx_publish(&j));assert(tx_finish(&j,true));equal(live,"new");clear_job(&j);
 // A previous edition has already unpacked the bundle. One missing or changed member forces repair.
 j=make_job();assert(tx_begin(&j));char digest[65],source[PATH_CAP];
 assert(sha256_file(live,digest,&step,&j.cancel));
 step.raw=json_pack("{s:s,s:b,s:s,s:s,s:{s:s,s:s}}","type","downloadUrl","personal",1,
                    "output","%TMP%/bundle.zip","unpackTo","/vb/","members","demo.3dsx",digest,"data/file.bin",digest);
 assert(local_download(&j,&step,source));put("sdmc:/vb/demo.3dsx","mod");
 assert(!local_download(&j,&step,source));assert(extract(&j,&step,"good.tar",NULL,"sdmc:/vb/",true));
 assert(tx_publish(&j));assert(tx_finish(&j,true));equal("sdmc:/vb/demo.3dsx","new");equal("sdmc:/vb/demo.3dsx.forge-backup-1","mod");
 assert(local_download(&j,&step,source));assert(!remove("sdmc:/vb/data/file.bin"));assert(!local_download(&j,&step,source));
 json_decref(step.raw);step.raw=NULL;clear_job(&j);
 // A valid entry followed by a corrupted archive header must fail the whole extraction.
 FILE*f=fopen("truncated.tar","wb");FILE*in=fopen("good.tar","rb");char bytes[1200];size_t n=fread(bytes,1,sizeof bytes,in);assert(n==sizeof bytes);fclose(in);assert(fwrite(bytes,1,n,f)==n);fclose(f);
 j=make_job();assert(tx_begin(&j));assert(!extract(&j,&step,"truncated.tar",NULL,"sdmc:/3ds/",false));assert(tx_finish(&j,false));equal(live,"new");clear_job(&j);
 // Bind digest to original asset filename, not merely any matching hash line.
 App app={.id="demo",.repo="example/demo"};app.j=json_loads("{\"install\":{\"3dsx\":[{\"type\":\"downloadRelease\",\"output\":\"/3ds/demo.3dsx\",\"asset\":\"binary\"}]}}",0,NULL);
 // Even a release marked Old-compatible cannot override a New-only catalog entry.
 json_object_set_new(app.j,"releases",json_pack("{s:{s:s,s:b}}","stable","tag","v1","o3ds",1));
 worker=(Thread)1;
 IS_NEW3DS=false;
 assert(!install_start(&app,false,false) && njobs==0);
 IS_NEW3DS=true;
 Job *compatible=install_start(&app,false,false);
 assert(compatible && compatible->state==JOB_QUEUED);
 json_decref(compatible->release);json_decref(compatible->script);
 memset(compatible,0,sizeof *compatible);njobs=0;worker=NULL;
 json_t*rel=json_loads("{\"assets\":{\"binary\":{\"name\":\"original.3dsx\"}}}",0,NULL);
 j=make_job();j.app=&app;j.release=rel;assert(tx_begin(&j));stage(&j,live,"abc");step.raw=json_loads("{\"type\":\"verifySha256\",\"file\":\"/3ds/demo.3dsx\"}",0,NULL);
 strcpy(sums,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad other.3dsx\n");assert(!run_step(&j,&step));equal(live,"new");
 json_t *binary=json_object_get(json_object_get(rel,"assets"),"binary");json_object_set_new(binary,"sumsName",json_string("other.3dsx"));
 assert(!run_step(&j,&step));json_object_set_new(binary,"sha256",json_string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
 assert(run_step(&j,&step));
 strcpy(sums,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad *original.3dsx\r\n");assert(run_step(&j,&step));j.cancel=true;assert(!run_step(&j,&step));assert(tx_finish(&j,false));equal(live,"new");clear_job(&j);json_decref(step.raw);json_decref(rel);json_decref(app.j);
 // Real write callback rejects size overruns, cancellation and space exhaustion.
 f=tmpfile();Dl d={.f=f,.job=&j,.expected=3};j.cancel=false;assert(on_write("abc",1,3,&d)==3);assert(on_write("x",1,1,&d)==0);j.cancel=true;assert(on_write("",1,0,&d)==0);j.cancel=false;d.expected=0;host_free_space=0;assert(on_write("x",1,1,&d)==0);host_free_space=UINT64_MAX;fclose(f);
 // Active job wins over old higher slot; newest serial wins among finished jobs.
 njobs=3;jobs[0]=(Job){.app=&app,.state=JOB_RUNNING,.serial=4};jobs[2]=(Job){.app=&app,.state=JOB_DONE,.serial=2};assert(install_job(&app)==&jobs[0]);jobs[0].state=JOB_DONE;assert(install_job(&app)==&jobs[0]);
 // Main-thread record failure produces negative acknowledgment for worker rollback.
 jobs[0].commit_pending=true;jobs[0].commit_ack=false;host_commit_ok=false;install_poll(NULL);assert(jobs[0].commit_ack&&!jobs[0].commit_ok);host_commit_ok=true;
 // Inject a mid-extraction short write and a final promotion failure.
 j=make_job();assert(tx_begin(&j));host_write_budget=4;assert(!extract(&j,&step,"good.tar",NULL,"sdmc:/3ds/",false));host_write_budget=-1;assert(tx_finish(&j,false));equal(live,"new");clear_job(&j);
 j=make_job();assert(tx_begin(&j));stage(&j,live,"replacement");host_rename_calls=0;host_rename_fail_at=2;assert(!tx_publish(&j));host_rename_fail_at=0;assert(tx_finish(&j,false));equal(live,"new");clear_job(&j);
 // Real run() + install_poll() on a failed durable metadata commit restores published files.
 {TxFile target={0};strcpy(target.stage,"sdmc:/source.tar");assert(copy_file("good.tar",&target)&&strlen(target.digest)==64);}
 app.j=json_loads("{\"install\":{\"3dsx\":[]}}",0,NULL);
 memset(jobs,0,sizeof jobs);njobs=1;Job *full=&jobs[0];full->app=&app;full->nsteps=1;
 full->steps[0].raw=json_loads("{\"type\":\"extractFile\",\"file\":\"/source.tar\",\"output\":\"/3ds/\"}",0,NULL);
 put(live,"old-again");host_auto_ack=true;host_commit_ok=false;run(full);assert(full->state==JOB_FAILED);equal(live,"old-again");json_decref(full->steps[0].raw);clear_job(full);
 // Uninstall, FBI-style. A 3DSX app: "uninstall only" removes the files it installed and
 // keeps the port's data; the record is forgotten only when the main thread saves that.
 json_t *record=json_pack("{s:[s],s:{},s:[]}","files",live,"hashes","dirs");put("sdmc:/3ds/user.dat","user-save");
 memset(full,0,sizeof *full);full->app=&app;full->uninstall=true;full->record=json_incref(record);run_uninstall(full);assert(full->state==JOB_FAILED);clear_job(full);
 put(live,"old-again");host_commit_ok=true;memset(full,0,sizeof *full);full->app=&app;full->uninstall=true;full->record=json_incref(record);run_uninstall(full);assert(full->state==JOB_DONE);assert(!path_exists(live));equal("sdmc:/3ds/user.dat","user-save");clear_job(full);json_decref(record);
 // A changed default configuration survives ordinary uninstallation, even
 // when a size/mtime cache hit would have returned the previous digest.
 const char *edited="sdmc:/3ds/options.ini", *data="sdmc:/3ds/unmodified.bin", *legacy="sdmc:/3ds/unknown.dat";
 put(edited,"abc");put(data,"abc");put(legacy,"old");
 char initial[65];JobStep hashstep={0};volatile bool stop=false;assert(sha256_file(edited,initial,&hashstep,&stop));
 put(edited,"xyz");hash_cache_put(edited,initial);
 record=json_pack("{s:[s,s,s],s:{s:s,s:s},s:[]}","files",edited,data,legacy,"hashes",edited,initial,data,initial,"dirs");
 memset(full,0,sizeof *full);full->app=&app;full->uninstall=true;full->record=record;run_uninstall(full);
 assert(full->state==JOB_DONE && full->warnings==2 && !path_exists(data));equal(edited,"xyz");equal(legacy,"old");clear_job(full);
 puts("PASS: uninstall preserves edited files and unverified user data, even with a stale hash cache");
 // A CIA: "uninstall only" deletes the title and its ticket; every file stays.
 host_title=0x0004000012345600ULL;host_tickets_deleted=0;put(live,"data");
 record=json_pack("{s:[s,s],s:{},s:[]}","files","title:0004000012345600",live,"hashes","dirs");
 memset(full,0,sizeof *full);full->app=&app;full->uninstall=true;full->record=json_incref(record);run_uninstall(full);
 assert(full->state==JOB_DONE && !host_title && host_tickets_deleted==1);equal(live,"data");clear_job(full);
 // "Uninstall and delete files": the port's folder and personal data go too, never /3ds itself,
 // another top folder or the store's own folder.
 assert(mkdirs("sdmc:/3ds/PortX/saves/slot1.sav",true));put("sdmc:/3ds/PortX/saves/slot1.sav","s");put("sdmc:/3ds/PortX/game.rom","r");
 assert(mkdirs("sdmc:/vb/a.vb",true));put("sdmc:/vb/a.vb","rom");put("sdmc:/vb/keep.vb","other");
 host_title=0x0004000012345600ULL;
 memset(full,0,sizeof *full);full->app=&app;full->uninstall=true;full->record=json_incref(record);
 full->purge=json_pack("[s,s,s,s,s]","sdmc:/3ds/PortX","sdmc:/vb/a.vb","sdmc:/3ds",DATA_DIR,"sdmc:/vb");run_uninstall(full);
 assert(full->state==JOB_DONE && !host_title);assert(!path_exists("sdmc:/3ds/PortX"));assert(!path_exists("sdmc:/vb/a.vb"));assert(!path_exists(live));
 equal("sdmc:/vb/keep.vb","other");assert(path_exists(DATA_DIR));json_decref(full->purge);clear_job(full);json_decref(record);json_decref(app.j);
 // Mid-entry cancellation leaves the previous installed bytes intact.
 put(live,"keep");j=make_job();assert(tx_begin(&j));host_cancel_on_write=&j;assert(!extract(&j,&step,"good.tar",NULL,"sdmc:/3ds/",false));assert(tx_finish(&j,false));equal(live,"keep");clear_job(&j);
 // Mocked AM: a new title whose record cannot be saved is removed again.
 host_title=0;j=make_job();assert(tx_begin(&j));put("sdmc:/candidate.cia","package");tx.title_id=0x0004000012345600ULL;tx.had_title=false;assert(install_cia(&j,&step,"sdmc:/candidate.cia",false,NULL));tx.cia_attempted=true;assert(host_title);assert(cia_restore(&j));assert(!host_title);assert(tx_finish(&j,false));clear_job(&j);remove("sdmc:/candidate.cia");
 // Pinned hashes bind downloaded bytes before extraction or publication.
 j=make_job();assert(tx_begin(&j));stage(&j,live,"abc");
 assert(verify_download(&j,&step,live,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
 assert(!verify_download(&j,&step,live,"0000000000000000000000000000000000000000000000000000000000000000"));
 assert(tx_finish(&j,false));clear_job(&j);
 // Personal data participates in rollback but never in the uninstall inventory.
 const char *personal="sdmc:/3ds/personal.bin";
 j=make_job();assert(tx_begin(&j));stage(&j,personal,"personal");tx_find(personal)->personal=true;
 assert(tx_publish(&j));assert(json_array_size(j.files)==0);assert(tx_finish(&j,true));equal(personal,"personal");clear_job(&j);
 // Existing personal data is preserved without accessing its download URL.
 j=make_job();assert(tx_begin(&j));step.raw=json_loads("{\"type\":\"downloadUrl\",\"personal\":true,\"output\":\"/3ds/personal.bin\"}",0,NULL);
 assert(run_step(&j,&step));assert(tx.count==0);assert(tx_finish(&j,true));equal(personal,"personal");clear_job(&j);json_decref(step.raw);
 // A file appearing after staging is preserved; transaction rollback removes no user bytes.
 j=make_job();assert(tx_begin(&j));stage(&j,personal,"replacement");tx_find(personal)->personal=true;
 assert(!tx_publish(&j));assert(tx_finish(&j,false));equal(personal,"personal");clear_job(&j);
 remove(personal);j=make_job();assert(tx_begin(&j));stage(&j,personal,"new");tx_find(personal)->personal=true;assert(tx_publish(&j));assert(tx_finish(&j,false));assert(!path_exists(personal));clear_job(&j);
 test_found_on_sd();
 puts("install integrity: 30 scenario groups passed (isolated host fixture; AM mocked)");return 0;
}
