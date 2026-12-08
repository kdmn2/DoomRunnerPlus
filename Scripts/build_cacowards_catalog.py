#!/usr/bin/env python3
"""Build (or verify) the pinned Cacowards reference catalog used by DoomRunnerPlus.

The input is the ``Collections/cacowards-YYYY.json`` data from Doom Launcher 667.
The output is a single deterministic JSON file bundled into the Qt resource system
and read by ``Sources/CacowardsCatalog.hpp``.

Only public catalog data is copied: collection names, entry titles/authors,
/idgames archive IDs and the archive verification fields (path, size, SHA-256,
CRC-32).  Cover images and any other artwork are deliberately not copied.

Typical refresh workflow::

    git -C /path/to/DoomLauncher667 fetch origin
    git -C /path/to/DoomLauncher667 checkout <revision>
    python3 Scripts/build_cacowards_catalog.py \
        --source-dir /path/to/DoomLauncher667/Collections \
        --revision <revision>

``--check`` verifies that the checked-in resource is exactly what the generator
would produce.  ``--verify-archives DIR`` additionally checks a local /idgames
mirror tree against the catalog's size/SHA-256/CRC-32 fields.
"""

from __future__ import annotations

import argparse
import binascii
import hashlib
import json
import os
import re
import sys
import zlib
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Tuple

FORMAT_VERSION = 1
PINNED_REPOSITORY = "https://github.com/Realm667/DoomLauncher667"
PINNED_REVISION = "a703195b37ebfb8b09d92505926f9ad0885a3bc0"

# JSON is exact for integers up to 2^53.  The C++ reader enforces the same bound,
# so a malformed catalog cannot silently wrap a size into a negative qint64.
MAX_JSON_INTEGER = 2**53
MAX_ARCHIVE_PATH_LENGTH = 1024

_SHA256_RE = re.compile(r"^[0-9a-fA-F]{64}$")
_COLLECTION_ID_RE = re.compile(r"^cacowards-(\d{4})$")
_BAD_PATH_CHARS = set('<>:"|?*\\')


class CatalogError(Exception):
    """A source file or archive path is not suitable for the pinned catalog."""


def _is_valid_archive_path(path: Any) -> bool:
    """Mirror of CacowardsCatalog::validArchivePath().

    Paths are relative to the /idgames mirror root.  A leading slash is a caller
    error and is never silently trimmed here.  Only printable ASCII is allowed
    so that the value cannot change meaning across platforms and locales.
    """
    if not isinstance(path, str):
        return False
    if not path or len(path) > MAX_ARCHIVE_PATH_LENGTH:
        return False
    if path.startswith("/"):
        return False
    if not path.isascii():
        return False
    if any(ord(ch) < 0x20 or ord(ch) > 0x7E for ch in path):
        return False
    if any(ch in _BAD_PATH_CHARS for ch in path):
        return False
    if not path.lower().endswith(".zip"):
        return False
    parts = path.split("/")
    if any(part in ("", ".", "..") for part in parts):
        return False
    return True


def _require_int(value: Any, label: str, low: int, high: int) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise CatalogError(f"{label} must be an integer")
    if value < low or value > high:
        raise CatalogError(f"{label} is outside the allowed range [{low}, {high}]: {value}")
    return value


def _normalise_reference(reference: Any, label: str) -> Dict[str, Any]:
    if not isinstance(reference, dict):
        raise CatalogError(f"{label}: Reference must be an object")

    ref_id = _require_int(reference.get("Id"), f"{label}.Id", 1, 2**31 - 1)
    archive_path = reference.get("ArchivePath")
    if not _is_valid_archive_path(archive_path):
        raise CatalogError(f"{label}.ArchivePath is not a safe relative .zip path: {archive_path!r}")

    sha = reference.get("Sha256")
    if not isinstance(sha, str) or not _SHA256_RE.fullmatch(sha):
        raise CatalogError(f"{label}.Sha256 must be 64 lowercase/uppercase hex characters")
    sha = sha.lower()

    size = _require_int(reference.get("Size"), f"{label}.Size", 1, MAX_JSON_INTEGER)
    crc = _require_int(reference.get("Crc32"), f"{label}.Crc32", 0, 0xFFFFFFFF)

    return {
        "id": ref_id,
        "archivePath": archive_path,
        "size": size,
        "sha256": sha,
        "crc32": crc,
    }


