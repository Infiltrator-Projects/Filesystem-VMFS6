/* SPDX-License-Identifier: GPL-3.0-or-later
 * Only the strict single-extent profile can change allocation. Isolated
 * media and exclusive ownership are required throughout. No claim of
 * locking out a remote hypervisor is made or implied.
 */
static int writable(Volume *v)
{
    if(v->h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(!v->state)return IFS_FS_UNSUPPORTED;
    return v->pending||v->faulted||v->plan?IFS_FS_BUSY:0;
}
static State *clone_state(const Volume *v)
{
    State *s=reserve(v,sizeof(*s));if(s)copy(s,v->state,sizeof(*s));
    return s;
}
static int lookup_file(const State *s,const char *path,unsigned *n)
{
    if(!path||path[0]!='/')return -2;
    unsigned len=0;while(len<=NAME_LIMIT&&path[len+1])len++;
    if(!legal(path+1,len))return -2;
    *n=len;
    for(unsigned i=0;i<FILES;i++)if(s->file[i].len==len&&
       name_match((const uint8_t *)s->file[i].name,path+1,len))return (int)i;
    return -1;
}
static void refresh(Volume *v,const State *s,const Ownership *o)
{
    zero(v->used,(s->total+7)/8);v->free=0;
    for(unsigned j=0;j<s->total;j++){
        if(o->block[j])v->used[j/8]|=(uint8_t)(1u<<(j%8));
        else v->free++;
    }
    copy(v->state,s,sizeof(*s));v->pending=0;
}
static int compare_live(Volume *v)
{
    Volume *fresh=NULL;int rc=open_volume(v->h,&fresh);if(rc)return rc;
    State *s=reserve(v,sizeof(*s));int pending=0;
    if(!s)rc=IFS_FS_NO_MEMORY;
    else rc=inspect(fresh,s,&pending);
    if(!rc&&(pending!=v->pending||!equal((const uint8_t *)s,v->state,sizeof(*s))))
        rc=IFS_FS_CORRUPT;
    destroy(fresh);release(v,s);return rc;
}
/* Stage a spare descriptor and the union of both ownership sets.
 * The one directory record is authoritative. No previously referenced
 * block may be freed before that record and its payload are durable. */
static int submit(Volume *v,State *next,unsigned index)
{
    Ownership both,final;
    int rc=owners(v->state,&both);if(rc)return rc;
    File *f=next->file+index;
    if(f->len){
        unsigned spare=SYS;
        while(spare<ITEMS&&both.fd[spare])spare++;
        if(spare==ITEMS)return IFS_FS_NO_SPACE;
        f->slot=spare;
        rc=ifs_fs_host_random_bytes_v2(v->h,&f->generation,4);if(rc)return rc;
        if(!f->generation)f->generation=1;
    }
    rc=owners(next,&final);if(rc)return rc;
    for(unsigned i=0;i<ITEMS;i++)both.fd[i]|=final.fd[i];
    for(unsigned b=0;b<next->total;b++)both.block[b]|=final.block[b];
    uint8_t page[DESCRIPTOR];
    v->faulted=1;
    if(f->len){
        make_descriptor(f,3,page);
        rc=page_io(v,inode_at(f->slot),page,DESCRIPTOR,0);
    }
    if(!rc)rc=barrier(v);
    if(!rc)rc=write_ownership(v,next,&both,0);
    if(!rc)rc=barrier(v);
    dir_record(page,f,3);
    if(!rc)rc=page_io(v,data_at(ROOT)+record_offset(SYS-1+index),page,DIR_RECORD,0);
    if(!rc)rc=barrier(v);
    if(!rc)rc=write_ownership(v,next,&final,0);
    if(!rc)rc=barrier(v);
    if(!rc){refresh(v,next,&final);v->faulted=0;}
    return rc;
}
static int recover_impl(Volume *v,unsigned flags,uint64_t *count)
{
    if(!count||flags)return IFS_FS_INVALID;
    *count=0;
    if(v->h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(!v->state)return IFS_FS_UNSUPPORTED;
    if(v->faulted||v->plan)return IFS_FS_BUSY;
    int rc=compare_live(v);if(rc||!v->pending)return rc;
    State *s=v->state;Ownership o;
    rc=owners(s,&o);if(rc)return rc;
    v->faulted=1;
    rc=write_ownership(v,s,&o,0);
    if(!rc)rc=barrier(v);
    if(!rc){
        uint64_t errors=0;
        zero(v->used,(s->total+7)/8);v->free=0;
        for(unsigned b=0;b<s->total;b++){
            if(o.block[b])v->used[b/8]|=(uint8_t)(1u<<(b%8));
            else v->free++;
        }
        rc=check_impl(v,0,&errors);
    }
    if(!rc){v->pending=v->faulted=0;*count=1;}
    return rc;
}
static int change_entry(Volume *v,const char *src,const char *dest,unsigned type,int remove)
{
    int rc=writable(v);if(rc)return rc;
    if(type!=IFS_FS_ENTRY_FILE)return IFS_FS_UNSUPPORTED;
    const State *s=v->state;unsigned n=0;int i=lookup_file(s,src,&n);
    if(i==-2)return IFS_FS_INVALID;
    if(dest||remove){
        if(i<0)return IFS_FS_NOT_FOUND;
        if(dest){
            int j=lookup_file(s,dest,&n);if(j==-2)return IFS_FS_INVALID;
            if(i==j)return 0;
            if(j>=0)return IFS_FS_EXISTS;
        }
    }else{
        if(i>=0)return IFS_FS_EXISTS;
        for(i=0;i<(int)s->slots&&s->file[i].len;i++){}
        if(i==(int)s->slots)return IFS_FS_NO_SPACE;
    }
    rc=compare_live(v);if(rc)return rc;
    State *next=clone_state(v);if(!next)return IFS_FS_NO_MEMORY;
    File *f=next->file+i;
    if(remove)zero(f,sizeof(*f));
    else{
        f->stamp=now(v);f->len=n;zero(f->name,sizeof(f->name));
        copy(f->name,(dest?dest:src)+1,n);
    }
    rc=submit(v,next,(unsigned)i);release(v,next);return rc;
}
static unsigned choose(const Ownership *o,unsigned total,unsigned n)
{
    unsigned run=0;
    for(unsigned b=FIRST;b<total;b++){
        if(o->block[b])run=0;
        else if(++run==n)return b+1-n;
    }
    return 0;
}
static int vacant(const Ownership *o,unsigned total,unsigned b,unsigned n)
{
    if(b<FIRST||b>total||n>total-b)return 0;
    for(unsigned j=0;j<n;j++)if(o->block[b+j])return 0;
    return 1;
}
static int replace(Volume *v,unsigned index,unsigned at,const uint8_t *source,
                   unsigned len,unsigned dest,unsigned size)
{
    int rc=compare_live(v);if(rc)return rc;
    State *s=v->state;const File *old=s->file+index;
    Ownership o;rc=owners(s,&o);if(rc)return rc;
    unsigned count=blocks(size),first=dest?0:(at>old->size?old->size:at)/MB;
    unsigned end=dest?count:blocks(at+len);
    int append=!dest&&at>=old->size&&size>=old->size;
    if(append)first=old->count;
    if(size<old->size)first=end=count;
    if(first>end||end>count||count>PTR_COUNT)return IFS_FS_INVALID;
    unsigned n=end-first,b=dest?dest:n?choose(&o,s->total,n):0;
    if(n&&!vacant(&o,s->total,b,n))return IFS_FS_NO_SPACE;
    State *next=clone_state(v);if(!next)return IFS_FS_NO_MEMORY;
    File *f=next->file+index;
    for(unsigned j=0;j<n;j++)f->at[first+j]=b+j;
    for(unsigned j=count;j<old->count;j++)f->at[j]=0;
    f->count=count;f->size=size;
    if(!dest)f->stamp=now(v);
    unsigned begin=append?old->size:first*MB;
    unsigned limit=append?size:end*MB;
    if(limit>size)limit=size;
    uint8_t *page=reserve(v,65536);
    if(!page){release(v,next);return IFS_FS_NO_MEMORY;}
    while(begin<limit){
        unsigned j=begin/MB,skip=begin%MB,chunk=MB-skip;
        if(chunk>65536)chunk=65536;
        if(chunk>limit-begin)chunk=limit-begin;
        unsigned finish=begin+chunk;zero(page,chunk);
        if(begin<old->size&&(begin<at||finish>at+len)){
            unsigned take=old->size-begin;if(take>chunk)take=chunk;
            rc=read_bytes(v->h,data_at(old->at[j])+skip,page,take);if(rc)break;
        }
        if(len&&begin<at+len&&finish>at){
            unsigned a=at>begin?at:begin,z=at+len<finish?at+len:finish;
            copy(page+(a-begin),source+(a-at),z-a);
        }
        rc=page_io(v,data_at(f->at[j])+skip,page,chunk,0);if(rc)break;
        begin=finish;
    }
    release(v,page);
    if(!rc)rc=submit(v,next,index);
    release(v,next);return rc;
}
static int change_data(Volume *v,const char *path,uint64_t at,const void *src,unsigned len,int resize)
{
    int rc=writable(v);if(rc)return rc;
    if(len&&!src)return IFS_FS_INVALID;
    if(at>PTR_COUNT*MB||len>PTR_COUNT*MB-at)return IFS_FS_NO_SPACE;
    unsigned n;int i=lookup_file(v->state,path,&n);
    if(i<0)return i==-2?IFS_FS_INVALID:IFS_FS_NOT_FOUND;
    const File *f=((State *)v->state)->file+i;
    if((!len&&!resize)||(resize&&at==f->size))return 0;
    unsigned size=resize||at+len>f->size?(unsigned)(at+len):f->size;
    return replace(v,(unsigned)i,(unsigned)at,src,len,0,size);
}
static int sync_impl(Volume *v)
{
    if(v->h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    return v->faulted||v->pending?IFS_FS_BUSY:barrier(v);
}
SESSION_CALL(create_file,(void*h,const char*p,uint32_t type),change_entry(v,p,NULL,type,0))
SESSION_CALL(rename_file,(void*h,const char*a,const char*b),b?change_entry(v,a,b,IFS_FS_ENTRY_FILE,0):IFS_FS_INVALID)
SESSION_CALL(remove_file,(void*h,const char*p),change_entry(v,p,NULL,IFS_FS_ENTRY_FILE,1))
SESSION_CALL(truncate_file,(void*h,const char*p,uint64_t n),change_data(v,p,n,NULL,0,1))
SESSION_CALL(recover_volume,(void*h,uint32_t f,uint64_t*n),recover_impl(v,f,n))
SESSION_CALL(sync_volume,(void*h),sync_impl(v))
static const IfsFsVolumeOpsV2 volume_ops={
    .header={2,sizeof(volume_ops),IFS_FS_GROUP_VOLUME,0,IFS_FS_VOLUME_QUERY|IFS_FS_VOLUME_FORMAT|
        IFS_FS_VOLUME_CHECK|IFS_FS_VOLUME_REPAIR|IFS_FS_VOLUME_SYNC},
    .query=mounted_query,.format=format_volume,.check=check_volume,.repair=recover_volume,.sync=sync_volume};
