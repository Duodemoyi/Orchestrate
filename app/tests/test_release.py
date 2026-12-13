"""Offline publication contract. No user credentials, real tags or live APIs."""
import contextlib
import io
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import release

TAG = "v1.3.0"
SHA = "a" * 40
NAME = f"Orchestrate-{TAG}-windows-x64.zip"
FILES = {NAME + ".sha256": (10, "0" * 64), NAME: (120, "1" * 64)}


class FakeService:
    def __init__(self):
        self.record = None
        self.writes = []

    def api(self, route, method="GET", payload=None, missing=False):
        if method == "POST":
            self.writes.append("create")
            self.record = dict(**payload, assets=[], prerelease=True)
        elif method == "PATCH":
            self.writes.append("promote")
            self.record.update(**payload, prerelease=False)
        return self.record

    def public(self, route):
        return self.record

    def upload(self, tag, file, expected):
        self.writes.append(file.name)
        self.record["assets"].append(dict(name=file.name, type="attach", size=expected[0],
                                          digest="sha256:" + expected[1],
                                          browser_download_url=f"{release.SITE}/download/{tag}/{file.name}"))

    def download(self, url):
        return FILES[url.split("/")[-1]]


class ReleaseTest(unittest.TestCase):
    def publish(self, client):
        with contextlib.redirect_stdout(io.StringIO()):
            release.publish(client, TAG, SHA, "更新", Path(NAME), FILES,
                            lambda tag, sha: self.assertEqual((tag, sha), (TAG, SHA)))

    def test_trailers_require_actual_name_and_tool(self):
        name = "Example Author <author@example.test>"
        trailers = f"Assisted-by: OpenAI Codex\nSigned-off-by: {name}"
        release.check_trailers(trailers, name)
        for invalid in ("Signed-off-by: " + name, trailers.replace(name, "author@example.test"),
                        trailers.replace(name, "Other <author@example.test>")):
            with self.assertRaises(ValueError):
                release.check_trailers(invalid, name)

    def test_only_first_version_notes(self):
        data = f"# Versions\n## {TAG} · 2026-12-13\n\n正文\n\n## v1.2.0 · 2026-12-13\n旧版"
        self.assertEqual(release.notes_for(data, TAG, True), "正文")
        for invalid in (data.replace("2026-12-13", "开发中"), data.replace(TAG, "v1.1.0"),
                        data.replace("v1.2.0", TAG)):
            with self.assertRaises(ValueError):
                release.notes_for(invalid, TAG, True)

    def test_immutable_tag(self):
        for refs in (f"{SHA}\trefs/heads/main\n{'b' * 40}\trefs/tags/{TAG}",
                     f"{'b' * 40}\trefs/heads/main"):
            with patch.object(release, "git", side_effect=["main", release.ORIGIN, release.ORIGIN, refs]):
                with self.assertRaises(ValueError):
                    release.remote_state(TAG, SHA)

    def test_check_archive_provenance(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / NAME
            info = dict(version=TAG[1:], release_tag=TAG, source_commit=SHA,
                        configuration="Release", architecture="windows-x64")
            with zipfile.ZipFile(path, "w") as archive:
                archive.writestr(path.stem + "/build-info.json", json.dumps(info))
                archive.write(release.ROOT / "CHANGELOG.md", path.stem + "/CHANGELOG.md")
            digest = hashlib.sha256(path.read_bytes()).hexdigest()
            path.with_suffix(".build.json").write_text(json.dumps(dict(
                info, archive_bytes=path.stat().st_size, archive_sha256=digest)))
            checksum = path.with_suffix(".zip.sha256")
            checksum.write_bytes(f"{digest}  {path.name}\n".encode())
            self.assertIn(NAME, release.inspect_archive(path, TAG, SHA))
            with self.assertRaisesRegex(ValueError, "mismatch"):
                release.inspect_archive(path, TAG, "b" * 40)
            checksum.write_bytes(f"{digest}  other.zip\n".encode())
            with self.assertRaisesRegex(ValueError, "checksum"):
                release.inspect_archive(path, TAG, SHA)

    def test_publish_is_idempotent_and_never_overwrites(self):
        client = FakeService()
        self.publish(client)
        self.publish(client)
        self.assertEqual(client.writes, ["create", NAME + ".sha256", NAME, "promote"])
        client.record["assets"][0]["digest"] = "sha256:" + "a" * 64
        with self.assertRaisesRegex(ValueError, "will not replace"):
            self.publish(client)
        self.assertEqual(len(client.writes), 4)

    def test_resume_interrupted_upload_and_verify_public_download(self):
        client = FakeService()
        upload = client.upload

        def interrupt(tag, file, expected):
            if file.name == NAME:
                raise OSError("interrupted")
            upload(tag, file, expected)

        with patch.object(client, "upload", interrupt), self.assertRaises(OSError):
            self.publish(client)
        with patch.object(client, "download", return_value=(0, "")), self.assertRaisesRegex(ValueError, "download"):
            self.publish(client)
        self.assertEqual(client.writes, ["create", NAME + ".sha256", NAME])
        self.publish(client)
        self.assertEqual(client.writes[-1], "promote")

    def test_wrong_upload_host_is_rejected(self):
        client = FakeService()
        with patch.object(client, "api", return_value={"url": "https://invalid.test/upload"}):
            with self.assertRaisesRegex(ValueError, "destination"):
                release.AtomGit.upload(client, TAG, Path(NAME), FILES[NAME])


if __name__ == "__main__":
    unittest.main(verbosity=2)
