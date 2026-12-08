#!/usr/bin/env python3
"""Tests for the pinned Cacowards catalog data and its deterministic generator."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
PROJECT_DIR = TESTS_DIR.parents[1]
sys.path.insert(0, str(PROJECT_DIR / "Scripts"))

import build_cacowards_catalog as generator  # noqa: E402


FIXTURES = TESTS_DIR / "fixtures"
FIXTURE_COLLECTIONS = FIXTURES / "Collections"
FIXTURE_OUTPUT = FIXTURES / "expected-catalog.json"
ACTUAL_CATALOG = PROJECT_DIR / "Resources" / "cacowards-catalog.json"


class CatalogGeneratorTests(unittest.TestCase):
    def test_fixture_matches_golden_output(self):
        catalog = generator.build_catalog(FIXTURE_COLLECTIONS, revision="test-revision")
        rendered = generator.render_catalog(catalog)
        self.assertEqual(rendered, FIXTURE_OUTPUT.read_text(encoding="utf-8"))
        self.assertEqual(
            catalog["counts"],
            {"collections": 2, "collectionEntries": 4, "references": 3},
        )

    def test_generator_is_deterministic(self):
        first = generator.render_catalog(
            generator.build_catalog(FIXTURE_COLLECTIONS, revision="test-revision")
        )
        second = generator.render_catalog(
            generator.build_catalog(FIXTURE_COLLECTIONS, revision="test-revision")
        )
        self.assertEqual(first, second)
        self.assertTrue(first.endswith("\n"))

    def test_check_mode_detects_stale_output(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            output = Path(temp_dir) / "catalog.json"
            output.write_text(FIXTURE_OUTPUT.read_text(encoding="utf-8"), encoding="utf-8")
            self.assertEqual(
                generator.main(
                    [
                        "--source-dir",
                        str(FIXTURE_COLLECTIONS),
                        "--output",
                        str(output),
                        "--revision",
                        "test-revision",
                        "--check",
                        "--quiet",
                    ]
                ),
                0,
            )
            output.write_text("{}\n", encoding="utf-8")
            self.assertEqual(
                generator.main(
                    [
                        "--source-dir",
                        str(FIXTURE_COLLECTIONS),
                        "--output",
                        str(output),
                        "--revision",
                        "test-revision",
                        "--check",
                        "--quiet",
                    ]
                ),
                1,
            )

    def test_cross_collection_duplicate_must_be_identical(self):
        # The fixture deliberately lists archive 101 in both years; that is valid.
        catalog = generator.build_catalog(FIXTURE_COLLECTIONS)
        self.assertEqual(len(catalog["references"]), 3)

        with tempfile.TemporaryDirectory() as temp_dir:
            collections = Path(temp_dir) / "Collections"
            collections.mkdir()
            source = json.loads(
                (FIXTURE_COLLECTIONS / "cacowards-2005.json").read_text(encoding="utf-8")
            )
            source["Entries"][0]["Reference"]["Size"] += 1
            (collections / "cacowards-2005.json").write_text(
                json.dumps(source, ensure_ascii=False), encoding="utf-8"
            )
            copy_2004 = json.loads(
                (FIXTURE_COLLECTIONS / "cacowards-2004.json").read_text(encoding="utf-8")
            )
            (collections / "cacowards-2004.json").write_text(
                json.dumps(copy_2004, ensure_ascii=False), encoding="utf-8"
            )
            with self.assertRaises(generator.CatalogError):
                generator.build_catalog(collections)

    def test_duplicate_archive_in_one_collection_is_rejected(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            collections = Path(temp_dir) / "Collections"
            collections.mkdir()
            source = json.loads(
                (FIXTURE_COLLECTIONS / "cacowards-2004.json").read_text(encoding="utf-8")
            )
            repeated = dict(source["Entries"][0])
            repeated["Title"] = "Alpha repeated"
            source["Entries"].append(repeated)
            (collections / "cacowards-2004.json").write_text(
                json.dumps(source, ensure_ascii=False), encoding="utf-8"
            )
            with self.assertRaises(generator.CatalogError):
                generator.build_catalog(collections)

    def test_unsafe_archive_paths_are_rejected(self):
        valid = [
            "levels/doom2/a-c/alpha.zip",
            "themes/one.zip",
            "a/b/c/X.ZIP",
        ]
        invalid = [
            "",
            "/levels/doom2/alpha.zip",
            "../alpha.zip",
            "levels/../alpha.zip",
            "levels//alpha.zip",
            "levels/./alpha.zip",
            "levels\\alpha.zip",
            "levels/alpha.rar",
            "levels/alpha.zip ",
            "levels/älpha.zip",
            "levels/a:b.zip",
            "levels/a?b.zip",
        ]
        for path in valid:
            self.assertTrue(generator._is_valid_archive_path(path), path)
        for path in invalid:
            self.assertFalse(generator._is_valid_archive_path(path), path)

    def test_invalid_checksum_fields_are_rejected(self):
        cases = [
            ("Sha256", "not-hex"),
            ("Sha256", "11" * 31),
            ("Size", 0),
            ("Size", generator.MAX_JSON_INTEGER + 1),
            ("Crc32", -1),
            ("Crc32", 2**32),
        ]
        with tempfile.TemporaryDirectory() as temp_dir:
            collections = Path(temp_dir) / "Collections"
            collections.mkdir()
            original = json.loads(
                (FIXTURE_COLLECTIONS / "cacowards-2004.json").read_text(encoding="utf-8")
            )
            for field, value in cases:
                with self.subTest(field=field, value=value):
                    mutated = json.loads(json.dumps(original))
                    mutated["Entries"][0]["Reference"][field] = value
                    (collections / "cacowards-2004.json").write_text(
                        json.dumps(mutated, ensure_ascii=False), encoding="utf-8"
                    )
                    with self.assertRaises(generator.CatalogError):
                        generator.build_catalog(collections)

    def test_verify_archives_reports_mismatches(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            payload = b"verified archive payload"
            archive = root / "levels" / "a.zip"
            archive.parent.mkdir(parents=True)
            archive.write_bytes(payload)
            catalog = {
                "references": [
                    {
                        "id": 1,
                        "archivePath": "levels/a.zip",
                        "size": len(payload),
                        "sha256": generator.hashlib.sha256(payload).hexdigest(),
                        "crc32": generator.zlib.crc32(payload) & 0xFFFFFFFF,
                    }
                ]
            }
            self.assertEqual(generator.verify_archives(catalog, root), [])
            archive.write_bytes(payload + b"x")
            problems = generator.verify_archives(catalog, root)
            self.assertEqual(len(problems), 1)
            self.assertIn("size", problems[0])


class PinnedSnapshotTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text = ACTUAL_CATALOG.read_text(encoding="utf-8")
        cls.catalog = json.loads(cls.text)
        cls.references = {item["id"]: item for item in cls.catalog["references"]}

    def test_expected_counts_and_pinned_source(self):
        self.assertEqual(self.catalog["formatVersion"], 1)
        self.assertEqual(
            self.catalog["counts"],
            {"collections": 22, "collectionEntries": 499, "references": 497},
        )
        self.assertEqual(len(self.catalog["collections"]), 22)
        self.assertEqual(len(self.catalog["references"]), 497)
        self.assertEqual(
            self.catalog["source"]["revision"],
            "a703195b37ebfb8b09d92505926f9ad0885a3bc0",
        )
        self.assertEqual(self.catalog["source"]["repository"], generator.PINNED_REPOSITORY)

    def test_references_are_unique_sorted_and_structurally_valid(self):
        ids = [item["id"] for item in self.catalog["references"]]
        self.assertEqual(ids, sorted(ids))
        self.assertEqual(len(ids), len(set(ids)))
        for item in self.catalog["references"]:
            with self.subTest(archive=item["id"]):
                self.assertTrue(generator._is_valid_archive_path(item["archivePath"]))
                self.assertGreater(item["size"], 0)
                self.assertGreaterEqual(item["crc32"], 0)
                self.assertLessEqual(item["crc32"], 0xFFFFFFFF)
                self.assertRegex(item["sha256"], r"^[0-9a-f]{64}$")

    def test_collections_link_to_known_references(self):
        collection_ids = set()
        for collection in self.catalog["collections"]:
            self.assertNotIn(collection["id"], collection_ids)
            collection_ids.add(collection["id"])
            self.assertEqual(
                collection["year"], int(collection["id"].rsplit("-", 1)[1])
            )
            entry_ids = [entry["id"] for entry in collection["entries"]]
            self.assertEqual(len(entry_ids), len(set(entry_ids)))
            for entry in collection["entries"]:
                self.assertIn(entry["id"], self.references)
                self.assertTrue(entry["title"])
                self.assertIsInstance(entry["author"], str)

    def test_all_duplicate_archive_ids_share_one_identical_reference(self):
        # 499 collection entries map onto 497 unique archives.
        total_entries = sum(
            len(collection["entries"]) for collection in self.catalog["collections"]
        )
        self.assertEqual(total_entries, 499)
        self.assertEqual(len(self.references), 497)

    def test_known_archive_record(self):
        action = self.references[12671]
        self.assertEqual(action["archivePath"], "levels/doom2/Ports/a-c/action.zip")
        self.assertEqual(action["size"], 15051314)
        self.assertEqual(
            action["sha256"],
            "37ff983d840a6b01314d5977158b860d77aa67f1a0dcfbd25837e1c771b3f310",
        )
        self.assertEqual(action["crc32"], 2327727899)

    def test_covers_are_not_copied(self):
        self.assertNotIn('"Cover"', self.text)
        self.assertNotIn('"covers/', self.text)
        self.assertNotIn('"cover"', self.text)

    def test_snapshot_regenerates_byte_for_byte(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            source_dir = Path(temp_dir) / "Collections"
            source_dir.mkdir()
            for collection in self.catalog["collections"]:
                entries = []
                for entry in collection["entries"]:
                    reference = self.references[entry["id"]]
                    entries.append(
                        {
                            "Title": entry["title"],
                            "Author": entry["author"],
                            "Reference": {
                                "Id": reference["id"],
                                "ArchivePath": reference["archivePath"],
                                "Sha256": reference["sha256"],
                                "Size": reference["size"],
                                "Crc32": reference["crc32"],
                            },
                        }
                    )
                source = {
                    "Id": collection["id"],
                    "Name": collection["name"],
                    "Entries": entries,
                }
                (source_dir / f"{collection['id']}.json").write_text(
                    json.dumps(source, ensure_ascii=False), encoding="utf-8"
                )

            rebuilt = generator.build_catalog(
                source_dir, revision=self.catalog["source"]["revision"]
            )
            self.assertEqual(generator.render_catalog(rebuilt), self.text)

            self.assertEqual(
                generator.main(
                    [
                        "--source-dir",
                        str(source_dir),
                        "--output",
                        str(ACTUAL_CATALOG),
                        "--revision",
                        self.catalog["source"]["revision"],
                        "--check",
                        "--quiet",
                    ]
                ),
                0,
            )


if __name__ == "__main__":
    unittest.main(verbosity=2)