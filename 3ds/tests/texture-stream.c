// Real Sheet and production queue/decoder; SDK textures/events are host adapters.
#include "gfx.h"
#include "assets.h"
#include <assert.h>
#include <zlib.h>
#include <unistd.h>
static _Atomic bool gate;
void bg_wait(void){while(gate)usleep(100);}
// Force the narrow publication window between the first failed read and the
// decoder's availability check, without relying on host thread scheduling.
static _Atomic bool publish_after_miss;
static unsigned char *read_with_publication(const char *path,size_t *n,size_t max){
 unsigned char *data=asset_read(path,n,max);
 if(!data && publish_after_miss){
  assert(!strcmp(path,"romfs:/gfx/late.ftx"));
  assert(!rename("staged.fpk","packs/late-pack.fpk"));asset_pack_publish(0);
  publish_after_miss=false;
 }
 return data;
}
#define asset_read read_with_publication
#include "../source/texture_stream.inc"
#undef asset_read
static void *run_loader(void*p){loader_main(p);return NULL;}
static void drain(void){
 for(int i=0;i<10000&&npending;i++){sheets_pump();usleep(100);}
 assert(!npending);
}
int main(void){
 LightLock_Init(&q_lock);LightEvent_Init(&q_event,0);LightEvent_Init(&upload_event,0);
 size_t n;unsigned char*bytes=sheet_file("sheet.ftx",&n,1024*1024);assert(bytes);
 Sheet s={0};assert(decode_bytes(&s,bytes,n));assert(s.size==8*8*4);sheet_free(&s);
 for(size_t i=0;i<n;i++)assert(!decode_bytes(&s,bytes,i));
 unsigned char saved=bytes[8];bytes[8]=5;assert(!decode_bytes(&s,bytes,n));bytes[8]=saved;
 saved=bytes[4];bytes[4]=7;assert(!decode_bytes(&s,bytes,n));bytes[4]=saved;
 saved=bytes[16];bytes[16]=9;assert(!decode_bytes(&s,bytes,n));bytes[16]=saved;
 const unsigned char*bank=bank_entry("romfs:/gfx/banner/demo-bg.ftx",&n);assert(bank&&decode_bytes(&s,bank,n));sheet_free(&s);
 assert(!bank_entry("romfs:/gfx/banner/missing-bg.ftx",&n));
 unsigned at=read32(banner_bank+12+64);memset(banner_bank+12+64,255,4);
 assert(!bank_entry("romfs:/gfx/banner/demo-bg.ftx",&n));memcpy(banner_bank+12+64,&at,4);
 Sheet a={0},b={0},c={0};
 sheet_prefetch(&a,"sheet.ftx");sheet_prefetch(&b,"sheet.ftx");sheet_request(&c,"sheet.ftx");
 assert(nqueue==3&&queue[0]==&c&&queue[1]==&a&&queue[2]==&b);
 sheet_request(&b,"sheet.ftx");assert(queue[0]==&b&&nqueue==3&&npending==3);
 sheet_free(&a);assert(a.discard);sheet_request(&a,"sheet.ftx");assert(!a.discard&&npending==3);
 pthread_t thread;gate=true;assert(!pthread_create(&thread,NULL,run_loader,NULL));
 usleep(2000);sheet_free(&a);gate=false;drain();
 assert(a.state==SHEET_EMPTY&&b.state==SHEET_READY&&c.state==SHEET_READY);
 assert(!a.loads&&b.loads==1&&c.loads==1);
 sheet_request(&b,"sheet.ftx");assert(!npending&&b.loads==1);
 sheet_free(&b);sheet_request(&b,"sheet.ftx");drain();assert(b.loads==2);
 sheet_free(&b);sheet_free(&c);
 // Publish decoded pixels, cancel before upload, then immediately re-request.
 sheet_request(&a,"sheet.ftx");
 for(int i=0;i<10000&&a.state==SHEET_QUEUED;i++)usleep(100);
 assert(a.state==SHEET_DECODED);sheet_free(&a);sheet_request(&a,"sheet.ftx");drain();
 assert(a.state==SHEET_READY&&a.loads==1);sheet_free(&a);
 loader_quit=true;LightEvent_Signal(&q_event);LightEvent_Signal(&upload_event);pthread_join(thread,NULL);
 // Queue overflow and repeated promotion must not duplicate pointers.
 Sheet many[QMAX+1]={0};
 for(int i=0;i<QMAX+1;i++)sheet_prefetch(&many[i],"sheet.ftx");
 assert(nqueue==QMAX&&npending==QMAX&&many[QMAX].state==SHEET_EMPTY);
 for(int i=0;i<QMAX;i++)sheet_request(&many[i],"sheet.ftx");
 assert(nqueue==QMAX&&npending==QMAX);
 loader_quit=false;assert(!pthread_create(&thread,NULL,run_loader,NULL));drain();
 for(int i=0;i<QMAX;i++){assert(many[i].state==SHEET_READY&&many[i].loads==1);sheet_free(&many[i]);}
 // A sheet whose pack is still downloading fails quietly, asks for its pack, and loads by
 // itself once the pack is published (no new request from the caller).
 Sheet late={0};sheet_request(&late,"romfs:/gfx/late.ftx");drain();
 assert(late.state==SHEET_FAILED&&late.wait_pack==1&&nwaiting==1&&asset_take_wanted()==0);
 sheets_pump();assert(late.state==SHEET_FAILED);
 Sheet raced={0};publish_after_miss=true;
 assert(sheet_load_now(&raced,"romfs:/gfx/late.ftx")&&!publish_after_miss);
 assert(raced.state==SHEET_READY&&raced.loads==1&&!raced.wait_pack);sheet_free(&raced);
 // A saturated queue postpones the wake-up until uploads make room.
 gate=true;
 for(int i=0;i<QMAX;i++)sheet_prefetch(&many[i],"sheet.ftx");
 sheets_pump();assert(late.state==SHEET_FAILED&&nwaiting==1);
 gate=false;drain();sheets_pump();drain();assert(!nwaiting);
 for(int i=0;i<QMAX;i++)sheet_free(&many[i]);
 assert(late.state==SHEET_READY&&late.arrived_ms&&late.loads==2);sheet_free(&late);
 Sheet gone={0};sheet_prefetch(&gone,"romfs:/gfx/absent.ftx");drain();
 assert(gone.state==SHEET_FAILED&&!gone.wait_pack&&!nwaiting&&asset_take_wanted()==-1);sheet_free(&gone);
 loader_quit=true;LightEvent_Signal(&q_event);LightEvent_Signal(&upload_event);pthread_join(thread,NULL);
 free(bytes);free(banner_bank);
 puts("PASS: production FTX/bank bounds, priority, cancellation before/after decode, reacquire, queue overflow, late pack arrival and shutdown");
}
