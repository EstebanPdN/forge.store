#!/usr/bin/env python3
"""Production cache replacement on a filesystem that cannot overwrite by rename."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[1]
source=r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static int fail_promotion;
static int fat_rename(const char *from,const char *to){
 if(!access(to,F_OK)){errno=EEXIST;return -1;}
 if(fail_promotion&&strstr(from,".tmp")){errno=EIO;return -1;}
 return rename(from,to);
}
#define rename fat_rename
#include "reader_cache.c"
#undef rename
int main(void){
 size_t n;char*p;
 assert(reader_cache_save("cache",100,"old",3,100));
 assert(reader_cache_save("cache",101,"new",3,100));
 p=reader_cache_load("cache",102,60,100,&n);assert(p&&n==3&&!strcmp(p,"new"));free(p);
 fail_promotion=1;assert(!reader_cache_save("cache",103,"broken",6,100));
 p=reader_cache_load("cache",104,60,100,&n);assert(p&&n==3&&!strcmp(p,"new"));free(p);
 assert(access("cache.tmp",F_OK)!=0);assert(access("cache.bak",F_OK)!=0);
 unsigned char zip[128],head[20]={0};uLongf z=sizeof zip;
 const char *text="compressed page"; const unsigned len=strlen(text);
 assert(compress2(zip,&z,(const unsigned char *)text,len,9)==Z_OK);
 memcpy(head,"FGZ2",4);put(head+4,100,8);put(head+12,len,4);put(head+16,crc32(0,(const unsigned char*)text,len),4);
 for(int mode=0;mode<6;mode++){
  FILE *f=fopen("page","wb");assert(f);put(head+12,mode==2?len-1:mode==3?len+1:len,4);
  if(mode==5)head[16]^=1;
  fwrite(head,1,20,f);fwrite(zip,1,mode==1?z-1:z,f);if(mode==4)fputc(1,f);fclose(f);
  p=reader_cache_load("page",101,60,100,&n);
  if(!mode)assert(p&&n==len&&!strcmp(p,text));else assert(!p&&!n);free(p);
 }
 puts("PASS: compressed pages, truncation, length, trailing bytes and CRC");
 puts("PASS: FAT cache replacement and failed-promotion recovery preserve the last complete response; ASan/UBSan");
}
'''
with tempfile.TemporaryDirectory(prefix='forge-cache-fs-') as temp:
 p=Path(temp);(p/'test.c').write_text(source)
 subprocess.run(['clang','-std=gnu11','-g','-O1','-fsanitize=address,undefined','-I'+str(root/'source'),'-I/opt/homebrew/include',str(p/'test.c'),str(root/'source/assets.c'),'-DASSETS_HOST_TEST','-L/opt/homebrew/lib','-ljansson','-lz','-o',str(p/'test')],check=True)
 subprocess.run([str(p/'test')],cwd=p,check=True)
