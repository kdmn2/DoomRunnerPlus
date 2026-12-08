# Pinned Cacowards catalog (step 1)

This document describes the catalog data that backs the Cacowards downloader. It
is intentionally separate from the UI code: `Sources/CacowardsCatalog.hpp` only
loads and validates the pinned resource, and `Sources/CacowardsTab.*` can be
integrated by another change without changing this data contract.

## What is pinned

| Item | Value |
| --- | --- |
| Upstream project | Doom Launcher 667 |
| Repository | https://github.com/Realm667/DoomLauncher667 |
| Revision | `a703195b37ebfb8b09d92505926f9ad0885a3bc0` |
| Source path | `Collections/cacowards-*.json` |
| Source license | GPL-3.0 (the upstream source repository's license) |
| Snapshot date | 2026-12-08 |
| Collected years | 2004-2025 |
| Collections | 22 |
| Collection entries | 499 |
| Unique /idgames archives | 497 |

The three counts differ because two archive IDs occur in two collections
(archive `19493` in 2015/2019 and archive `21517` in 2024/2025). Both occurrences
must carry identical verification fields; the catalog stores one reference per
ID.

Only public catalog data is copied: collection names, entry titles and authors,
/idgames IDs, and archive verification fields. **No cover images, screenshots,
archives, or other artwork are bundled.** The upstream `Cover` objects are
deliberately ignored by the generator.

## Files

| Path | Purpose |
| --- | --- |
| `Resources/cacowards-catalog.json` | Pinned, generated catalog resource. Do not edit by hand. |
| `Resources/Resources.qrc` | Registers the catalog at `:/cacowards-catalog.json`. |
| `Sources/CacowardsCatalog.hpp` | Header-only loader, path validator, size/SHA-256/CRC-32 helpers. |
| `Scripts/build_cacowards_catalog.py` | Deterministic generator and archive verifier. |
| `Tests/CacowardsCatalog/test_catalog.py` | Generator and pinned-snapshot tests (no Qt required). |
| `Tests/CacowardsCatalog/test_catalog.cpp` | QtCore-only parsing/checksum tests. |
| `Tests/CacowardsCatalog/run_qt_test.sh` | Builds/runs the Qt test when Qt5/Qt6 Core is available. |

No `DoomRunner.pro` change is required for the catalog itself because the loader
is header-only. The normal source and resource lists are used by the existing
build.

## JSON format

The top-level object contains:

- `formatVersion`: currently `1`.
- `source`: repository, revision, source path, license and a note that covers are
  excluded.
- `counts`: collections, collection entries and unique references.
- `collections`: stable collection metadata and entry metadata, with each entry
  pointing to an archive ID.
- `references`: one object per unique archive:

```json
{
  "id": 12671,
  "archivePath": "levels/doom2/Ports/a-c/action.zip",
  "size": 15051314,
  "sha256": "37ff983d840a6b01314d5977158b860d77aa67f1a0dcfbd25837e1c771b3f310",
  "crc32": 2327727899
}
```

Invariants:

- `archivePath` is case-sensitive and relative to the /idgames mirror root. It
  never starts with `/`, contains only printable ASCII, has no `.`/`..` segment,
  and ends in `.zip`.
- `size` is the exact archive length in bytes. Values above 2^53 are rejected so
  a JSON number can never overflow a `qint64`.
- `sha256` is lowercase hex in JSON; the C++ `Reference::sha256` field is the raw
  32-byte digest, as required by the integration contract.
- `crc32` is the unsigned decimal CRC-32 of the whole archive and is retained as
  additional metadata/verification; SHA-256 plus exact size is the primary check.
- References are sorted by ID. Collection entries may refer to the same archive
  from more than one collection.

## C++ API

```cpp
#include "CacowardsCatalog.hpp"

const QHash<int, CacowardsCatalog::Reference> references = CacowardsCatalog::load();
if (CacowardsCatalog::validArchivePath( relativePath )) { /* caller may pass it to a mirror */ }
if (const CacowardsCatalog::Reference * ref = references.value( id, nullptr )) {
    QString error;
    if (!CacowardsCatalog::matches( *ref, localFile, &error )) {
        // reject the download; error explains size/SHA-256 mismatch
    }
}
```

`load()` reads `:/cacowards-catalog.json`. `loadCatalog()` returns the same data
plus collections and the source revision, and accepts an optional error string.
`matches()` checks the exact size first and then the SHA-256; pass
`MatchOptions{ true }` to also check the recorded CRC-32.

### Archive path policy

`validArchivePath()` is validation only. It rejects a leading `/`; it does not
trim one. A caller that receives a path with a deliberate leading slash must
remove it explicitly on its side, so the same value cannot silently mean
different things in different layers. Callers must also avoid concatenating
untrusted data into local filesystem paths; this catalog only describes paths
relative to an /idgames mirror, not local extraction paths.

## Duplicate and conflict handling

- The generator rejects two entries with the same archive ID inside one
  collection.
- The same archive may appear in multiple collections, but all verification
  fields must be identical. Any difference is a hard generator error, not a
  "last one wins" merge.
- The parser applies the same rule: an identical duplicate reference is harmless,
  a conflicting duplicate is rejected with an error.
- A collection entry whose archive ID is missing from `references`, or a repeated
  archive ID inside one collection, is rejected.
- The C++ hash contains one `Reference` per ID; the collections retain their own
  display title/author metadata.

## Updating the pinned snapshot

The catalog is never refreshed from the network at application runtime. To
intentionally update it:

1. Fetch/check out an explicit Doom Launcher 667 commit.
2. Regenerate with that revision recorded:

   ```sh
   python3 Scripts/build_cacowards_catalog.py \
       --source-dir /path/to/DoomLauncher667/Collections \
       --revision <commit>
   ```

3. Review the diff. Counts, paths, sizes and checksums should only change for
   intentional upstream updates. The generator stops on a path-safety problem or
   a conflicting duplicate.
4. Optionally verify archives against an extracted /idgames mirror:

   ```sh
   python3 Scripts/build_cacowards_catalog.py \
       --source-dir /path/to/DoomLauncher667/Collections \
       --revision <commit> \
       --check \
       --verify-archives /path/to/idgames
   ```

   Any missing file or size/SHA-256/CRC-32 mismatch is reported and returns a
   non-zero exit code.
5. Run the tests:

   ```sh
   python3 -m unittest discover -s Tests/CacowardsCatalog -p 'test_*.py' -v
   Tests/CacowardsCatalog/run_qt_test.sh   # exits 77 when Qt Core is unavailable
   ```

`--check` is intended for CI and reviewers: it does not write, and fails if the
checked-in resource differs from freshly generated output.

## Mismatch policy for downloads

The catalog is a verification list, not a trust anchor for executable content.
A downloaded archive must not be presented as a verified Cacowards archive until
its exact size and SHA-256 match. On mismatch:

- reject/quarantine the file; do not silently install or launch it;
- do not delete a user's existing file automatically;
- report the expected and actual size/digest;
- retry another mirror if available;
- update the pinned catalog only through the reviewed source-update process
  above (for example if /idgames intentionally replaced an archive), never by
  trusting a response from the download mirror at runtime.

An unavailable archive is kept in the catalog so the list stays complete; the UI
can report it as unavailable rather than inventing a different file. This is
also why the reference is keyed by the numeric /idgames ID rather than by a
filename that may vary between mirrors.

## Attribution

- Catalog data adapted from **Doom Launcher 667**
  (https://github.com/Realm667/DoomLauncher667), revision
  `a703195b37ebfb8b09d92505926f9ad0885a3bc0`, licensed GPL-3.0. DoomRunnerPlus is
  also GPL-3.0; see `LICENSE`.
- Cacowards names, entry titles and author credits belong to their respective
  authors and the Doom community.
- Archive paths and IDs refer to files hosted by the public /idgames archive.
  The archives themselves are not redistributed here, and their contents remain
  the property of their respective authors.
- Cover images are intentionally not copied from the upstream collection
  manifests.

This attribution should be kept in the repository alongside the generated
catalog and referenced from release third-party notices when one is produced.