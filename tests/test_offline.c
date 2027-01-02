/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <infiltratr/filesystem_module_v2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dlfcn.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <time.h>
typedef struct {int fd;uint32_t sector;uint64_t bytes;unsigned writes,fail_flush;} Media;
static int rd(void *ctx,uint64_t at,void *p,uint32_t n)
{
    Media *m=ctx;
    if(at%m->sector || n%m->sector || n>m->sector || at>m->bytes || n>m->bytes-at)return -1;
    return pread(m->fd,p,n,(off_t)at)==(ssize_t)n?0:-1;
}
static int wr(void *ctx,uint64_t at,const void *p,uint32_t n)
{
    Media *m=ctx;
    if(at%m->sector || n%m->sector || n>m->sector || at>m->bytes || n>m->bytes-at)return -1;
    ++m->writes;
    return pwrite(m->fd,p,n,(off_t)at)==(ssize_t)n?0:-1;
}
static int flush(void *ctx){
    Media *m=ctx;
    if(fsync(m->fd))return -1;
    return m->fail_flush&&!--m->fail_flush?-1:0;
}
static void *allocate(void *ctx,size_t n){(void)ctx;return malloc(n);}
static void release(void *ctx,void *p){(void)ctx;free(p);}
static int entropy(void *ctx,void *p,uint32_t n)
{(void)ctx;return getrandom(p,n,0)==(ssize_t)n?0:-1;}
static uint64_t clock_ns(clockid_t id)
{
    struct timespec ts;
    if(clock_gettime(id,&ts)!=0)return 0u;
    return (uint64_t)ts.tv_sec*1000000000ull+(uint64_t)ts.tv_nsec;
}
static uint64_t real_ns(void *ctx){(void)ctx;return clock_ns(CLOCK_REALTIME);}
static uint64_t mono_ns(void *ctx){(void)ctx;return clock_ns(CLOCK_MONOTONIC);}
static int cancelled(void *ctx){(void)ctx;return 0;}
#define CHECK(x) do {if(!(x)){fprintf(stderr,"VMFS6 format line %d: %s\n",__LINE__,#x);goto done;}}while(0)
int main(int argc,char **argv)
{
    if(argc!=4)return 2;
    void *lib=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    if(!lib){fprintf(stderr,"%s\n",dlerror());return 2;}
    IfsFsModuleApiEntryV2 get=NULL;
    void *symbol=dlsym(lib,IFS_FS_COMMON_EXPORT_V2);
    if(!symbol || sizeof(get)!=sizeof(symbol))return 2;
    memcpy(&get,&symbol,sizeof(get));
    const IfsFsModuleApiV2 *api=get();
    if(!ifs_fs_api_v2_valid(api,"vmfs6"))return 2;
    const IfsFsCoreOpsV2 *core=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_CORE);
    const IfsFsVolumeOpsV2 *vol=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_VOLUME);
    if(!core || !vol || !vol->format)return 2;
    Media m={.sector=(uint32_t)strtoul(argv[3],NULL,10),.bytes=512ull*1024u*1024u};
    uint32_t variant=6;
    m.fd=open(argv[2],O_CREAT|O_EXCL|O_NOFOLLOW|O_RDWR,0600);
    if(m.fd<0)return 2;
    int result=1;
    CHECK(ftruncate(m.fd,(off_t)m.bytes)==0);
    IfsFsHostRuntimeV2 h={
        .abi_version=IFS_FS_HOST_ABI_V2,.structure_bytes=sizeof(h),
        .capabilities=IFS_FS_HOST_EXCLUSIVE|IFS_FS_HOST_DURABLE|
                      IFS_FS_HOST_CLOCK|IFS_FS_HOST_CANCEL,
        .volume_bytes=m.bytes,.logical_sector_bytes=m.sector,
        .physical_sector_bytes=m.sector,.maximum_transfer_bytes=m.sector,
        .context=&m,.read_at=rd,.write_at=wr,.flush=flush,
        .allocate=allocate,.release=release,.random_bytes=entropy,
        .monotonic_ns=mono_ns,.realtime_ns=real_ns,.cancelled=cancelled
    },ro=h;
    ro.capabilities=IFS_FS_HOST_READ_ONLY|IFS_FS_HOST_CLOCK|IFS_FS_HOST_CANCEL;
    ro.write_at=NULL;ro.flush=NULL;
    CHECK(ifs_fs_host_v2_valid(&h) && ifs_fs_host_v2_valid(&ro));
    CHECK(vol->format(&ro,variant,NULL,0)==IFS_FS_ACCESS);
    CHECK(vol->format(&h,3,NULL,0)==IFS_FS_UNSUPPORTED&&!m.writes);
    IfsFsVolumeInfoV2 info={.structure_bytes=sizeof(info)};
    void *mount=NULL,*other=NULL;
    CHECK(!vol->format(&h,variant,"TEST",0));
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(core->mount(&ro,&other,&info)==IFS_FS_BUSY&&!other);
    CHECK(vol->format(&h,variant,NULL,0)==IFS_FS_BUSY);
    static uint8_t src[16515075],got[16515075];
    for(unsigned j=0;j<sizeof(src);j++)src[j]=(uint8_t)((j>>12)^j^0xa5);
    CHECK(!core->create(mount,"/large",IFS_FS_ENTRY_FILE));
    CHECK(!core->write(mount,"/large",0,src,4096));
    CHECK(!core->create(mount,"/blocker",IFS_FS_ENTRY_FILE));
    CHECK(!core->write(mount,"/blocker",0,"KEEP",4));
    CHECK(!core->write(mount,"/large",4096,src+4096,sizeof(src)-4096));
    CHECK(!core->rename(mount,"/large","/long-filename-across-slots.bin"));
    CHECK(!core->write(mount,"/long-filename-across-slots.bin",4093,"ABCDEF",6));
    memcpy(src+4093,"ABCDEF",6);
    uint64_t count=0;
    CHECK(!vol->check(mount,0,&count)&&!count);
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&ro,&mount,&info));
    CHECK(!core->read(mount,"/long-filename-across-slots.bin",0,got,sizeof(got)));
    CHECK(!memcmp(got,src,sizeof(got)));
    CHECK(!vol->check(mount,0,&count)&&!count);
    CHECK(!core->unmount(mount));
    const IfsFsDefragOpsV2 *d=(const void *)ifs_fs_group_v2(api,IFS_FS_GROUP_DEFRAG);
    CHECK(d&&d->recover&&d->plan&&d->verify&&d->execute);
    /* Mapper walks the whole namespace, including type-5 descriptors.
     * Derive the expected size from the directory and compare against a
     * direct read. A successful map must not permit planner writes. */
    CHECK(d->map && !core->mount(&ro,&mount,&info));
    const unsigned before_metadata=m.writes;
    unsigned internal=0;
    for(uint32_t ix=0;ix<32;++ix){
        char name[256],internal_path[260];
        IfsFsEntryV2 entry={.structure_bytes=sizeof entry,.name=name,.name_capacity=sizeof name};
        int status=core->directory_entry(mount,"/",ix,&entry);
        if(status==IFS_FS_END)break;
        CHECK(!status);
        if(name[0]!='.' || !strstr(name,".sf"))continue;
        CHECK(snprintf(internal_path,sizeof internal_path,"/%s",name)>0);
        IfsFsExtentV2 run[1];
        uint32_t num=0;
        CHECK(!d->map(mount,internal_path,0,run,1,&num) && num==1);
        CHECK(!run->logical_offset && run->length==entry.size_bytes && !run->flags);
        CHECK(run->physical_offset<=m.bytes && run->length<=m.bytes-run->physical_offset);
        unsigned char expected[512],actual[512];
        CHECK(pread(m.fd,expected,sizeof expected,(off_t)run->physical_offset)==(ssize_t)sizeof expected);
        CHECK(!core->read(mount,internal_path,0,actual,sizeof actual));
        CHECK(!memcmp(expected,actual,sizeof actual));
        CHECK(d->map(mount,internal_path,1,run,1,&num)==IFS_FS_END && !num);
        void *bad_plan=NULL;
        CHECK(d->plan(mount,internal_path,0,&bad_plan)!=IFS_FS_OK && !bad_plan);
        ++internal;
    }
    CHECK(internal==5 && m.writes==before_metadata);
    /* The desktop only offers operations for a successful read-only plan.
     * Previewing either policy must never authorise execution on this mount
     * or enable reuse of a preview handle on another session. */
    void *preview=NULL;
    CHECK(!core->mount(&ro,&other,&info));
    for(unsigned policy=0;policy<=10;policy+=10){
        void *second=NULL,*duplicate=NULL;
        uint64_t moved=1;
        CHECK(!d->plan(mount,"/",policy,&preview)&&preview);
        CHECK(!d->plan(other,"/",policy,&second)&&second&&second!=preview);
        CHECK(d->plan(mount,"/",policy,&duplicate)==IFS_FS_BUSY&&!duplicate);
        CHECK(d->execute(mount,preview,&moved)==IFS_FS_ACCESS&&!moved);
        CHECK(d->verify(other,preview)==IFS_FS_INVALID);
        d->release_plan(other,second);
        d->release_plan(mount,preview);
        CHECK(m.writes==before_metadata);
    }
    CHECK(!core->unmount(other)&&!core->unmount(mount));
    CHECK(!core->mount(&h,&mount,&info));
    void *fresh=NULL;
    uint64_t stale_bytes=1;
    CHECK(!d->plan(mount,"/",0,&fresh)&&fresh&&fresh!=preview);
    CHECK(d->execute(mount,preview,&stale_bytes)==IFS_FS_INVALID&&!stale_bytes);
    d->release_plan(mount,fresh);
    CHECK(m.writes==before_metadata&&!core->unmount(mount));
    const char *path="/long-filename-across-slots.bin";
    for(unsigned policy=0;policy<=10;policy+=10){
        for(unsigned fault=1;fault<=5;fault++){
            CHECK(!core->mount(&h,&mount,&info));
            /* Replacing the same two blocks twice may naturally join
             * the original neighbours. Split only a contiguous file,
             * then require two actual physical runs before injection. */
            IfsFsExtentV2 initial[2];unsigned used=0;
            CHECK(!d->map(mount,path,0,initial,2,&used));
            if(used==1){
                CHECK(!core->write(mount,path,8388608,src+8388608,4096));
                CHECK(!d->map(mount,path,0,initial,2,&used));
            }
            CHECK(used==2);
            void *plan=NULL;uint64_t moved=0;
            CHECK(!d->plan(mount,"/",policy,&plan)&&plan);
            CHECK(core->write(mount,path,0,"X",1)==IFS_FS_BUSY);
            CHECK(d->verify(mount,plan)==IFS_FS_BUSY);
            if(fault<=4){
                m.fail_flush=fault;
                int rc=d->execute(mount,plan,&moved);
                if(rc!=IFS_FS_IO_ERROR||m.fail_flush)fprintf(stderr,"policy=%u fault=%u remaining=%u rc=%d\n",policy,fault,m.fail_flush,rc);
                CHECK(rc==IFS_FS_IO_ERROR&&!m.fail_flush);
            }else{
                CHECK(!d->execute(mount,plan,&moved)&&moved>=sizeof(src));
                CHECK(!d->verify(mount,plan));
                IfsFsExtentV2 range[2];unsigned n=0;
                CHECK(!d->map(mount,path,0,range,2,&n)&&n==1&&range->length==sizeof(src));
            }
            d->release_plan(mount,plan);
            CHECK(d->verify(mount,plan)==IFS_FS_INVALID);
            CHECK(!core->unmount(mount));
            CHECK(!core->mount(&h,&mount,&info));
            CHECK(!d->recover(mount,0,&count)&&count==(fault>=2&&fault<=3));
            CHECK(!d->recover(mount,0,&count)&&!count);
            CHECK(!vol->check(mount,0,&count)&&!count);
            CHECK(!core->read(mount,path,0,got,sizeof(got))&&!memcmp(got,src,sizeof(got)));
            CHECK(!core->read(mount,"/blocker",0,got,4)&&!memcmp(got,"KEEP",4));
            CHECK(!core->unmount(mount));
        }
        printf("VMFS6 sector %u policy %u four interruption points, two repairs PASS\n",m.sector,policy);
    }
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(!core->create(mount,"/tail",IFS_FS_ENTRY_FILE));
    CHECK(!core->write(mount,"/tail",0,src,8192));
    CHECK(!core->truncate(mount,"/tail",511));
    CHECK(!core->write(mount,"/tail",65536,"Z",1));
    CHECK(!core->read(mount,"/tail",0,got,65537)&&!memcmp(got,src,511)&&got[65536]=='Z');
    for(unsigned i=511;i<65536;i++)CHECK(!got[i]);
    CHECK(!core->remove(mount,"/tail"));
    for(unsigned i=0;i<22;i++){
        char large_name[130];
        memset(large_name,'x',sizeof(large_name));
        large_name[0]='/';large_name[128]=(char)('A'+i);large_name[129]=0;
        CHECK(!core->create(mount,large_name,IFS_FS_ENTRY_FILE));
        CHECK(!core->write(mount,large_name,0,large_name,129));
    }
    CHECK(!core->create(mount,"/independent.txt",IFS_FS_ENTRY_FILE));
    CHECK(!core->write(mount,"/independent.txt",0,"vmfs-six-proof",14));
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&ro,&mount,&info));
    CHECK(core->read(mount,"/tail",0,got,1)==IFS_FS_NOT_FOUND);
    for(unsigned i=0;i<22;i++){
        char large_name[130];
        memset(large_name,'x',sizeof(large_name));
        large_name[0]='/';large_name[128]=(char)('A'+i);large_name[129]=0;
        CHECK(!core->read(mount,large_name,0,got,129)&&!memcmp(got,large_name,129));
    }
    printf("VMFS6 sector %u 22 additional 128-byte names across directory boundaries PASS\n",m.sector);
    CHECK(!core->unmount(mount));
    printf("VMFS6 single-extent format and ownership validation sector %u PASS\n",m.sector);
    result=0;
done:
    close(m.fd);dlclose(lib);return result;
}
