/* SPDX-License-Identifier: GPL-3.0-or-later
 * Hosted, offline file-data overwrite only. No allocation, file growth,
 * journal replay or metadata edits. The caller must own an exclusive,
 * quiescent image. Offline checks cannot fence a remote ESXi initiator.
 */
#define WRITE_LIMIT (1024u * 1024u)

static int offline(Volume *v)
{
    /* 1024 on-disk 4 KiB heartbeat slots. Never infer availability
     * from a lease age, nor clear a journal or an unknown record. */
    uint8_t page[4096];
    for (uint64_t off = 0x300000u; off < HB_END; off += sizeof(page)) {
        int rc = logical_read(v, off, page, sizeof(page));
        if (rc) return rc;
        if (!nonzero(page, sizeof(page))) continue;
        if (le32(page) != 0xabcdef01u || le64(page+4) != off ||
            nonzero(page+28, 16) || le32(page+44))
            return IFS_FS_BUSY;
    }
    return 0;
}

/* Inspect every allocated FDC slot, including unlinked and hidden
 * descriptors. An indirect tree could name the same file block, so
 * fail closed on ANY mapping we cannot enumerate, not just the target.
 * Require a fresh, complete FBB and reject even intra-inode aliases. */
static int census(Volume *v, const uint8_t *target, uint8_t *seen)
{
    if (v->block != WRITE_LIMIT || v->fdc.items > 1024 ||
        v->fdc.total > 65536 || v->fbb.total != v->size / v->block ||
        le64(v->fdc_inode+MDH+28) != v->block)
        return IFS_FS_UNSUPPORTED;
    uint64_t first;
    int rc = metadata_position(v, v->fdc_inode, 0, 512, &first);
    if (rc || first != v->base) return rc ? rc : IFS_FS_CORRUPT;
    int found = 0;
    for (uint32_t start = 0; start < v->fdc.total;) {
        uint32_t entry = start / v->fdc.items, bits, unused;
        uint64_t e, pos;
        uint8_t bitmap[MDH + 512];
        rc = entry_offset(&v->fdc, entry, 0, &e, &pos);
        if (!rc) rc = metadata_position(v, v->fdc_inode, e, sizeof(bitmap), &pos);
        if (!rc) rc = file_read(v, v->fdc_inode, e, bitmap, sizeof(bitmap), 0);
        if (rc) return rc;
        if (le64(bitmap+4) != pos) return IFS_FS_CORRUPT;
        rc = check_entry(bitmap, &v->fdc, entry, 0x10c00005u, &bits, &unused);
        if (rc) return rc;
        for (uint32_t j = 0; j < bits; ++j) {
            if (bitmap[MDH+16+j/8] & (1u << (j%8))) continue;
            uint8_t inode[DESCRIPTOR];
            uint32_t id = 4u | (entry << 6) | (j << 22);
            rc = descriptor(v, id, inode, 0);
            if (rc) return rc;
            const uint8_t *d = inode + MDH;
            if (le32(d+16) || le32(d+68) != 1 || le32(d+72) || le32(d+76) ||
                le64(d+28) != v->block || le32(d+12) == 4)
                return IFS_FS_UNSUPPORTED;
            uint64_t count = (le64(d+20) + v->block - 1) / v->block;
            if (count > PTR_COUNT || le64(d+36) != count ||
                nonzero(inode+PTR_OFFSET+count*8, (unsigned)(PTR_COUNT-count)*8))
                return IFS_FS_UNSUPPORTED;
            for (uint32_t b = 0; b < count; ++b) {
                uint64_t item;
                int hole;
                rc = block_pointer(inode, b, &item, &hole);
                if (rc || hole) return IFS_FS_UNSUPPORTED;
                if (item < HB_END / v->block || item >= v->fbb.total)
                    return IFS_FS_CORRUPT;
                unsigned bit = 1u << (item%8);
                if (!(v->used[item/8] & bit) || (seen[item/8] & bit))
                    return IFS_FS_CORRUPT;
                seen[item/8] |= (uint8_t)bit;
            }
            if (le32(target+MDH) == id) {
                if (!equal(target, inode, DESCRIPTOR)) return IFS_FS_CORRUPT;
                found++;
            }
        }
        start += bits;
    }
    return found == 1 ? IFS_FS_OK : IFS_FS_CORRUPT;
}

typedef struct {
    uint64_t at;
    uint32_t bytes, index;
} WriteSpan;

/* Limit a single request to one file block's worth of input. At most
 * two discontiguous spans are needed. Keep entire physical sectors so
 * even a callback that changes a prefix before failing can be undone. */
