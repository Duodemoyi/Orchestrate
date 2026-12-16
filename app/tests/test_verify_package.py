"""Fixture-only failure-path tests for verify_package; no release archive is required."""
from contextlib import closing
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import sqlite3
import tempfile
import unittest
from unittest.mock import patch


SCRIPT = Path(__file__).with_name("verify_package.py")
SPEC = importlib.util.spec_from_file_location("verify_package", SCRIPT)
verify_package = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(verify_package)


class ArchiveFixtures(unittest.TestCase):
    def test_archive_sha256_success_and_tamper_failure(self):
        with tempfile.TemporaryDirectory() as temporary:
            archive = Path(temporary) / "Orchestrate-v1.1.0-windows-x64.zip"
            archive.write_bytes(b"fixture archive")
            digest = hashlib.sha256(archive.read_bytes()).hexdigest()
            archive.with_suffix(".zip.sha256").write_text(f"{digest}  {archive.name}\n")
            self.assertEqual(verify_package.verify_archive_sha256(archive), digest)
            archive.write_bytes(b"tampered")
            with self.assertRaisesRegex(AssertionError, "Archive SHA256 mismatch"):
                verify_package.verify_archive_sha256(archive)

    def test_manifest_success_hash_failure_and_uncovered_file(self):
        with tempfile.TemporaryDirectory() as temporary:
            package = Path(temporary) / "package"
            package.mkdir()
            payload = package / "Orchestrate.exe"
            payload.write_bytes(b"fixture executable")
            digest = hashlib.sha256(payload.read_bytes()).hexdigest()
            manifest = package / "files.sha256"
            manifest.write_text(f"{digest}  Orchestrate.exe\n")
            self.assertEqual(verify_package.verify_payload_manifest(package), {"Orchestrate.exe"})
            payload.write_bytes(b"tampered")
            with self.assertRaisesRegex(AssertionError, "Orchestrate.exe"):
                verify_package.verify_payload_manifest(package)
            payload.write_bytes(b"fixture executable")
            (package / "uncovered.dll").write_bytes(b"not listed")
            with self.assertRaisesRegex(AssertionError, "complete package"):
                verify_package.verify_payload_manifest(package)

    def test_duplicate_manifest_entry_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            package = Path(temporary) / "package"
            package.mkdir()
            (package / "a.dll").write_bytes(b"a")
            digest = hashlib.sha256(b"a").hexdigest()
            (package / "files.sha256").write_text(f"{digest}  a.dll\n{digest}  a.dll\n")
            with self.assertRaisesRegex(AssertionError, "Duplicate manifest entry"):
                verify_package.verify_payload_manifest(package)