def _read_collection(path: Path) -> Tuple[Dict[str, Any], List[Dict[str, Any]]]:
    try:
        with path.open("r", encoding="utf-8") as stream:
            data = json.load(stream)
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise CatalogError(f"{path}: cannot read collection: {exc}") from exc

    if not isinstance(data, dict):
        raise CatalogError(f"{path}: top-level value must be an object")

    collection_id = data.get("Id")
    match = _COLLECTION_ID_RE.fullmatch(collection_id) if isinstance(collection_id, str) else None
    if not match or match.group(1) != path.stem.rsplit("-", 1)[-1]:
        raise CatalogError(f"{path}: Id must be 'cacowards-YYYY' and match the filename")

    year = int(match.group(1))
    if year < 2004 or year > 2100:
        raise CatalogError(f"{path}: implausible Cacowards year {year}")

    name = data.get("Name")
    if not isinstance(name, str) or not name.strip():
        raise CatalogError(f"{path}: Name must be a non-empty string")

    raw_entries = data.get("Entries")
    if not isinstance(raw_entries, list) or not raw_entries:
        raise CatalogError(f"{path}: Entries must be a non-empty array")

    entries: List[Dict[str, Any]] = []
    seen_ids = set()
    for index, raw_entry in enumerate(raw_entries):
        label = f"{path.name}:Entries[{index}]"
        if not isinstance(raw_entry, dict):
            raise CatalogError(f"{label} must be an object")
        title = raw_entry.get("Title")
        author = raw_entry.get("Author", "")
        if not isinstance(title, str) or not title.strip():
            raise CatalogError(f"{label}.Title must be a non-empty string")
        if not isinstance(author, str):
            raise CatalogError(f"{label}.Author must be a string")
        reference = _normalise_reference(raw_entry.get("Reference"), f"{label}.Reference")
        if reference["id"] in seen_ids:
            raise CatalogError(f"{label}: archive ID {reference['id']} appears more than once in this collection")
        seen_ids.add(reference["id"])
        entries.append({"title": title, "author": author, "reference": reference})

    collection = {
        "id": collection_id,
        "name": name,
        "year": year,
        "entries": entries,
    }
    return collection, [entry["reference"] for entry in entries]


def build_catalog(source_dir: Path, revision: str = PINNED_REVISION) -> Dict[str, Any]:
    """Read all ``cacowards-*.json`` collections and return the merged catalog."""
    if not source_dir.is_dir():
        raise CatalogError(f"source directory does not exist: {source_dir}")

    files = sorted(source_dir.glob("cacowards-*.json"))
    if not files:
        raise CatalogError(f"no cacowards-*.json files found in {source_dir}")

    collections: List[Dict[str, Any]] = []
    references: Dict[int, Dict[str, Any]] = {}
    collection_ids = set()

    for path in files:
        collection, collection_refs = _read_collection(path)
        if collection["id"] in collection_ids:
            raise CatalogError(f"duplicate collection ID: {collection['id']}")
        collection_ids.add(collection["id"])

        for reference in collection_refs:
            existing = references.get(reference["id"])
            if existing is None:
                references[reference["id"]] = reference
            elif existing != reference:
                # The same archive may belong to several collections, but the
                # verification fields must be byte-for-byte identical.
                raise CatalogError(
                    "conflicting references for archive ID "
                    f"{reference['id']}:\n  {existing}\n  {reference}"
                )

        collections.append(
            {
                "id": collection["id"],
                "name": collection["name"],
                "year": collection["year"],
                "entries": [
                    {
                        "title": entry["title"],
                        "author": entry["author"],
                        "id": entry["reference"]["id"],
                    }
                    for entry in collection["entries"]
                ],
            }
        )

    collections.sort(key=lambda item: (item["year"], item["id"]))
    sorted_references = [references[ref_id] for ref_id in sorted(references)]

    return {
        "formatVersion": FORMAT_VERSION,
        "source": {
            "project": "Doom Launcher 667",
            "repository": PINNED_REPOSITORY,
            "revision": revision,
            "path": "Collections/cacowards-*.json",
            "url": f"{PINNED_REPOSITORY}/tree/{revision}/Collections",
            "license": "GPL-3.0 (data copied from the Doom Launcher 667 source repository)",
            "note": (
                "Covers and other artwork are intentionally excluded. "
                "ArchivePath is relative to the /idgames mirror root. "
                "SHA-256 is lowercase hex; the C++ reader exposes it as a raw 32-byte digest."
            ),
        },
        "counts": {
            "collections": len(collections),
            "collectionEntries": sum(len(collection["entries"]) for collection in collections),
            "references": len(sorted_references),
        },
        "collections": collections,
        "references": sorted_references,
    }