static int replace_data(Volume *v, const uint8_t *inode, uint64_t off,
                        const uint8_t *source, uint32_t length, int *faulted)
{
    const IfsFsHostRuntimeV2 *h = v->h;
    const uint32_t sector = h->physical_sector_bytes;
    const uint32_t skip = (uint32_t)(off % sector);
    const uint32_t extent = ((skip+length+sector-1)/sector)*sector;
    const uint32_t begin = (uint32_t)((off-skip)%v->block);
    WriteSpan ranges[2] = {{0}};
    uint32_t first = (uint32_t)v->block-begin;
    if (first > extent) first = extent;
    int count = first == extent ? 1 : 2;
    for (int j = 0; j < count; ++j) {
        WriteSpan *r = &ranges[j];
        r->index = j ? first : 0;
        r->bytes = j ? extent-first : first;
        uint64_t block;
        int hole;
        int rc = block_pointer(inode, off/v->block+j, &block, &hole);
        if (rc || hole || block >= v->fbb.total) return IFS_FS_CORRUPT;
        r->at = DATA + block*v->block + (j ? 0 : begin);
    }
    uint8_t *old = h->allocate(h->context, 3u*extent);
    if (!old) return IFS_FS_NO_MEMORY;
    uint8_t *next = old+extent, *verify = next+extent;
    int rc = 0, attempted = 0;
    for (int j = 0; j < count; ++j) {
        WriteSpan *r = &ranges[j];
        rc = read_bytes(h, r->at, old+r->index, r->bytes);
        if (rc) goto end;
    }
    for (uint32_t i=0; i<extent; ++i) next[i] = old[i];
    for (uint32_t i=0; i<length; ++i) next[skip+i] = source[i];
    rc = offline(v);
    if (rc || equal(next, old, extent)) goto end;
    for (int j = 0; j < count; ++j) {
        WriteSpan *r = &ranges[j];
        attempted++;
        rc = ifs_fs_host_write_bytes_v2(h, r->at, next+r->index, r->bytes);
        if (rc) break;
    }
    if (!rc && h->flush(h->context)) rc = IFS_FS_IO_ERROR;
    for (int j = 0; !rc && j < count; ++j) {
        WriteSpan *r = &ranges[j];
        rc = read_bytes(h, r->at, verify+r->index, r->bytes);
        if (!rc && !equal(next+r->index, verify+r->index, r->bytes)) rc = IFS_FS_IO_ERROR;
    }
    if (rc) {
        while (attempted) {
            WriteSpan *r = &ranges[--attempted];
            if (ifs_fs_host_write_bytes_v2(h, r->at, old+r->index, r->bytes)) *faulted=1;
        }
        if (h->flush(h->context)) *faulted=1;
        for (int j = 0; j < count; ++j) {
            WriteSpan *r = &ranges[j];
            if (read_bytes(h, r->at, verify+r->index, r->bytes) ||
                !equal(old+r->index, verify+r->index, r->bytes)) *faulted=1;
        }
        if (*faulted) rc = IFS_FS_IO_ERROR;
    }
end:
    h->release(h->context, old);
    return rc;
}

static int overwrite(Volume *v, const char *path, uint64_t off,
                     const void *source, uint32_t length, int *faulted)
{
    if (length > WRITE_LIMIT) return IFS_FS_UNSUPPORTED;
    if (length && !source) return IFS_FS_INVALID;
    const char *name;
    unsigned n;
    uint8_t inode[DESCRIPTOR];
    int rc = resolve(v, path, inode, &name, &n);
    if (rc) return rc;
    const uint8_t *d = inode+MDH;
    if (le32(d+12) != 3u || le32(d+8) != 1u || name[0] == '.') return IFS_FS_ACCESS;
    if (off > le64(d+20) || length > le64(d+20)-off) return IFS_FS_INVALID;
    if (!length) return IFS_FS_OK;
    size_t bytes = (v->fbb.total+7u)/8u;
    uint8_t *seen = v->h->allocate(v->h->context, bytes);
    if (!seen) return IFS_FS_NO_MEMORY;
    zero(seen, bytes);
    rc = census(v, inode, seen);
    v->h->release(v->h->context, seen);
    return rc ? rc : replace_data(v, inode, off, source, length, faulted);
}

static int change_data(Volume *,const char *,uint64_t,const void *,unsigned,int);
static int mounted_write(void *handle, const char *path, uint64_t off,
                         const void *source, uint32_t length)
{
    void *raw;
    int rc = ifs_fs_session_lookup_v2(&sessions, handle, 0, &raw);
    if (rc) return rc;
    Volume *v = raw, *fresh = NULL;
    if (v->h->capabilities & IFS_FS_HOST_READ_ONLY) rc = IFS_FS_ACCESS;
    else if (v->faulted) rc = IFS_FS_IO_ERROR;
    else if (v->state) rc = change_data(v,path,off,source,length,0);
    else {
        /* Reconcile the current FDC and FBB, never trust mount-time
         * ownership or reinterpret the session after a media change. */
        rc = open_volume(v->h, &fresh);
        if (!rc && (!equal(v->identity, fresh->identity, sizeof(v->identity)) ||
                    v->block != fresh->block || v->size != fresh->size ||
                    !equal(v->root, fresh->root, DESCRIPTOR) ||
                    !equal(v->fdc_inode, fresh->fdc_inode, DESCRIPTOR) ||
                    !equal(v->fbb_inode, fresh->fbb_inode, DESCRIPTOR)))
            rc = IFS_FS_CORRUPT;
        if (!rc) rc = overwrite(fresh, path, off, source, length, &v->faulted);
        if (fresh) destroy(fresh);
    }
    ifs_fs_session_return_v2(&sessions, &v->session);
    return rc;
}
