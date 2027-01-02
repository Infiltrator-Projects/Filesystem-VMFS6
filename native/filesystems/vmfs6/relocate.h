/* SPDX-License-Identifier: GPL-3.0-or-later */
static int file_extents(Volume *v,const char *path,uint64_t first,IfsFsExtentV2 *out,
                        unsigned capacity,unsigned *written)
{
    if(!written)return IFS_FS_INVALID;
    *written=0;if(!out||!capacity)return IFS_FS_INVALID;
    const char *name;unsigned n;uint8_t raw[DESCRIPTOR];
    int rc=resolve(v,path,raw,&name,&n);if(rc)return rc;
    /* The directory exports regular files (3) and system files (5).
     * Both can describe direct data blocks. This is a read-only extent
     * query. Relocation plans still use only the writable file table. */
    const uint32_t kind=le32(raw+MDH+12);
    if((kind!=3u && kind!=5u)||le64(raw+MDH+28)!=v->block||le32(raw+MDH+68)!=1)
        return IFS_FS_UNSUPPORTED;
    uint64_t size=le64(raw+MDH+20),logical=0,index=0;
    IfsFsExtentV2 run={0};unsigned count=0;
    while(logical<size){
        uint64_t b;int hole;
        rc=block_pointer(raw,logical/v->block,&b,&hole);if(rc)return rc;
        if(hole)return IFS_FS_UNSUPPORTED;
        if(b>=v->fbb.total||!(v->used[b/8]&(1u<<(b%8))))return IFS_FS_CORRUPT;
        uint64_t physical=DATA+b*v->block,len=size-logical;
        if(len>v->block)len=v->block;
        if(run.length&&run.physical_offset+run.length==physical)run.length+=len;
        else{
            if(run.length&&index++>=first&&count<capacity)out[count++]=run;
            run=(IfsFsExtentV2){logical,physical,len,0,0};
        }
        logical+=len;
    }
    if(run.length&&index>=first&&count<capacity)out[count++]=run;
    *written=count;return count?0:IFS_FS_END;
}
static int contiguous(const File *f,unsigned b,unsigned n)
{
    if(!n||n!=f->count)return 0;
    for(unsigned j=0;j<n;j++)if(f->at[j]!=b+j)return 0;
    return 1;
}
typedef struct {unsigned file,start,count,gap,size,move;} Move;
typedef struct {uintptr_t id;unsigned done,n;Move move[FILES];} Plan;
/* Concurrent read-only mounts may request plans. Never issue an old
 * handle again, including after an exhausted identifier space. */
