# Fuzz campaign triage

## Units

| Unit | Target | CPU s | Executions | Corpus | Edges (cov) | Engine patched | Result |
|---|---|---|---|---|---|---|---|
| ctl-s0 | ctl | 2881 | 346355537 | 2495 | 405 | yes | no finding in 2880 s |
| display-s0 | display | 2881 | 29211612 | 903 | 176 | yes | no finding in 2880 s |
| label-s0 | label | 2881 | 27880964 | 1095 | 371 | yes | no finding in 2880 s |
| mountwalk-s0 | mountwalk | 2881 | 1733121 | 5735 | 4831 | yes | FINDING (1 distinct, see findings.tsv) |
| mountwalk-s1 | mountwalk | 2881 | 1432468 | 5512 | 4766 | yes | FINDING (1 distinct, see findings.tsv) |
| mountwalk-s2 | mountwalk | 2881 | 1445178 | 5406 | 4584 | yes | FINDING (1 distinct, see findings.tsv) |
| mountwalk-s3 | mountwalk | 2881 | 1559587 | 5583 | 4766 | yes | FINDING (1 distinct, see findings.tsv) |
| probe-s0 | probe | 2881 | 1834311 | 5298 | 3352 | yes | FINDING (1 distinct, see findings.tsv) |
| probe-s1 | probe | 2881 | 2682250 | 5440 | 3659 | yes | FINDING (1 distinct, see findings.tsv) |
| verdict-s0 | verdict | 2881 | 242315832 | 2490 | 587 | yes | no finding in 2880 s |

Total fuzz CPU time: 28810 s (8.00 h).

## Signatures

| Id | Status | Component | Class | Exploitable | Signature | Count | Units | Input |
|---|---|---|---|---|---|---|---|---|
| F7 | known | engine | L | no (bounded per process) | `leak ntfs_attr_open < ntfs_device_mount < mount_view @attrib.c:426` | 1 | probe-s0 | - |
| F7 | known | engine | L | no (bounded per process) | `leak ntfs_inode_open < ntfs_device_mount < mount_view @inode.c:95` | 1 | probe-s1 | - |
| F7 | known | engine | L | no (bounded per process) | `leak ntfs_inode_open < ntfs_device_mount @inode.c:95` | 2 | mountwalk-s0,mountwalk-s2 | - |
| F2 | known | engine | L | no (bounded per process) | `leak ntfs_mapping_pairs_decompress < ntfs_mft_load < ntfs_volume_startup @runlist.c:820` | 2 | mountwalk-s1,mountwalk-s3 | - |

## UBSan locations in the engine (recoverable, once per location and process)

| Location and message | Reports | Units | Known | Status |
|---|---|---|---|---|
| `attrib.c:1040 signed integer overflow: N + N cannot be represented in type 'T' (aka 'T')` | 1 | 1 | U | known |
| `attrib.c:1073 signed integer overflow: N + N cannot be represented in type 'T' (aka 'T')` | 1 | 1 | U | known |
| `attrib.c:385 shift exponent N is too large for N-bit type 'T'` | 2 | 2 | U | known |
| `attrib.c:386 shift exponent N is too large for N-bit type 'T'` | 2 | 2 | U | known |
| `bootsect.c:236 left shift of N by N places cannot be represented in type 'T' (aka 'T')` | 6 | 6 | U | known |
| `bootsect.c:236 signed integer overflow: N - N cannot be represented in type 'T' (aka 'T')` | 3 | 3 | U | known |
| `bootsect.c:238 signed integer overflow: N - N cannot be represented in type 'T' (aka 'T')` | 3 | 3 | U | known |
| `bootsect.c:244 shift exponent N is negative` | 3 | 3 | U | known |
| `dir.c:399 left shift of N by N places cannot be represented in type 'T' (aka 'T')` | 3 | 3 | U | known |
| `dir.c:399 left shift of negative value N` | 1 | 1 | U | known |
| `reparse.c:156 load of misaligned address NxN for type 'T' (aka 'T'), which requires N byte alignment` | 2 | 2 | U | known |
| `reparse.c:156 load of misaligned address NxNcNb for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:156 load of misaligned address NxNdbN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:167 load of misaligned address NxN for type 'T' (aka 'T'), which requires N byte alignment` | 2 | 2 | U | known |
| `reparse.c:167 load of misaligned address NxNcNb for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:167 load of misaligned address NxNdbN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:327 load of misaligned address NxN for type 'T' (aka 'T'), which requires N byte alignment` | 2 | 2 | U | known |
| `reparse.c:327 load of misaligned address NxNcNb for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:327 load of misaligned address NxNdbN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:333 load of misaligned address NxN for type 'T' (aka 'T'), which requires N byte alignment` | 2 | 2 | U | known |
| `reparse.c:333 load of misaligned address NxNcNb for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:333 load of misaligned address NxNdbN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:347 load of misaligned address NxN for type 'T' (aka 'T'), which requires N byte alignment` | 2 | 2 | U | known |
| `reparse.c:347 load of misaligned address NxNcNb for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:347 load of misaligned address NxNdbN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:841 load of misaligned address NxN for type 'T' (aka 'T'), which requires N byte alignment` | 2 | 2 | U | known |
| `reparse.c:841 load of misaligned address NxNcNb for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:841 load of misaligned address NxNdbN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:848 load of misaligned address NxN for type 'T' (aka 'T'), which requires N byte alignment` | 2 | 2 | U | known |
| `reparse.c:848 load of misaligned address NxNcNd for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `reparse.c:848 load of misaligned address NxNdbb for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `runlist.c:862 left shift of negative value N` | 6 | 6 | U | known |
| `runlist.c:882 signed integer overflow: N + N cannot be represented in type 'T' (aka 'T')` | 3 | 3 | U | known |
| `runlist.c:897 left shift of negative value N` | 6 | 6 | U | known |
| `runlist.c:961 signed integer overflow: N + N cannot be represented in type 'T' (aka 'T')` | 3 | 3 | U | known |
| `unistr.c:200 load of misaligned address NxNbN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:200 load of misaligned address NxNbaN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:200 load of misaligned address NxNcN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:200 load of misaligned address NxNdNcN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:205 load of misaligned address NxNbN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:205 load of misaligned address NxNbaN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:205 load of misaligned address NxNcN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:205 load of misaligned address NxNdNcN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:362 load of misaligned address NxN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:362 load of misaligned address NxNaN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:362 load of misaligned address NxNaddNeN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:362 load of misaligned address NxNbd for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:362 load of misaligned address NxNcN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:362 load of misaligned address NxNcb for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:393 load of misaligned address NxN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:393 load of misaligned address NxNcN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:393 load of misaligned address NxNccN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `unistr.c:393 load of misaligned address NxNfNfbN for type 'T' (aka 'T'), which requires N byte alignment` | 1 | 1 | U | known |
| `volume.c:273 left shift of N by N places cannot be represented in type 'T' (aka 'T')` | 6 | 6 | U | known |
| `volume.c:624 signed integer overflow: N + N cannot be represented in type 'T' (aka 'T')` | 4 | 4 | U | known |
