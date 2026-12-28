/* SPDX-License-Identifier: GPL-3.0-or-later */
static int legal(const char *p,unsigned n)
{
    if(!n||n>NAME_LIMIT||p[0]=='.')return 0;
    for(unsigned j=0;j<n;j++)if(p[j]<' '||p[j]>126||p[j]=='/'||p[j]==92)return 0;
    return 1;
}
static int write_ownership(const Volume *v,const State *s,const Ownership *o,int verify)
{
    uint8_t page[STRIDE];
    uint64_t fb=data_at(FBB)+512,fd=data_at(FDC)+HEAD;
    bitmap(page,fb,0x10c00002u,s->total,o->block);
    int rc=page_io(v,fb,page,STRIDE,verify);if(rc)return rc;
    bitmap(page,fd,0x10c00005u,ITEMS,o->fd);
    return page_io(v,fd,page,STRIDE,verify);
}
static int system_records(const Volume *v,const State *s,int verify)
{
    uint8_t page[STRIDE];
    lvm_header(s,page);
    int rc=page_io(v,VOL+LVM_OFFSET,page,4096,verify);if(rc)return rc;
    fs_header(s,page);rc=page_io(v,data_at(2),page,4096,verify);if(rc)return rc;
    catalogue_header(page,ITEMS,HEAD,DESCRIPTOR,ITEMS);
    rc=page_io(v,data_at(FDC),page,512,verify);if(rc)return rc;
    catalogue_header(page,s->total,512,0,s->total);
    rc=page_io(v,data_at(FBB),page,512,verify);if(rc)return rc;
    for(unsigned j=0;j<SYS;j++){
        File f;system_file(s,j,&f);make_descriptor(&f,j?5:2,page);
        rc=page_io(v,inode_at(j),page,DESCRIPTOR,verify);if(rc)return rc;
        if(j>=3){
            unsigned bytes=j==5?65536:8192;
            unsigned magic=j==3?0x10c00004u:j==4?0x10c00006u:0x10c00003u;
            uint64_t at=data_at(f.at[0]);
            catalogue_header(page,8,HEAD,bytes,j==3?0:8);
            rc=page_io(v,at,page,512,verify);if(rc)return rc;
            bitmap(page,at+HEAD,magic,8,NULL);
            rc=page_io(v,at+HEAD,page,STRIDE,verify);if(rc)return rc;
        }
    }
    return 0;
}
static int decode_regular(Volume *v,const uint8_t *r,File *f)
{
    if(!nonzero(r,DIR_RECORD))return 0;
    unsigned id=le32(r+4);f->slot=id>>22;f->generation=le32(r+8);
    if(le32(r)!=3||f->slot<SYS||f->slot>=ITEMS||fid(f->slot)!=id||!f->generation)
        return IFS_FS_CORRUPT;
    while(f->len<NAME_LIMIT&&r[DIR_NAME+f->len])f->len++;
    if(r[DIR_NAME+f->len])return IFS_FS_UNSUPPORTED;
    if(!legal((const char *)r+DIR_NAME,f->len))return IFS_FS_UNSUPPORTED;
    copy(f->name,r+DIR_NAME,f->len);
    uint8_t raw[DESCRIPTOR];int rc=descriptor(v,id,raw,0);if(rc)return rc;
    uint64_t size=le64(raw+MDH+20);
    if(size>PTR_COUNT*MB)return IFS_FS_UNSUPPORTED;
    f->size=(unsigned)size;f->count=blocks(f->size);f->stamp=le32(raw+MDH+44);
    for(unsigned j=0;j<f->count;j++){
        int hole=0;uint64_t b;
        rc=block_pointer(raw,j,&b,&hole);if(rc)return rc;
        if(hole||b>=v->fbb.total||!(v->used[b/8]&(1u<<(b%8))))return IFS_FS_CORRUPT;
        f->at[j]=(unsigned)b;
    }
    make_descriptor(f,3,raw);return page_io(v,inode_at(f->slot),raw,DESCRIPTOR,1);
}
/* Reconcile allocation against the entire root and all descriptor slots.
 * The only permitted surplus is a single unlinked replacement or retired
 * descriptor. Reject unexplained allocated blocks. Reclamation is
 * performed exclusively by explicit recovery. */