static _Atomic(uintptr_t) token;
static uintptr_t next_token(void)
{
    uintptr_t last=atomic_load(&token);
    while(last!=UINTPTR_MAX){
        if(atomic_compare_exchange_weak(&token,&last,last+1u))return last+1u;
    }
    return 0;
}
static int plan_impl(Volume *v,const char *path,uint32_t policy,void **out)
{
    if(!out)return IFS_FS_INVALID;
    *out=NULL;
    if(!path||path[0]!='/'||(policy&&policy!=10))return IFS_FS_INVALID;
    /* Analysis computes a plan from a private copy without writing.
     * Execution must obtain a new plan on the exclusive writer mount. */
    if(!v->state)return IFS_FS_UNSUPPORTED;
    if(v->pending||v->faulted||v->plan)return IFS_FS_BUSY;
    int rc=0;
    State *s=clone_state(v);if(!s)return IFS_FS_NO_MEMORY;
    Plan *q=reserve(v,sizeof(*q));if(!q){release(v,s);return IFS_FS_NO_MEMORY;}
    zero(q,sizeof(*q));
    unsigned len=0;
    Ownership o;rc=owners(s,&o);
    int only=path[1]?lookup_file(s,path,&len):-1;
    if(path[1]&&only<0)rc=only==-2?IFS_FS_INVALID:IFS_FS_NOT_FOUND;
    for(unsigned i=0;!rc&&i<FILES;i++){
        File *f=s->file+i;
        if(!f->size||(only>=0&&(unsigned)only!=i))continue;
        unsigned n=blocks(f->size),gap=policy?(n+9)/10:0;
        unsigned b=f->at[0];
        unsigned move=!contiguous(f,b,n)||!vacant(&o,s->total,b+n,gap);
        if(move){
            b=choose(&o,s->total,n+gap);
            if(!b){rc=IFS_FS_NO_SPACE;break;}
        }
        for(unsigned j=0;j<n+gap;j++)o.block[b+j]=1;
        q->move[q->n++]=(Move){i,b,n,gap,f->size,move};
    }
    release(v,s);
    if(!rc && !(q->id=next_token()))rc=IFS_FS_BUSY;
    if(rc)release(v,q);
    else{v->plan=q;*out=(void *)q->id;}
    return rc;
}
static int run_plan(Volume *v,void *identity,uint64_t *moved)
{
    if(!v->plan)return IFS_FS_INVALID;
    Plan *q=v->plan;
    if(q->id!=(uintptr_t)identity)return IFS_FS_INVALID;
    if(v->faulted||v->pending||(!moved&&q->done!=q->n))return IFS_FS_BUSY;
    State *s=v->state;
    if(!moved){
        uint64_t errors=0;
        int rc=check_impl(v,0,&errors);if(rc)return rc;
    }
    for(unsigned j=0;j<q->n;j++){
        const Move *x=q->move+j;
        const File *f=s->file+x->file;
        Ownership o;int status=owners(s,&o);if(status)return status;
        if(f->size!=x->size)return IFS_FS_BUSY;
        if(moved&&j==q->done&&x->move){
            if(!vacant(&o,s->total,x->start,x->count+x->gap))return IFS_FS_BUSY;
            int rc=replace(v,x->file,0,NULL,0,x->start,x->size);if(rc)return rc;
            *moved+=x->size;
            status=owners(s,&o);if(status)return status;
        }
        if(!contiguous(f,x->start,x->count)||
           !vacant(&o,s->total,x->start+x->count,x->gap))return IFS_FS_CORRUPT;
        if(moved&&j==q->done)q->done++;
    }
    return IFS_FS_OK;
}
static int execute_impl(Volume *h,void *id,uint64_t *bytes)
{
    if(!bytes)return IFS_FS_INVALID;
    *bytes=0;
    if((h->h->capabilities&IFS_FS_HOST_READ_ONLY) ||
       !(h->h->capabilities&IFS_FS_HOST_EXCLUSIVE))return IFS_FS_ACCESS;
    return run_plan(h,id,bytes);
}
static void file_release(void *h,void *id)
{
    void *raw=NULL;if(ifs_fs_session_lookup_v2(&sessions,h,0,&raw))return;
    Volume *v=raw;Plan *q=v->plan;
    if(q&&q->id==(uintptr_t)id){v->plan=NULL;release(v,q);}
    ifs_fs_session_return_v2(&sessions,&v->session);
}
static int space(Volume *v,uint64_t cursor,IfsFsAllocationRangeV2 *out,unsigned capacity,unsigned *written)
{
    if(!written)return IFS_FS_INVALID;
    *written=0;
    if(!out||!capacity||cursor>v->h->volume_bytes)return IFS_FS_INVALID;
    if(cursor==v->h->volume_bytes)return IFS_FS_END;
    unsigned n=0;
    while(cursor<v->h->volume_bytes){
        unsigned state=IFS_FS_SPACE_RESERVED;
        uint64_t end=v->h->volume_bytes;
        if(cursor<DATA)end=DATA;
        else if(cursor<DATA+(uint64_t)v->fbb.total*v->block){
            unsigned b=(unsigned)((cursor-DATA)/v->block);
            end=DATA+(uint64_t)(b+1)*v->block;
            state=(v->used[b/8]&(1u<<(b%8)))?IFS_FS_SPACE_ALLOCATED:IFS_FS_SPACE_FREE;
        }
        if(n&&out[n-1].state==state)out[n-1].length+=end-cursor;
        else{
            if(n==capacity)break;
            out[n++]=(IfsFsAllocationRangeV2){cursor,end-cursor,state,0};
        }
        cursor=end;
    }
    *written=n;return 0;
}
SESSION_CALL(file_map,(void*h,const char*p,uint64_t a,IfsFsExtentV2*r,uint32_t c,uint32_t*n),file_extents(v,p,a,r,c,n))
SESSION_CALL(file_plan,(void*h,const char*p,uint32_t f,void**out),plan_impl(v,p,f,out))
SESSION_CALL(file_execute,(void*h,void*id,uint64_t*count),execute_impl(v,id,count))
SESSION_CALL(file_verify,(void*h,void*id),run_plan(v,id,NULL))
SESSION_CALL(allocation_map,(void*h,uint64_t a,IfsFsAllocationRangeV2*r,uint32_t c,uint32_t*n),space(v,a,r,c,n))
static const IfsFsAllocationOpsV2 allocation_ops={
    .header={2,sizeof(allocation_ops),IFS_FS_GROUP_ALLOCATION,0,IFS_FS_ALLOCATION_MAP},.map=allocation_map};
static const IfsFsDefragOpsV2 defrag_ops={
    .header={2,sizeof(defrag_ops),IFS_FS_GROUP_DEFRAG,0,IFS_FS_DEFRAG_ALL},
    .map=file_map,.plan=file_plan,.execute=file_execute,.verify=file_verify,
    .recover=recover_volume,.release_plan=file_release};