def render_catalog(catalog: Dict[str, Any]) -> str:
    """Serialize the catalog deterministically (UTF-8 text with a trailing LF)."""
    return json.dumps(catalog, ensure_ascii=False, indent=2, sort_keys=False) + "\n"


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _crc32_file(path: Path) -> int:
    crc = 0
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            crc = zlib.crc32(chunk, crc)
    return crc & 0xFFFFFFFF


def verify_archives(catalog: Dict[str, Any], archive_root: Path) -> List[str]:
    """Check local archives under ``archive_root`` against the catalog fields."""
    problems: List[str] = []
    for reference in catalog["references"]:
        archive_path = reference["archivePath"]
        local_path = archive_root / archive_path
        label = f"{reference['id']} {archive_path}"
        if not local_path.is_file():
            problems.append(f"{label}: missing at {local_path}")
            continue
        size = local_path.stat().st_size
        if size != reference["size"]:
            problems.append(f"{label}: size {size} != {reference['size']}")
            continue
        actual_sha = _sha256_file(local_path)
        if actual_sha != reference["sha256"]:
            problems.append(f"{label}: SHA-256 {actual_sha} != {reference['sha256']}")
            continue
        actual_crc = _crc32_file(local_path)
        if actual_crc != reference["crc32"]:
            problems.append(f"{label}: CRC-32 {actual_crc} != {reference['crc32']}")
    return problems


def _parse_args(argv: Optional[Iterable[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Build the pinned Cacowards reference catalog for DoomRunnerPlus."
    )
    parser.add_argument(
        "--source-dir",
        type=Path,
        required=True,
        help="directory containing the Doom Launcher 667 Collections/cacowards-*.json files",
    )
    parser.add_argument(
        "--output",
        type=Path,
        default=Path(__file__).resolve().parent.parent / "Resources" / "cacowards-catalog.json",
        help="output catalog path (default: Resources/cacowards-catalog.json)",
    )
    parser.add_argument(
        "--revision",
        default=PINNED_REVISION,
        help="source revision recorded in the catalog (default: pinned revision)",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="do not write; exit non-zero if the output differs from the generated catalog",
    )
    parser.add_argument(
        "--verify-archives",
        type=Path,
        metavar="DIR",
        help="verify every catalog archive beneath DIR (an extracted /idgames mirror root)",
    )
    parser.add_argument("--quiet", action="store_true", help="only print errors")
    return parser.parse_args(argv)


def main(argv: Optional[Iterable[str]] = None) -> int:
    args = _parse_args(argv)
    try:
        catalog = build_catalog(args.source_dir, revision=args.revision)
    except CatalogError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    rendered = render_catalog(catalog)
    if args.check:
        try:
            existing = args.output.read_text(encoding="utf-8")
        except OSError as exc:
            print(f"error: cannot read {args.output}: {exc}", file=sys.stderr)
            return 1
        if existing != rendered:
            print(f"error: {args.output} is not up to date; rerun the generator", file=sys.stderr)
            return 1
    else:
        # Write to a temporary file first so an interrupted run cannot leave a
        # truncated catalog behind.
        args.output.parent.mkdir(parents=True, exist_ok=True)
        temporary = args.output.with_name(args.output.name + ".tmp")
        temporary.write_text(rendered, encoding="utf-8", newline="\n")
        os.replace(temporary, args.output)

    problems: List[str] = []
    if args.verify_archives is not None:
        problems = verify_archives(catalog, args.verify_archives)

    if not args.quiet:
        counts = catalog["counts"]
        print(
            f"{counts['collections']} collections, "
            f"{counts['collectionEntries']} entries, "
            f"{counts['references']} unique archive references"
        )

    if problems:
        for problem in problems:
            print(f"archive verification failed: {problem}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())