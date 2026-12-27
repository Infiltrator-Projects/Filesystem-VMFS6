# VMFS6 Common V2 migration

## VMFS6 0.1.0 candidate

The shared object uses the Common V2 host callbacks for all I/O. The installed package contains the offline provider, its embedded freestanding reader and the reference PDF. Both readers resolve the FDC and FBB, validate physical descriptor addresses, and support direct file blocks, sparse reads and inline content on one extent. Indirect mappings, subblocks, multi-extent LVM and raw device mappings remain outside this profile.

### Hosted file overwrites

Only the hosted provider exports CORE write. Use a disposable, exclusively owned offline image. An active datastore or attached VM is outside the contract. The caller must provide the exclusive and durable capabilities, aligned I/O and a working flush callback. Heartbeat inspection cannot fence another host.

A request can replace up to 1 MiB inside an existing regular file with one link. The provider requires 1 MiB direct blocks, a complete allocation bitmap and a bounded set of descriptors it can inspect for aliases. It refuses ambiguous mappings, reserved blocks, allocation changes, sparse or copy-on-write layouts, metadata and active heartbeats. It reopens the catalogue before writing. Every changed sector is saved, flushed and read back. A failed callback triggers a rollback attempt. If rollback cannot be verified, the mount refuses further file reads and writes.

Overwrites leave the file length and descriptor metadata, including timestamps, unchanged. The implementation does not create files, allocate blocks, grow or truncate files, replay journals or coordinate cluster locks. It has no power-loss atomicity across sectors. EFI access stays read-only.

### Evidence and limits

The tests use generated VMFS6 structures. They cover 512-byte and 4096-byte sectors, writes across fragmented block boundaries, stale allocation, duplicate ownership, corrupted readback, failed flushes and partial-write rollback. The independent Debian reader checks the new payload. The test also compares the whole image against the original with only the requested data bytes replaced. No ESXi-generated volume has been tested. Original-system interoperability remains unverified.

## Earlier milestones

Native single-extent VMFS6 geometry, LVM UUID, 8192-byte FDC bitmap and descriptor validation. Genuine VMFS6 media remains unavailable; structural fixtures only.

The native C implementation uses Common V2 bounded host I/O only. It is not a kernel, FUSE or external tool adapter. Test tools are independent oracles only. Constructed metadata fixtures, malformed-media rejection, hosted and import-free builds and sanitizers are defined in CI. Exact-source results establish the qualification boundary. At the original recognition checkpoint, native namespace and allocation ownership beyond the decoded structures were outstanding. The later sections record bounded direct namespace development; journal or distributed-lock semantics, writes, repair, formatting and defragmentation remain outstanding. Runtime release is not yet authorized by these checks.

The published [v0.0.1 release](https://github.com/Infiltrator-Projects/Filesystem-VMFS6/releases/tag/v0.0.1) is documentation-only; it is not a runtime provider release.

## Native direct namespace development

CORE mount/stat/list/read and VOLUME query now implement bounded offline FDC/FBB bootstrap and allocation-checked direct reads. Populated structural fixtures exercise real descriptor and bitmap paths, including refusal of free-block payloads and mismatched bitmap counts. VMFS6 has a distinct 64-bit pointer decoder and page-map reader; genuine VMFS6 media remains a blocker. No runtime publication until independent qualification. Subblock, pointer blocks, distributed locking, mutation, recovery and physical integration are outstanding.

Native metadata identity checks now cover mapped FDC descriptor and bitmap addresses and FBB metadata positions after bootstrap. Zero-marked allocated pointers still require allocation ownership. The `check-real` target requires an external captured VMFS6 partition, its SHA-256 and independently exported payload; no valid external VMFS6 capture has yet been obtained. Runtime publication remains blocked on actual independent qualification.

## Expanded structural qualification

Added native directory dot/self identity and first-free hint checks plus multi-page namespace, fragmented direct read, sparse zero and inline payload fixtures. Real ESXi-created media remains required; no runtime publication or mutation qualification is claimed.

### Mounted volume lifetime

The provider copies the caller's size-versioned host descriptor and assigns each mount an opaque generation. An operation reserves its mount until its callback returns. A concurrent unmount or second operation on that mount returns `IFS_FS_BUSY`. Independent mounts remain usable. Unmount removes the generation before releasing native state, so a closed handle returns `IFS_FS_INVALID` even after a new mount reuses the same memory. The Common V2 regression holds a directory read inside a host I/O callback while a second thread queries and unmounts both volumes.