static int inspect(Volume *v,State *s,int *pending)
{
    *pending=0;int rc=geometry(v,s);if(rc)return rc;
    if(v->block!=MB||v->fdc.items!=ITEMS||v->fdc.total!=ITEMS||
       v->fdc.entries!=1||v->fdc.head!=HEAD||v->fbb.total!=s->total||
       v->fbb.items!=s->total||v->fbb.head!=512||v->size!=(uint64_t)s->total*MB)
        return IFS_FS_UNSUPPORTED;
    rc=offline(v);if(rc)return rc;
    uint8_t page[STRIDE];
    rc=read_bytes(v->h,VOL,page,4096);if(rc)return rc;
    copy(s->volume,page+130,16);copy(s->label,page+18,sizeof(s->label));
    copy(s->lvm,v->identity,16);copy(s->uuid,v->identity+16,16);
    volume_header(v,s,page);rc=page_io(v,VOL,page,4096,1);if(rc)return rc;
    rc=read_bytes(v->h,VOL+LVM_OFFSET,page,512);if(rc)return rc;
    s->created=le32(page+104);
    /* Read the native root size before verifying the system descriptors.
     * Preserve the shorter directory on existing 0.2 volumes. */
    rc=read_bytes(v->h,inode_at(0)+MDH+20,page,8);if(rc)return rc;
    uint64_t root_bytes=le64(page);
    if(root_bytes==LEGACY_SIZE){
        s->root_bytes=LEGACY_SIZE;
        s->slots=2*14-(SYS-1);
    }else if(root_bytes!=ROOT_SIZE)return IFS_FS_UNSUPPORTED;
    rc=system_records(v,s,1);if(rc)return rc;
    uint8_t *root=reserve(v,ROOT_SIZE);if(!root)return IFS_FS_NO_MEMORY;
    rc=read_bytes(v->h,data_at(ROOT),root,s->root_bytes);
    for(unsigned i=0;i<s->slots&&!rc;i++){
        File *f=s->file+i;
        rc=decode_regular(v,root+record_offset(SYS-1+i),f);
        if(f->len)for(unsigned j=0;j<i;j++)if(s->file[j].len==f->len&&
            name_match((const uint8_t *)s->file[j].name,f->name,f->len))rc=IFS_FS_CORRUPT;
    }
    if(!rc){make_directory(s,root);rc=page_io(v,data_at(ROOT),root,s->root_bytes,1);}
    release(v,root);if(rc)return rc;
    Ownership o;rc=owners(s,&o);if(rc)return rc;
    unsigned extra=0,orphan=0,accounted=0;
    for(unsigned b=0;b<s->total;b++){
        int used=!!(v->used[b/8]&(1u<<(b%8)));
        if(o.block[b]&&!used)return IFS_FS_CORRUPT;
        if(!o.block[b]&&used)extra++;
    }
    rc=read_bytes(v->h,data_at(FDC)+HEAD,page,STRIDE);if(rc)return rc;
    for(unsigned i=0;i<ITEMS;i++){
        int used=!(page[MDH+16+i/8]&(1u<<(i%8)));
        if(o.fd[i]&&!used)return IFS_FS_CORRUPT;
        if(!o.fd[i]&&used){
            if(++orphan>1)return IFS_FS_CORRUPT;
            uint8_t stale[DESCRIPTOR];
            rc=descriptor(v,fid(i),stale,0);if(rc)return rc;
            if(le32(stale+MDH+12)!=3||le32(stale+MDH+68)!=1||
               le64(stale+MDH+20)>PTR_COUNT*MB||le64(stale+MDH+36)>PTR_COUNT)
                return IFS_FS_CORRUPT;
            File retired={.slot=i,.generation=le32(stale+MDH+4),.size=le32(stale+MDH+20),
                          .stamp=le32(stale+MDH+44),.count=le32(stale+MDH+36)};
            if(!retired.generation||retired.count!=blocks(retired.size))return IFS_FS_CORRUPT;
            uint8_t seen[MAX_BLOCKS]={0};
            for(unsigned j=0;j<retired.count;j++){
                uint64_t b=0;int hole=0;rc=block_pointer(stale,j,&b,&hole);
                if(rc||hole||b<FIRST||b>=s->total||seen[b]||
                   !(v->used[b/8]&(1u<<(b%8))))return IFS_FS_CORRUPT;
                retired.at[j]=(unsigned)b;seen[b]=1;
                if(!o.block[b])accounted++;
            }
            make_descriptor(&retired,3,stale);
            rc=page_io(v,inode_at(i),stale,DESCRIPTOR,1);if(rc)return rc;
        }
    }
    if(extra!=accounted||extra>PTR_COUNT)return IFS_FS_CORRUPT;
    *pending=(extra||orphan);
    return *pending?0:write_ownership(v,s,&o,1);
}
static int format_impl(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(!ifs_fs_host_v2_valid(h))return IFS_FS_INVALID;
    if(h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(variant!=6||flags)return IFS_FS_UNSUPPORTED;
    Volume v={0};ifs_fs_session_copy_host_v2(&v.runtime,h);v.h=&v.runtime;
    State *s=reserve(&v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    int rc=geometry(&v,s);if(rc)goto done;
    v.size=(uint64_t)s->total*MB;v.block=MB;
    if(!label||!*label)label="datastore";
    for(unsigned i=0;label[i];i++){
        if(i>=27||label[i]<32||label[i]>126||label[i]=='/'){rc=IFS_FS_INVALID;goto done;}
        s->label[i]=(uint8_t)label[i];
    }
    uint8_t p[4096];rc=read_bytes(h,VOL,p,512);if(rc)goto done;
    if(le32(p)==0xc001d00du){
        uint32_t ver=0;rc=identify(h,&ver);
        if(!rc)rc=offline(&v);
        if(rc)goto done;
    }
    rc=ifs_fs_host_random_bytes_v2(h,s->volume,16);
    if(!rc)rc=ifs_fs_host_random_bytes_v2(h,s->lvm,16);
    if(!rc)rc=ifs_fs_host_random_bytes_v2(h,s->uuid,16);
    if(rc)goto done;
    s->created=now(&v);
    uint8_t *chunk=reserve(&v,65536);if(!chunk){rc=IFS_FS_NO_MEMORY;goto done;}
    zero(chunk,65536);rc=page_io(&v,VOL,chunk,4096,0);
    if(!rc)rc=barrier(&v);
    for(uint64_t at=0;!rc&&at<(uint64_t)FIRST*MB;at+=65536)
        rc=page_io(&v,DATA+at,chunk,65536,0);
    release(&v,chunk);
    if(!rc)rc=system_records(&v,s,0);
    Ownership o;if(!rc)rc=owners(s,&o);
    if(!rc)rc=write_ownership(&v,s,&o,0);
    if(!rc){
        uint8_t *root=reserve(&v,ROOT_SIZE);if(!root){rc=IFS_FS_NO_MEMORY;goto done;}
        make_directory(s,root);rc=page_io(&v,data_at(ROOT),root,ROOT_SIZE,0);release(&v,root);
    }
    if(!rc)rc=barrier(&v);
    volume_header(&v,s,p);
    if(!rc)rc=page_io(&v,VOL,p,4096,0);
    if(!rc)rc=barrier(&v);
    if(!rc){
        Volume *fresh=NULL;int pending=0;
        rc=open_volume(h,&fresh);
        if(!rc)rc=inspect(fresh,s,&pending);
        if(!rc&&pending)rc=IFS_FS_CORRUPT;
        if(fresh)destroy(fresh);
    }
done:
    release(&v,s);return rc;
}
static int profile(IfsFsFormatProfileV2 *p)
{
    if(!p||p->structure_bytes<sizeof(*p))return IFS_FS_INVALID;
    *p=(IfsFsFormatProfileV2){.structure_bytes=sizeof(*p),
        .flags=IFS_FS_FORMAT_ACCEPTS_LABEL|IFS_FS_FORMAT_REQUIRE_CHECK,
        .format_variant=6,.probe_variant=6,.exact_block_bytes=MB,
        .layout=IFS_FS_LAYOUT_MULTI_EXTENT,.minimum_bytes=288u<<20,
        .recommended_bytes=512u<<20,.maximum_bytes=UINT64_C(2)<<30};
    return 0;
}
static const IfsFsFormatProfileOpsV2 format_ops={
    .header={2,sizeof(format_ops),IFS_FS_GROUP_FORMAT_PROFILE,0,IFS_FS_FORMAT_PROFILE_DEFAULT},
    .get_default=profile};
