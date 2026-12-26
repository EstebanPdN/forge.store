#include "reader_cache.h"
#include "assets.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
static uint64_t get(const unsigned char *p,int n){uint64_t v=0;for(int i=n-1;i>=0;i--)v=(v<<8)|p[i];return v;}
static void put(unsigned char *p,uint64_t v,int n){for(int i=0;i<n;i++){p[i]=(unsigned char)v;v>>=8;}}
// The on-disk cache remains FGH2. Bundled pages can deflate the same body
// independently, keeping lookup keys and timestamps intact. Inflate directly
// into the caller's bounded output buffer even on an Old 3DS.
static bool inflate_page(FILE *f, char *body, size_t n) {
    if (n >= UINT32_MAX) return false;
    z_stream stream = {0};
    stream.next_out = (Bytef *)body;
    stream.avail_out = (uInt)n + 1;
    if (inflateInit(&stream) != Z_OK) return false;
    unsigned char block[4096];
    int rc = Z_OK;
    while (rc == Z_OK && stream.avail_out) {
        if (!stream.avail_in) {
            stream.next_in = block;
            stream.avail_in = (uInt)fread(block,1,sizeof block,f);
            if (!stream.avail_in) break;
        }
        rc = inflate(&stream, Z_NO_FLUSH);
    }
    bool ok = rc == Z_STREAM_END && stream.total_out == n && !stream.avail_in;
    inflateEnd(&stream);
    return ok;
}
char *reader_cache_load(const char *path,uint64_t now,uint64_t ttl,size_t limit,size_t *length){
    if(length)*length=0;
    FILE *f=asset_fopen(path);if(!f)return NULL;
    unsigned char header[20];char *body=NULL;
    if(fread(header,1,sizeof header,f)!=sizeof header)goto end;
    bool compressed=!memcmp(header,"FGZ2",4);
    if(!compressed&&memcmp(header,"FGH2",4))goto end;
    uint64_t saved=get(header+4,8);size_t n=(size_t)get(header+12,4);
    if(now<saved||now-saved>=ttl||!n||n>limit||n==SIZE_MAX)goto end;
    body=malloc(n+1);if(!body)goto end;
    if((compressed?!inflate_page(f,body,n):fread(body,1,n,f)!=n)||fgetc(f)!=EOF||ferror(f)||crc32(0,(unsigned char *)body,n)!=(uint32_t)get(header+16,4)){
        free(body);body=NULL;goto end;
    }
    body[n]=0;if(length)*length=n;
end:fclose(f);return body;
}
bool reader_cache_save(const char *path,uint64_t now,const char *body,size_t length,size_t limit){
    if(!body||!length||length>limit||length>UINT32_MAX||strlen(path)>400)return false;
    unsigned char header[20];memcpy(header,"FGH2",4);put(header+4,now,8);put(header+12,length,4);put(header+16,crc32(0,(const unsigned char *)body,length),4);
    char temp[410];snprintf(temp,sizeof temp,"%s.tmp",path);FILE *f=fopen(temp,"wb");if(!f)return false;
    bool ok=fwrite(header,1,sizeof header,f)==sizeof header&&fwrite(body,1,length,f)==length;
    if(fclose(f))ok=false;
    if(ok && rename(temp,path)!=0){
        // libctru/FAT cannot overwrite an existing destination. Retain the old
        // complete cache until its replacement is ready, then restore on failure.
        char backup[414];snprintf(backup,sizeof backup,"%s.bak",path);
        remove(backup);
        if(rename(path,backup)!=0)ok=false;
        else if(rename(temp,path)!=0){rename(backup,path);ok=false;}
        else remove(backup);
    }
    if(!ok)remove(temp);
    return ok;
}
