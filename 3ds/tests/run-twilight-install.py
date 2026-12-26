"""Run with a directory containing the public CIA and SHA256SUMS.txt, never game data.
The transport reads the release files locally. AM and the SD use the installer host shim.
"""
import hashlib, json, pathlib, subprocess, sys, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
release = pathlib.Path(sys.argv[1]).resolve()
app = next(a for a in json.loads((root/'romfs/catalog.json').read_text())['apps'] if a['id']=='dusklight')
curated = json.loads((root.parent/'catalog/forge-store.json').read_text())['apps']
assert app == next(a for a in curated if a['id']=='dusklight')
assets = app['releases']['stable']['assets']
for asset in assets.values():
    data = (release/asset['name']).read_bytes()
    assert len(data) == asset['size'] and hashlib.sha256(data).hexdigest() == asset['sha256']
catalog = (root/'source/catalog.c').read_text()
paths = catalog[catalog.index('static bool sd_path(const char *p, char *out'):catalog.index('bool catalog_sd_path(')]
paths = paths.replace('sd_path(', 'catalog_path(')
host = (root/'tests/install-host.h').read_text()
check = catalog[catalog.index('bool app_requirement_met('):catalog.index('bool app_installed_cia(')]
host = host.replace('static bool app_requirement_met(App*a,json_t*r) {return false;}',
                    '#include "rom_find.h"\nchar rom_find_root[]="sdmc:";\n' + paths + check)
host = host.replace('host_am_head[64]', 'host_am_head[65536]')
host = host.replace('static void host_cia_parse(', 'static bool cia_head(const u8 *,size_t,u64 *,u16 *);\nstatic void host_cia_parse(')
host = host.replace('*title=0x0004000012345600ULL;*version=1;', 'if (n>64 && cia_head((const u8*)b,n,title,version)) return;')
installer = (root/'source/install.c').read_text().replace('../tests/install-host.h','twilight-host.h')
fixture = r'''
#include <assert.h>
static CURLcode local_release(const char *url, Dl *d, char *err, size_t n) {
    const char *name=strrchr(url,'/');
    assert(name && strstr(url,"/EstebanPdN/twilight-princess-3d/releases/download/"));
    FILE *f=fopen(name+1,"rb");assert(f);
    static char buf[16384];size_t got;
    while ((got=fread(buf,1,sizeof buf,f))) assert(on_write(buf,1,got,d)==got);
    assert(!ferror(f));fclose(f);return CURLE_OK;
}
#define fetch_fast local_release
#define fetch local_release
'''
pos = installer.index('static bool release_url(')
installer = installer[:pos]+fixture+installer[pos:]
test = r'''
static bool path_exists(const char *s){struct stat st;return !stat(s,&st);}
static void svcSleepThread(u64 ns){if(host_auto_ack)install_poll(NULL);}
int main(int argc,char **argv){
    int upgrade=atoi(argv[1]); bool present=atoi(argv[2])!=0;
    json_t *entry=json_load_file("app.json",0,NULL);assert(entry);
    App app={.j=entry,.id="dusklight",.repo=str(entry,"repo"),.folder=str(entry,"folder")};
    worker=(Thread)1;net_ok=host_auto_ack=true;
    if(upgrade){
        host_title=0x000400000d051000ULL;host_version=upgrade==1?1024:upgrade==3?1045:1001;
        host_record=json_pack("{s:s,s:[s]}","version",upgrade==1?"v1.0":upgrade==3?"v1.1":"beta-03","files","title:000400000d051000");
    }
    Job *j=install_start_files(&app,true,false,false);assert(j);run(j);
    if(j->state!=JOB_DONE)fprintf(stderr,"step %d: %s\\n",j->cur,j->error);
    assert(j->state==JOB_DONE && host_title==0x000400000d051000ULL && host_version==json_integer_value(json_object_get(app_release(&app,false),"ciaVersion")));
    assert(j->missing==!present && j->warnings==!present);
    assert(path_exists("sdmc:/3ds/zeldatp"));
    assert(host_am_overwrites==(upgrade!=0));
    return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    p=pathlib.Path(tmp)
    (p/'install-types.h').write_text((root/'source/install.h').read_text().replace('#include "catalog.h"',''))
    (p/'malloc.h').write_text('#include <stdlib.h>\nstatic void *memalign(size_t a,size_t n){void*p=0;return posix_memalign(&p,a,n)?0:p;}\n')
    (p/'twilight-host.h').write_text(host)
    (p/'test.c').write_text('#define FORGE_INSTALL_HOST_TEST\n'+installer+test)
    subprocess.run(['clang','-std=gnu11','-O1','-fsanitize=address,undefined','-Wno-deprecated-declarations','-Wno-format',
                    '-I'+tmp,'-I'+str(root/'source'),'-I'+str(root/'tests'),'-I/opt/homebrew/include','-I/opt/homebrew/opt/libarchive/include',
                    str(p/'test.c'),'-DROM_FIND_HOST_TEST',str(root/'source/rom_find.c'),'-L/opt/homebrew/lib','-L/opt/homebrew/opt/libarchive/lib','-ljansson','-larchive','-lcurl','-lcrypto','-lz','-o',str(p/'test')],check=True)
    for update,case in [(0,'missing'), (0,'valid'), (0,'short'), (0,'wrong-header'),
                        (1,'missing'), (1,'valid'), (2,'legacy'), (2,'valid'), (3,'valid'), (3,'missing')]:
        work=p/f'{update}-{case}'
        sd=work/'sdmc:/3ds'
        (sd/'forge-store').mkdir(parents=True)
        (sd/'dspfirm.cdc').write_bytes(b'fixture')
        (work/'app.json').write_text(json.dumps(app))
        for a in assets.values(): (work/a['name']).symlink_to(release/a['name'])
        # Synthetic header and sparse body only. Never use a real game or save.
        current, legacy = sd/'zeldatp', sd/'DuskLight'
        if update==2:
            legacy.mkdir()
            (legacy/'zelda.twilight').write_bytes(b'DLTWPK01')
            (legacy/'save.dat').write_bytes(b'legacy save')
        if case not in ('missing','legacy'):
            current.mkdir()
            with (current/'data.twilight').open('wb') as data:
                data.write(b'DLTWPK01' if case=='wrong-header' else b'DUSKDATA')
                if case!='short': data.truncate(1048576)
            (current/'save.dat').write_bytes(b'preserve')
        def inventory():
            return {f:hashlib.sha256(f.read_bytes()).digest() for folder in (current,legacy)
                    for f in folder.rglob('*') if f.is_file()}
        before=inventory()
        subprocess.run([p/'test',str(update),str(int(case=='valid'))],cwd=work,timeout=30,check=True)
        assert inventory()==before and legacy.exists()==(update==2)
        record=json.loads((sd/'forge-store/installed.json').read_text())['dusklight']
        assert record['version']==app['releases']['stable']['tag']
        print('PASS', ('fresh','v1.0','beta-03','v1.1')[update], case)
