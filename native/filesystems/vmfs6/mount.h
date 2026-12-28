/* SPDX-License-Identifier: GPL-3.0-or-later */
static atomic_flag opening=ATOMIC_FLAG_INIT;
static int conflict(int writer)
{
    int busy=0;
    ifs_fs_session_lock_v2(&sessions.guard);
    for(IfsFsSessionLinkV2 *l=sessions.head;l;l=l->next){
        const Volume *v=l->volume;
        if(writer||!(v->h->capabilities&IFS_FS_HOST_READ_ONLY)){busy=1;break;}
    }
    ifs_fs_session_unlock_v2(&sessions.guard);
    return busy;
}
static int mount_volume(const IfsFsHostRuntimeV2 *h,void **out,IfsFsVolumeInfoV2 *info)
{
    if(!out||!info||info->structure_bytes<sizeof(*info)||!ifs_fs_host_v2_valid(h))
        return IFS_FS_INVALID;
    *out=NULL;
    if(atomic_flag_test_and_set(&opening))return IFS_FS_BUSY;
    int writer=!(h->capabilities&IFS_FS_HOST_READ_ONLY);
    int shared=!(h->capabilities&IFS_FS_HOST_EXCLUSIVE);
    Volume *v=NULL;int rc=conflict(writer)?IFS_FS_BUSY:open_volume(h,&v);
    if(!rc&&v->fdc.items==ITEMS&&v->fdc.entries==1&&v->fdc.head==HEAD&&
       v->fdc.total==ITEMS&&v->block==MB&&le64(v->root+MDH+20)==ROOT_SIZE){
        v->state=reserve(v,sizeof(State));
        if(!v->state)rc=IFS_FS_NO_MEMORY;
        else rc=inspect(v,v->state,&v->pending);
    }else if(shared&&rc!=IFS_FS_BUSY)rc=IFS_FS_ACCESS;
    if(!rc)rc=volume_info(v,info);
    if(!rc)rc=ifs_fs_session_publish_v2(&sessions,&v->session,v,out);
    if(rc&&v)destroy(v);
    atomic_flag_clear(&opening);return rc;
}
static int format_volume(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(atomic_flag_test_and_set(&opening))return IFS_FS_BUSY;
    int rc=conflict(1)?IFS_FS_BUSY:format_impl(h,variant,label,flags);
    atomic_flag_clear(&opening);return rc;
}
static int check_impl(Volume *v,uint32_t flags,uint64_t *errors)
{
    if(!errors||flags)return IFS_FS_INVALID;
    *errors=0;
    if(!v->state)return IFS_FS_UNSUPPORTED;
    Volume *fresh=NULL;int rc=open_volume(v->h,&fresh);
    if(!rc){
        State *s=reserve(v,sizeof(*s));int pending=0;
        if(!s)rc=IFS_FS_NO_MEMORY;
        else rc=inspect(fresh,s,&pending);
        if(!rc&&(pending||!equal(v->identity,fresh->identity,sizeof(v->identity))||
           !equal(v->used,fresh->used,(v->fbb.total+7)/8)))rc=IFS_FS_CORRUPT;
        release(v,s);destroy(fresh);
    }
    if(rc==IFS_FS_CORRUPT)*errors=1;
    return rc;
}
#define SESSION_CALL(name,args,call) static int name args{ \
    void *raw;int rc=ifs_fs_session_lookup_v2(&sessions,h,0,&raw); \
    if(rc)return rc; \
    Volume *v=raw;rc=(call);ifs_fs_session_return_v2(&sessions,&v->session);return rc;}
SESSION_CALL(check_volume,(void*h,uint32_t flags,uint64_t*n),check_impl(v,flags,n))
static const IfsFsVolumeOpsV2 volume_ops={
    .header={2,sizeof(volume_ops),IFS_FS_GROUP_VOLUME,0,IFS_FS_VOLUME_QUERY|IFS_FS_VOLUME_FORMAT|IFS_FS_VOLUME_CHECK},
    .query=mounted_query,.format=format_volume,.check=check_volume};
