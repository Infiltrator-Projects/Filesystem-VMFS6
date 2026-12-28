/* SPDX-License-Identifier: GPL-3.0-or-later
 * Offline VMFS6, a single LVM extent. The FDC, FBB and root directory
 * are addressed through ordinary native descriptors. Field offsets
 * follow weafon/vmfs6-tool 84e094a (libvmfs, GPL). Direct file blocks
 * use both halves of the 64-bit VMFS6 item identifier.
 */
enum { MB=1048576, FDC=7, FBB=8, ROOT=9, FIRST=13, HEAD=65536, ITEMS=32,
       SYS=6, FILES=ITEMS-SYS-1, MAX_BLOCKS=1792, NAME_LIMIT=128,
       LEGACY_SIZE=0x13000, ROOT_SIZE=0x14000 };
typedef struct {
    unsigned slot,generation,size,stamp,len,count;
    char name[NAME_LIMIT+1];
    unsigned at[PTR_COUNT];
} File;
typedef struct {
    unsigned total,created,root_bytes,slots;
    uint8_t volume[16],lvm[16],uuid[16],label[28];
    File file[FILES];
} State;
typedef struct {uint8_t fd[ITEMS],block[MAX_BLOCKS];} Ownership;
static void copy(void *d,const void *s,size_t n){uint8_t *p=d;const uint8_t *q=s;while(n--)*p++=*q++;}
static void p16(uint8_t *p,unsigned x){p[0]=(uint8_t)x;p[1]=(uint8_t)(x>>8);}
static void p32(uint8_t *p,unsigned x){p16(p,x);p16(p+2,x>>16);}
static void p64(uint8_t *p,uint64_t x){p32(p,(unsigned)x);p32(p+4,(unsigned)(x>>32));}
static void *reserve(const Volume *v,size_t n){return v->h->allocate(v->h->context,n);}
static void release(const Volume *v,void *p){if(p)v->h->release(v->h->context,p);}
static unsigned now(const Volume *v)
{return v->h->realtime_ns?(unsigned)(v->h->realtime_ns(v->h->context)/1000000000u):0;}
static int barrier(const Volume *v){return v->h->flush(v->h->context)?IFS_FS_IO_ERROR:0;}
static unsigned blocks(unsigned n){return n?(n-1)/MB+1:0;}
static uint64_t data_at(unsigned b){return DATA+(uint64_t)b*MB;}
static uint64_t inode_at(unsigned slot){return data_at(FDC)+HEAD+STRIDE+(uint64_t)slot*STRIDE;}
static unsigned fid(unsigned slot){return (slot<<22)|4u;}
static uint64_t block_id(unsigned b)
{return 1u|((uint64_t)(b&511u)<<51)|((uint64_t)(b&~511u)<<6);}
static int geometry(const Volume *v,State *s)
{
    uint64_t bytes=v->h->volume_bytes;
    if(bytes<DATA+SEG||bytes>UINT64_C(2147483648)||bytes%4096)return IFS_FS_UNSUPPORTED;
    zero(s,sizeof(*s));s->root_bytes=ROOT_SIZE;s->slots=FILES;
    s->total=(unsigned)((bytes-DATA)/SEG)*256;
    return 0;
}
static int page_io(const Volume *v,uint64_t at,const uint8_t *page,unsigned n,int verify)
{
    if(v->h->cancelled&&v->h->cancelled(v->h->context))return IFS_FS_BUSY;
    if(!verify){
        int rc=ifs_fs_host_write_bytes_v2(v->h,at,page,n);if(rc)return rc;
    }
    uint8_t check[4096];
    while(n){
        unsigned len=n>sizeof(check)?sizeof(check):n;
        int rc=read_bytes(v->h,at,check,len);if(rc)return rc;
        if(!equal(page,check,len))return verify?IFS_FS_CORRUPT:IFS_FS_IO_ERROR;
        n-=len;at+=len;page+=len;
    }
    return 0;
}
static void uuid_text(uint8_t *p,const uint8_t *id)
{
    const char *hex="0123456789abcdef";
    for(unsigned j=0;j<16;j++){
        if(j==4||j==8||j==10)*p++='-';
        unsigned k=j<8?(j^3):j<10?(j^1):j;
        *p++=(uint8_t)hex[id[k]>>4];*p++=(uint8_t)hex[id[k]&15];
    }
}
static void volume_header(const Volume *v,const State *s,uint8_t *p)
{
    zero(p,4096);p32(p,0xc001d00du);p32(p+4,6);
    copy(p+18,s->label,sizeof(s->label));p32(p+95,(unsigned)(v->h->volume_bytes/256));
    copy(p+130,s->volume,16);
}
static void lvm_header(const State *s,uint8_t *p)
{
    zero(p,4096);p64(p,(uint64_t)s->total*MB);p64(p+8,s->total*2u);
    uuid_text(p+20,s->lvm);copy(p+84,s->lvm,16);
    p32(p+104,s->created);p32(p+116,s->total/256);p32(p+128,s->total/256-1);
    p32(p+136,s->created);p32(p+144,1);
}
static void fs_header(const State *s,uint8_t *p)
{
    zero(p,4096);p32(p,0x2fabf15eu);p32(p+4,6);p[8]=6;copy(p+9,s->uuid,16);
    copy(p+29,s->label,sizeof(s->label));p32(p+157,512);p64(p+161,MB);
    p32(p+169,s->created);copy(p+177,s->lvm,16);
    p32(p+209,HEAD);p32(p+213,1);p32(p+217,65536);
}
static void catalogue_header(uint8_t *p,unsigned n,unsigned head,unsigned bytes,unsigned total)
{
    zero(p,512);p32(p,n);p32(p+4,1);p32(p+8,head);p32(p+12,bytes);
    p32(p+16,STRIDE+n*bytes);p32(p+20,total);p32(p+24,1);
}
static void bitmap(uint8_t *p,uint64_t at,unsigned magic,unsigned n,const uint8_t *taken)
{
    zero(p,STRIDE);p32(p,magic);p64(p+4,at-DATA);
    uint8_t *d=p+MDH;p32(d+4,n);unsigned free=0;
    for(unsigned i=0;i<n;i++)if(!taken||!taken[i]){
        if(!free)p32(d+12,i);
        d[16+i/8]|=(uint8_t)(1u<<(i%8));free++;
    }
    p32(d+8,free);
}
static int owners(const State *s,Ownership *o)
{
    zero(o,sizeof(*o));
    for(unsigned k=0;k<FIRST;k++)o->block[k]=1;
    for(unsigned i=0;i<SYS;i++)o->fd[i]=1;
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;if(!f->len)continue;
        if(f->slot<SYS||f->slot>=ITEMS||o->fd[f->slot]||
           f->count!=blocks(f->size)||f->count>PTR_COUNT)return IFS_FS_CORRUPT;
        o->fd[f->slot]=1;
        for(unsigned j=0;j<f->count;j++){
            unsigned b=f->at[j];if(b<FIRST||b>=s->total||o->block[b])return IFS_FS_CORRUPT;
            o->block[b]=1;
        }
    }
    return 0;
}
static void make_descriptor(const File *f,unsigned type,uint8_t *p)
{
    zero(p,DESCRIPTOR);p32(p,0x10c00001u);p64(p+4,inode_at(f->slot)-DATA);
    uint8_t *d=p+MDH;
    p32(d,fid(f->slot));p32(d+4,f->generation);p32(d+8,1);p32(d+12,type);
    p64(d+20,f->size);p64(d+28,MB);p64(d+36,f->count);
    p32(d+44,f->stamp);p32(d+48,f->stamp);p32(d+52,f->stamp);
    p32(d+64,type==2?0755:0644);p32(d+68,1);
    for(unsigned j=0;j<f->count;j++)p64(p+PTR_OFFSET+8*j,block_id(f->at[j]));
}
static void system_file(const State *s,unsigned i,File *f)
{
    const char *name=i==0?".":i==1?".fdc.sf":i==2?".fbb.sf":i==3?".pbc.sf":i==4?".pb2.sf":".sbc.sf";
    zero(f,sizeof(*f));f->slot=i;f->generation=i+1;f->stamp=s->created;f->count=1;
    f->size=i?MB:s->root_bytes;f->at[0]=i==0?ROOT:i==1?FDC:i==2?FBB:7+i;
    while(name[f->len]){f->name[f->len]=name[f->len];f->len++;}
}
static unsigned record_offset(unsigned index)
{return 0x11040u+(index/14)*4096u+(index%14)*DIR_RECORD;}
static void dir_record(uint8_t *p,const File *f,unsigned type)
{
    zero(p,DIR_RECORD);
    if(!f->len)return;
    p32(p,type);p32(p+4,fid(f->slot));p32(p+8,f->generation);copy(p+DIR_NAME,f->name,f->len);
}
static void make_directory(const State *s,uint8_t *p)
{
    zero(p,s->root_bytes);
    File f;system_file(s,0,&f);dir_record(p+0x3b8,&f,2);
    f.name[1]='.';f.len=2;dir_record(p+0x4d8,&f,2);
    p[0x10040]=1;
    /* Page zero uses the low nibble. Subsequent pages alternate
     * high and low, followed by a native end marker. */
    if(s->root_bytes==LEGACY_SIZE)p[0x10041]=0x18;
    else{p[0x10041]=0x11;p[0x10042]=0x80;}
    for(unsigned i=1;i<SYS;i++){
        system_file(s,i,&f);dir_record(p+record_offset(i-1),&f,5);
    }
    for(unsigned i=0;i<s->slots;i++)dir_record(p+record_offset(SYS-1+i),s->file+i,3);
}
