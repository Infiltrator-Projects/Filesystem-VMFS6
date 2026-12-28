# VMFS6 migration

## VMFS6 0.2.0 offline images

One standalone Common V2 module implements all media access using host services. The formatter supports isolated, exclusively owned images from 288 MiB through 2 GiB. A single logical extent contains complete 256 MiB segments. Direct file blocks are 1 MiB, with up to 320 blocks per file, 20 regular root files and 63-byte ASCII names.

Before mutation the module rereads the volume identity, inactive heartbeat slots, native metadata, descriptor generations and ownership. A replacement descriptor is published with both allocations held. Only the final directory record selects the live version. Explicit recovery can reclaim one unlinked descriptor after checking its entire block list. Unsupported metadata, active ownership or unexplained blocks refuse the operation. Torn metadata sectors, general distributed locking, journal replay, subblock updates, multi-extent datastores and ESXi interchange remain unqualified. Never use this profile on a live datastore.

Tests cover both sector sizes, independent metadata listing and payload reads with debugvmfs6, interrupted writes and recovery, and the extracted package under the actual Defragmenter media workload. Existing foreign-image overwrites remain limited to the original checked in-place path described below.