class SchemaFixtures(unittest.TestCase):
    @staticmethod
    def create_schema11(path):
        with closing(sqlite3.connect(path)) as database:
            database.execute("PRAGMA user_version=11")
            database.execute("CREATE TABLE projects (target_type TEXT, target_name TEXT, target_user TEXT)")
            database.execute(
                "CREATE TABLE tool_commands ("
                "stable_key TEXT NOT NULL DEFAULT '',"
                "self_popup INTEGER NOT NULL DEFAULT 0,"
                "background INTEGER NOT NULL DEFAULT 0,"
                "background_timeout_seconds INTEGER NOT NULL DEFAULT 900)"
            )
            database.execute(
                "CREATE TABLE command_notification_preferences ("
                "tool_id INTEGER, tool_external_id TEXT, target_type TEXT,"
                "wsl_distribution TEXT, wsl_user TEXT, ssh_host TEXT, ssh_user TEXT,"
                "command_key TEXT, enabled INTEGER NOT NULL DEFAULT 0)"
            )
            database.execute(
                "CREATE TABLE workspace_recent_objects ("
                "sequence INTEGER PRIMARY KEY, object_type INTEGER, stable_key TEXT, opened_at TEXT)"
            )
            database.execute("CREATE TABLE app_settings (key TEXT PRIMARY KEY, value TEXT)")

    def test_schema11_columns_tables_and_fresh_defaults(self):
        with tempfile.TemporaryDirectory() as temporary:
            database = Path(temporary) / "fresh.sqlite3"
            self.create_schema11(database)
            result = verify_package.verify_database(database, 11)
            self.assertTrue(result["schema11"]["fresh_defaults"])
            self.assertEqual(result["schema11"]["command_columns"], [
                "background", "background_timeout_seconds", "self_popup", "stable_key",
            ])

    def test_schema13_requires_safe_control_defaults_and_modes(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "current.sqlite3"
            self.create_schema11(path)
            with closing(sqlite3.connect(path)) as connection, connection:
                connection.execute("PRAGMA user_version=13")
                connection.execute("CREATE TABLE clipboard_items (image_hash TEXT, image_bytes INTEGER)")
                connection.execute("ALTER TABLE tool_commands ADD COLUMN interactive INTEGER NOT NULL DEFAULT 0")
            with self.assertRaisesRegex(AssertionError, "control"):
                verify_package.verify_database(path, 13)
            with closing(sqlite3.connect(path)) as connection, connection:
                connection.execute("ALTER TABLE tool_commands ADD COLUMN control INTEGER NOT NULL DEFAULT 0")
                connection.execute("INSERT INTO tool_commands (stable_key) VALUES ('ordinary')")
                connection.execute("INSERT INTO tool_commands (stable_key,control) VALUES ('control',1)")
            result = verify_package.verify_database(path, 13)
            self.assertIn("control", result["schema11"]["command_columns"])
            with closing(sqlite3.connect(path)) as connection, connection:
                connection.execute("UPDATE tool_commands SET background=1 WHERE control=1")
            with self.assertRaisesRegex(AssertionError, "Invalid control"):
                verify_package.verify_database(path, 13)

    def test_schema14_requires_page_storage_and_cascade(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "pages.sqlite3"
            self.create_schema11(path)
            with closing(sqlite3.connect(path)) as connection, connection:
                connection.execute("PRAGMA user_version=14")
                connection.execute("CREATE TABLE clipboard_items (image_hash TEXT, image_bytes INTEGER)")
                connection.execute("ALTER TABLE tool_commands ADD COLUMN interactive INTEGER NOT NULL DEFAULT 0")
                connection.execute("ALTER TABLE tool_commands ADD COLUMN control INTEGER NOT NULL DEFAULT 0")
            with self.assertRaisesRegex(AssertionError, "page storage"):
                verify_package.verify_database(path, 14)
            with closing(sqlite3.connect(path)) as connection, connection:
                connection.execute("CREATE TABLE project_record_pages (record_id INTEGER REFERENCES "
                                   "project_work_records(id) ON DELETE CASCADE, position INTEGER, name TEXT, content TEXT)")
            self.assertEqual(verify_package.verify_database(path, 14)["schema"], 14)

    def test_schema10_remains_a_supported_generic_check(self):
        with tempfile.TemporaryDirectory() as temporary:
            database = Path(temporary) / "old.sqlite3"
            with closing(sqlite3.connect(database)) as connection:
                connection.execute("PRAGMA user_version=10")
                connection.execute(
                    "CREATE TABLE projects (target_type TEXT, target_name TEXT, target_user TEXT)"
                )
            self.assertIsNone(verify_package.verify_database(database, 10)["schema11"])

    def test_missing_preference_table_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            database = Path(temporary) / "broken.sqlite3"
            self.create_schema11(database)
            with closing(sqlite3.connect(database)) as connection:
                connection.execute("DROP TABLE command_notification_preferences")
            with self.assertRaisesRegex(AssertionError, "preference table"):
                verify_package.verify_database(database, 11)

    def test_nonempty_fresh_tables_and_note_are_rejected(self):
        cases = ("preference", "recent", "note")
        for case in cases:
            with self.subTest(case=case), tempfile.TemporaryDirectory() as temporary:
                database = Path(temporary) / "not-fresh.sqlite3"
                self.create_schema11(database)
                with closing(sqlite3.connect(database)) as connection, connection:
                    if case == "preference":
                        connection.execute(
                            "INSERT INTO command_notification_preferences (enabled) VALUES (1)"
                        )
                    elif case == "recent":
                        connection.execute(
                            "INSERT INTO workspace_recent_objects (object_type,stable_key,opened_at) VALUES (1,'1','now')"
                        )
                    else:
                        connection.execute(
                            "INSERT INTO app_settings VALUES ('workspace.personal_note.v1','{}')"
                        )
                with self.assertRaises(AssertionError):
                    verify_package.verify_database(database, 11)


class StartupAndExecutableFixtures(unittest.TestCase):
    def write_health(self, root, version="1.1.0", process_id=123):
        health = Path(root) / "startup.json"
        health.write_text(json.dumps({
            "version": version, "process_id": process_id, "window_visible": True,
        }), encoding="utf-8")
        return health

    @staticmethod
    def visible_home():
        return [{"title": "Orchestrate", "visible": True, "minimized": False}]

    def test_home_health_requires_splash_then_visible_home(self):
        with tempfile.TemporaryDirectory() as temporary:
            health = self.write_health(temporary)
            with patch.object(verify_package, "native_windows", return_value=self.visible_home()):
                result = verify_package.verify_home_health(health, "1.1.0", 123, True)
            self.assertEqual(result["sequence"], "splash_then_visible_home")

    def test_home_health_failure_paths(self):
        with tempfile.TemporaryDirectory() as temporary:
            health = self.write_health(temporary)
            with patch.object(verify_package, "native_windows", return_value=self.visible_home()):
                with self.assertRaisesRegex(AssertionError, "Splash"):
                    verify_package.verify_home_health(health, "1.1.0", 123, False)
            with patch.object(verify_package, "native_windows", return_value=[]):
                with self.assertRaisesRegex(AssertionError, "native home"):
                    verify_package.verify_home_health(health, "1.1.0", 123, True)
            lingering_splash = self.visible_home() + [
                {"title": "Orchestrate — Startup", "visible": True, "minimized": False},
            ]
            with patch.object(verify_package, "native_windows", return_value=lingering_splash):
                with self.assertRaisesRegex(AssertionError, "Splash remained"):
                    verify_package.verify_home_health(health, "1.1.0", 123, True)
            wrong_version = self.write_health(temporary, version="1.0.1")
            with self.assertRaisesRegex(AssertionError, "version mismatch"):
                verify_package.verify_home_health(wrong_version, "1.1.0", 123, True)

    @unittest.skipUnless(os.name == "nt", "Windows executable resource check")
    def test_non_executable_cannot_fake_version_or_icon_metadata(self):
        with tempfile.TemporaryDirectory() as temporary:
            fake = Path(temporary) / "Orchestrate.exe"
            fake.write_bytes(b"not a Windows executable")
            with self.assertRaisesRegex(AssertionError, "version resource"):
                verify_package.verify_executable_metadata(fake, "1.1.0")


if __name__ == "__main__":
    unittest.main(verbosity=2)
