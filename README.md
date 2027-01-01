# Filesystem-VMFS6

## Offline engineering handbook

The [VMFS 6 handbook](docs/VMFS6.pdf) explores **Version-specific descriptor geometry**. Its 37 pages include a worked image, annotated source, field tables, I/O traces, recovery exercises and a linked index.

The lab pins the provider source at [28a9bfa4cd13](https://github.com/Infiltrator-Projects/Filesystem-VMFS6/tree/28a9bfa4cd13e4ff1639c3c03af40234f1d4825e). It exercises the stated geometry. The project’s qualification limits still apply.

Save the original PDF and extract the attached `workshop.zip`. With the Linux development tools listed in the lab, run these commands from the checkout root using a fresh study directory.

```sh
mkdir study
pdfdetach -save 1 -o study/workshop.zip docs/VMFS6.pdf
cd study
unzip -q workshop.zip
sh run.sh
python3 construct.py empty
python3 construct.py example
cmp example.img specimen.img
```

The Python constructors use the recorded sector placements for this example. The separate compiled exercise calculates the layout through the formatter. Both work on new regular files without network access. See `START.txt` and `ORIGIN` in the attachment for prerequisites and source revisions.

One of the 32 descriptors stays free for crash-safe replacement. Six describe the root and system files. Newly formatted volumes use the remaining 25 descriptors. Existing v0.2 volumes keep their original directory size and can accommodate 23 regular entries.

## Mandatory original operating-system compatibility

**Modern implementation; original filesystem behaviour; complete native compatibility.** This is a binding engineering requirement for this provider, not a claim that qualification is already complete.

- The authoritative target is the original on-disk format and the original operating system(s) for each supported historical version and variant. Use original specifications, manuals, reference implementations and observed original-system behaviour; a modern driver or utility is an independent oracle, not a substitute for the original system.
- Media created or modified by the Common V2 provider must be recognised and usable by the original system, and original-system media must be usable by the provider. Verify bidirectional creation, reading, writing, modification, remounting and native checking/repair wherever applicable. For non-file formats, apply the equivalent native lifecycle and semantics.
- Preserve native signatures, structures, allocation rules, metadata, names, limits, feature flags, ordering, recovery semantics and variant boundaries. Implement every applicable original feature; do not invent unsupported features or silently substitute another format. Default to the original-compatible profile; later legitimate native variants must be explicitly selected where necessary.
- Better algorithms, caching, memory management, indexing, allocation and defragmentation are encouraged only when their externally observable behaviour and resulting media remain fully compatible. No private on-disk journals, reserved-field markers, proprietary extensions or modernised format semantics. Do not consume reserved space contrary to original rules.
- The production implementation remains the canonical Common V2 shared object; no kernel VFS/FUSE, external formatter or alternate production engine may substitute for it. External implementations may be used as independent test oracles only.
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, geometry, exact source revision, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


## VMFS6 0.2.0 offline images

One standalone Common V2 module implements all media access using host services. The formatter supports isolated, exclusively owned images from 288 MiB through 2 GiB. A single logical extent contains complete 256 MiB segments. Direct file blocks are 1 MiB, with up to 320 blocks per file, 25 regular root files and 128-byte ASCII names.

Before mutation the module rereads the volume identity, inactive heartbeat slots, native metadata, descriptor generations and ownership. A replacement descriptor is published with both allocations held. Only the final directory record selects the live version. Explicit recovery can reclaim one unlinked descriptor after checking its entire block list. Unsupported metadata, active ownership or unexplained blocks refuse the operation. Torn metadata sectors, general distributed locking, journal replay, subblock updates, multi-extent datastores and ESXi interchange remain unqualified. Never use this profile on a live datastore.

Tests cover both sector sizes, independent metadata listing and payload reads with debugvmfs6, interrupted writes and recovery, and the extracted package under the actual Defragmenter media workload. Existing foreign-image overwrites remain limited to the original checked in-place path described below.

### Existing-image overwrites

The existing in-place path uses hosted CORE write. Use a disposable, exclusively owned offline image. An active datastore or attached VM is outside the contract. The caller must provide the exclusive and durable capabilities, aligned I/O and a working flush callback. Heartbeat inspection cannot fence another host.

A request can replace up to 1 MiB inside an existing regular file with one link. The provider requires 1 MiB direct blocks, a complete allocation bitmap and a bounded set of descriptors it can inspect for aliases. It refuses ambiguous mappings, reserved blocks, allocation changes, sparse or copy-on-write layouts, metadata and active heartbeats. It reopens the catalogue before writing. Every changed sector is saved, flushed and read back. A failed callback triggers a rollback attempt. If rollback cannot be verified, the mount refuses further file reads and writes.

Overwrites leave the file length and descriptor metadata, including timestamps, unchanged. The implementation does not create files, allocate blocks, grow or truncate files, replay journals or coordinate cluster locks. It has no power-loss atomicity across sectors. EFI access stays read-only.

### Evidence and limits

The tests use generated VMFS6 structures. They cover 512-byte and 4096-byte sectors, writes across fragmented block boundaries, stale allocation, duplicate ownership, corrupted readback, failed flushes and partial-write rollback. The independent Debian reader checks the new payload. The test also compares the whole image against the original with only the requested data bytes replaced. No ESXi-generated volume has been tested. Original-system interoperability remains unverified.

[Manual](docs/VMFS6.pdf) · [Technical reference](docs/VMFS6-TECHNICAL-REFERENCE.md) · [Migration status](MIGRATION_STATUS.md) · [Common V2](https://github.com/Infiltrator-Projects/Libraries)

## Independent-media qualification

`make check-real IMAGE=/path/to/partition.img IMAGE_SHA256=<capture-hash> PAYLOAD_PATH=/directory/file EXPECTED=/path/to/original-copy` checks the exact externally captured partition hash, both native builds, mount and byte-for-byte payload reads. It does not modify the image. Record ESXi format version, capture provenance and the independently exported file before running it. The inherited upstream `test.img` was introduced in the original VMFS-tools lineage (commit `6883fc4f520e836dd11cdf4a6ccc0abc6fb82ab2`), prior to VMFS6; it is not independent VMFS6 evidence. Structural fixtures now additionally test physical MDH self-addresses after catalogue bootstrap and stale zero-marked free-block pointers. This target has not yet been executed against genuine VMFS6 media.

Additional structural regressions exercise a second directory page, a fragmented two-block file, sparse direct mappings and inline payload. Directory self identity, dedicated dot slots and allocation first-free hints are validated. These are not substitutes for the required independent VMFS6 image and exported payload.

## Local runtime qualification

With Libraries checked out at `4ee7591678a44af92d94eec84a8e94ccd6349e37`, run `make check-candidate` on amd64. The target creates an offline source-bearing RUN and reconstructs portable and CPU-optimised Debian packages under `build/candidate`. It exercises the hosted module and the extracted baseline firmware payload from each package. The two packages share the same development release. The CPU-optimised package adds `+native1`.

For an independently captured test datastore, set `IMAGE` and `EXPECTED` to absolute paths and supply `IMAGE_SHA256` and `PAYLOAD_PATH` as in the qualification section. The runner reads the same payload through both implementations and rechecks the image digest. Structural fixtures alone leave real-media support unverified. Use `--build-only --output DIRECTORY` to retain a package without installing it. System-package mode installs the tested DEB with dpkg.

## Cross-reader package test

Run `make check-interchange` on Debian with `vmfs6-tools` and Python 3.11 or later. This builds both packages, creates a synthetic single-extent volume and checks the directory and payload through `debugvmfs6`. The 1,056,769-byte file crosses two separated data blocks. Each packaged hosted and freestanding reader compares every byte on 512-byte and 4096-byte hosts.

An unprivileged run checks independently extracted package trees. Inside a disposable root VM the same target also uses a temporary dpkg root to upgrade the manual-only package through portable and native builds and remove it. The separate `check-real` target still requires a genuine capture and independently exported file. The write test uses a generated image only. Independent readback confirms the exact new payload. The provider leaves journal replay to the original system.
