"""Verify a portable release without the SDK or personal application data."""

import argparse
import base64
from contextlib import closing
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import sqlite3
import subprocess
import tempfile
import time
import zipfile


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def verify_archive_sha256(archive_path):
    expected = archive_path.with_suffix(".zip.sha256").read_text().split()[0]
    assert re.fullmatch(r"[0-9a-fA-F]{64}", expected), "Invalid archive SHA256"
    assert sha256(archive_path) == expected.lower(), "Archive SHA256 mismatch"
    return expected.lower()


def verify_payload_manifest(package):
    verified = set()
    for line in (package / "files.sha256").read_text().splitlines():
        digest, name = line.split("  ", 1)
        relative = PurePosixPath(name)
        assert not relative.is_absolute() and ".." not in relative.parts and "\\" not in name, name
        assert name not in verified, f"Duplicate manifest entry: {name}"
        assert re.fullmatch(r"[0-9a-f]{64}", digest), f"Invalid file SHA256: {name}"
        assert sha256(package / name) == digest, name
        verified.add(name)
    payload = {path.relative_to(package).as_posix() for path in package.rglob("*") if path.is_file()}
    assert payload == verified | {"files.sha256"}, "Manifest does not cover the complete package"
    return verified


class VsFixedFileInfo(ctypes.Structure):
    _fields_ = [
        ("dwSignature", wintypes.DWORD),
        ("dwStrucVersion", wintypes.DWORD),
        ("dwFileVersionMS", wintypes.DWORD),
        ("dwFileVersionLS", wintypes.DWORD),
        ("dwProductVersionMS", wintypes.DWORD),
        ("dwProductVersionLS", wintypes.DWORD),
        ("dwFileFlagsMask", wintypes.DWORD),
        ("dwFileFlags", wintypes.DWORD),
        ("dwFileOS", wintypes.DWORD),
        ("dwFileType", wintypes.DWORD),
        ("dwFileSubtype", wintypes.DWORD),
        ("dwFileDateMS", wintypes.DWORD),
        ("dwFileDateLS", wintypes.DWORD),
    ]


def executable_product_version(executable):
    assert os.name == "nt", "Executable version inspection requires Windows"
    library = ctypes.windll.version
    library.GetFileVersionInfoSizeW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(wintypes.DWORD)]
    library.GetFileVersionInfoSizeW.restype = wintypes.DWORD
    library.GetFileVersionInfoW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
    ]
    library.GetFileVersionInfoW.restype = wintypes.BOOL
    library.VerQueryValueW.argtypes = [
        wintypes.LPVOID, wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(wintypes.UINT),
    ]
    library.VerQueryValueW.restype = wintypes.BOOL
    size = library.GetFileVersionInfoSizeW(str(executable), None)
    assert size > 0, f"Executable has no version resource: {executable}"
    buffer = ctypes.create_string_buffer(size)
    assert library.GetFileVersionInfoW(str(executable), 0, size, buffer), "Cannot read version resource"
    pointer = ctypes.c_void_p()
    length = wintypes.UINT()
    assert library.VerQueryValueW(buffer, "\\", ctypes.byref(pointer), ctypes.byref(length)), "Missing VS_FIXEDFILEINFO"
    assert length.value >= ctypes.sizeof(VsFixedFileInfo), "Truncated VS_FIXEDFILEINFO"
    info = ctypes.cast(pointer, ctypes.POINTER(VsFixedFileInfo)).contents
    assert info.dwSignature == 0xFEEF04BD, "Invalid VS_FIXEDFILEINFO signature"
    return (
        f"{info.dwProductVersionMS >> 16}.{info.dwProductVersionMS & 0xffff}."
        f"{info.dwProductVersionLS >> 16}"
    )


def embedded_icon_counts(executable):
    assert os.name == "nt", "Executable icon inspection requires Windows"
    kernel32 = ctypes.windll.kernel32
    kernel32.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD]
    kernel32.LoadLibraryExW.restype = ctypes.c_void_p
    kernel32.FreeLibrary.argtypes = [ctypes.c_void_p]
    kernel32.FreeLibrary.restype = wintypes.BOOL
    callback_type = ctypes.WINFUNCTYPE(
        wintypes.BOOL, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, wintypes.LPARAM,
    )
    kernel32.EnumResourceNamesW.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, callback_type, wintypes.LPARAM,
    ]
    kernel32.EnumResourceNamesW.restype = wintypes.BOOL
    module = kernel32.LoadLibraryExW(str(executable), None, 0x00000002)
    assert module, f"Cannot inspect executable resources: {executable}"
    counts = {"groups": 0, "images": 0}
    try:
        callbacks = []
        for resource_type, key in ((14, "groups"), (3, "images")):
            def count_resource(_module, _kind, _name, _parameter, key=key):
                counts[key] += 1
                return True
            callback = callback_type(count_resource)
            callbacks.append(callback)
            kernel32.EnumResourceNamesW(module, ctypes.c_void_p(resource_type), callback, 0)
    finally:
        kernel32.FreeLibrary(module)
    return counts


def verify_executable_metadata(executable, version):
    product_version = executable_product_version(executable)
    assert product_version == version, (
        f"Executable ProductVersion {product_version} does not match {version}"
    )
    icons = embedded_icon_counts(executable)
    # The package intentionally has no loose PNG requirement: Qt resources and
    # the Windows icon are embedded in Orchestrate.exe.
    assert icons["groups"] >= 1 and icons["images"] >= 7, (
        f"Embedded multi-size icon resources are incomplete: {icons}"
    )
    return {"product_version": product_version, "embedded_icon": icons}


def quit_application(app):
    user32 = ctypes.windll.user32
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user32.PostThreadMessageW.argtypes = [wintypes.DWORD, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]

    def quit_owned_window(hwnd, _):
        pid = wintypes.DWORD()
        thread = user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value == app.pid:
            user32.PostThreadMessageW(thread, 0x0012, 0, 0)
        return True

    callback = callback_type(quit_owned_window)
    user32.EnumWindows(callback, 0)
    try:
        app.wait(timeout=5)
    except subprocess.TimeoutExpired:
        app.kill()
        app.wait()
        raise


def native_windows(process_id):
    if os.name != "nt":
        return []
    user32 = ctypes.windll.user32
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user32.IsWindowVisible.argtypes = [wintypes.HWND]
    user32.IsWindowVisible.restype = wintypes.BOOL
    user32.IsIconic.argtypes = [wintypes.HWND]
    user32.IsIconic.restype = wintypes.BOOL
    windows = []

    def collect(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == process_id:
            length = user32.GetWindowTextLengthW(hwnd)
            buffer = ctypes.create_unicode_buffer(length + 1)
            user32.GetWindowTextW(hwnd, buffer, len(buffer))
            windows.append({
                "title": buffer.value,
                "visible": bool(user32.IsWindowVisible(hwnd)),
                "minimized": bool(user32.IsIconic(hwnd)),
            })
        return True

    callback = callback_type(collect)
    assert user32.EnumWindows(callback, 0), "Cannot enumerate native application windows"
    return windows


def verify_home_health(health, version, process_id, splash_seen, expects_splash=True):
    status = json.loads(health.read_text(encoding="utf-8"))
    assert status["version"] == version, "Home health version mismatch"
    assert status["process_id"] == process_id, "Home health process identity mismatch"
    assert status["window_visible"] is True, "Home health did not confirm a visible window"
    if expects_splash:
        assert splash_seen, "The formal Splash was not observed before home health"
    windows = native_windows(process_id)
    home_visible = any(
        window["title"] == "Orchestrate" and window["visible"] and not window["minimized"]
        for window in windows
    )
    splash_visible = any(
        window["title"] == "Orchestrate — Startup" and window["visible"]
        for window in windows
    )
    assert home_visible, "Health file exists without a visible native home window"
    assert not splash_visible, "Health file was written while Splash remained visible"
    return {
        "status": status,
        "sequence": "splash_then_visible_home" if expects_splash else "visible_main_window",
        "native_home_visible": True,
        "splash_closed": True,
    }


def verify_database(database_path, schema):
    with closing(sqlite3.connect(database_path)) as database:
        assert database.execute("PRAGMA user_version").fetchone()[0] == schema
        assert database.execute("PRAGMA quick_check").fetchone()[0] == "ok"
        if schema >= 8:
            columns = {row[1] for row in database.execute("PRAGMA table_info(projects)")}
            assert "outline" not in columns
            assert {"target_type", "target_name", "target_user"} <= columns
        if schema >= 10:
            tables = {row[0] for row in database.execute("SELECT name FROM sqlite_master WHERE type='table'")}
            assert "diary_entries" not in tables and "reminders" not in tables
        if schema >= 12:
            image_columns = {row[1] for row in database.execute("PRAGMA table_info(clipboard_items)")}
            assert {"image_hash", "image_bytes"} <= image_columns, "Missing clipboard image storage fields"
        if schema >= 14:
            fields = {row[1] for row in database.execute("PRAGMA table_info(project_record_pages)")}
            assert {"record_id", "position", "name", "content"} <= fields, "Missing record page storage fields"
            references = database.execute("PRAGMA foreign_key_list(project_record_pages)")
            assert any(row[2:5] == ("project_work_records", "record_id", "id") and row[6] == "CASCADE"
                       for row in references), "Missing record page deletion cascade"
        if schema >= 15:
            fields = {row[1]: row for row in database.execute("PRAGMA table_info(project_work_records)")}
            assert "file_kind" in fields and fields["file_kind"][2:5] == ("INTEGER", 1, "0"), "Missing record type or unsafe default"
        schema11 = None
        if schema >= 11:
            command_columns = {row[1]: row for row in database.execute("PRAGMA table_info(tool_commands)")}
            expected = {
                "stable_key": "''",
                "self_popup": "0",
                "background": "0",
                "background_timeout_seconds": "900",
            }
            if schema >= 13:
                expected["control"] = "0"
            for name, default in expected.items():
                assert name in command_columns, f"Missing schema {schema} command column: {name}"
                actual = command_columns[name][4]
                assert actual is not None and actual.strip("()").strip("'\"") == default.strip("'"), (
                    f"Unexpected default for tool_commands.{name}: {actual}"
                )
            if schema >= 13:
                assert command_columns["control"][3] == 1, "tool_commands.control must be NOT NULL"
                assert database.execute(
                    "SELECT COUNT(*) FROM tool_commands WHERE control NOT IN (0,1) "
                    "OR (control=1 AND (background=1 OR interactive=1))"
                ).fetchone()[0] == 0, "Invalid control command mode"
            preference_columns = {
                row[1]: row for row in database.execute("PRAGMA table_info(command_notification_preferences)")
            }
            assert {
                "tool_id", "tool_external_id", "target_type", "wsl_distribution", "wsl_user",
                "ssh_host", "ssh_user", "command_key", "enabled",
            } <= set(preference_columns), "Schema 11 command preference table is incomplete"
            assert str(preference_columns["enabled"][4]).strip("()") == "0"
            recent_columns = {
                row[1] for row in database.execute("PRAGMA table_info(workspace_recent_objects)")
            }
            assert {"sequence", "object_type", "stable_key", "opened_at"} <= recent_columns
            assert database.execute("SELECT COUNT(*) FROM command_notification_preferences").fetchone()[0] == 0
            assert database.execute("SELECT COUNT(*) FROM workspace_recent_objects").fetchone()[0] == 0
            assert database.execute(
                "SELECT COUNT(*) FROM app_settings WHERE key='workspace.personal_note.v1'"
            ).fetchone()[0] == 0, "Fresh personal note must use empty text and Plan defaults"
            assert database.execute(
                "SELECT COUNT(*) FROM tool_commands WHERE length(trim(stable_key))=0 "
                "OR self_popup NOT IN (0,1) OR background NOT IN (0,1) "
                "OR background_timeout_seconds NOT BETWEEN 1 AND 86400"
            ).fetchone()[0] == 0
            schema11 = {
                "command_columns": sorted(expected),
                "preference_table": True,
                "recent_table": True,
                "fresh_defaults": True,
            }
    return {"schema": schema, "schema11": schema11}


def verify(version, schema, archive_path, source_commit, fixture_root):
    expected = verify_archive_sha256(archive_path)
    fixture_root.mkdir(parents=True, exist_ok=True)
    fixture = Path(tempfile.mkdtemp(prefix="发布验收 空格-", dir=fixture_root))
    package_name = f"Orchestrate-v{version}-windows-x64"
    with zipfile.ZipFile(archive_path) as archive:
        for name in archive.namelist():
            path = PurePosixPath(name)
            assert not path.is_absolute() and ".." not in path.parts and "\\" not in name, name
            assert path.parts and path.parts[0] == package_name, name
            assert not any(part in {"data", "state", "tests", ".git", "CMakeFiles"} for part in path.parts), name
            assert not name.endswith((".log", ".pdb", "CMakeCache.txt")), name
        archive.extractall(fixture)

    package = fixture / package_name
    verified = verify_payload_manifest(package)
    build_info = json.loads((package / "build-info.json").read_text())
    assert build_info["version"] == version
    assert build_info["release_tag"] == f"v{version}"
    assert build_info["source_commit"] == source_commit
    parsed_version = tuple(map(int, version.split(".")))
    for relative in (
        "Orchestrate.exe", "OrchestrateMath.exe", "Qt6Core.dll", "Qt6Gui.dll",
        "Qt6Widgets.dll", "Qt6Sql.dll", "Qt6Network.dll", "Qt6Svg.dll",
        "libgcc_s_seh-1.dll", "libstdc++-6.dll", "libwinpthread-1.dll",
        "iconengines/qsvgicon.dll", "imageformats/qgif.dll", "platforms/qwindows.dll", "sqldrivers/qsqlite.dll",
        "tls/qschannelbackend.dll", "updater/Update-Orchestrate.ps1",
    ):
        assert (package / relative).is_file(), relative
    if parsed_version < (1, 7, 0):
        assert (package / "tools/scheduled-shutdown/orchestrate-tool.json").is_file(), "tools/scheduled-shutdown/orchestrate-tool.json"
    else:
        assert not (package / "tools").exists(), "v1.7.0+ must not bundle built-in or example tools"
        assert (package / "licenses/mingw/zlib/copying.txt").is_file(), "licenses/mingw/zlib/copying.txt"
    if parsed_version >= (1, 2, 0):
        if parsed_version < (1, 7, 0):
            for relative in ("tools/example-adapter/adapter.py", "tools/example-adapter/example.json"):
                assert (package / relative).is_file(), relative
        assert (package / "CHANGELOG.md").is_file(), "CHANGELOG.md"
        history = (package / "CHANGELOG.md").read_text(encoding="utf-8")
        first = next((line for line in history.splitlines() if line.startswith("## ")), "")
        assert re.match(r"^## \[?v" + re.escape(version) + r"(?:\]|\s|$)", first), first
    if parsed_version >= (1, 2, 2):
        assert (package / "OrchestrateOcr.exe").is_file()
    executable_metadata = verify_executable_metadata(package / "Orchestrate.exe", version)

    environment = dict(os.environ)
    environment["PATH"] = str(Path(os.environ["WINDIR"]) / "System32")
    for key in ("QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH", "QT_QPA_PLATFORM", "QML2_IMPORT_PATH"):
        environment.pop(key, None)
    if tuple(map(int, version.split("."))) >= (1, 2, 2):
        ocr = subprocess.run([str(package / "OrchestrateOcr.exe")], input=b"\0"*8, capture_output=True,
                             timeout=7, cwd=fixture, env=environment, creationflags=subprocess.CREATE_NO_WINDOW)
        assert ocr.returncode == 3 and not ocr.stdout, "OCR worker did not reject invalid input"
    codes = [
        r"o_t=\operatorname{softmax}\left(\frac{q_tK_{1:t}^{\mathsf T}}{\sqrt{d_k}}\right)V_{1:t}",
        r"\underbrace{x}_{\text{中文注释}}", r"A^\top A", r"\unsupported{x}",
    ]
    render = subprocess.run(
        [str(package / "OrchestrateMath.exe")],
        input=json.dumps({"size": 20, "formulas": [{"code": code, "display": True} for code in codes]}, ensure_ascii=False).encode(),
        capture_output=True, timeout=7, cwd=fixture, env=environment,
        creationflags=subprocess.CREATE_NO_WINDOW,
    )
    assert render.returncode == 0, render.stderr
    results = [json.loads(line) for line in render.stdout.splitlines()]
    assert len(results) == 4
    for result in results[:3]:
        assert base64.b64decode(result["png"]).startswith(b"\x89PNG\r\n\x1a\n")
    assert results[3]["error"] is True

    data = package / "data"
    data.mkdir()
    with closing(sqlite3.connect(data / "orchestrate.sqlite3")) as database, database:
        database.execute("CREATE TABLE app_settings (key TEXT PRIMARY KEY, value TEXT NOT NULL)")
        database.executemany("INSERT INTO app_settings VALUES (?, 'false')", [
            ("global_shortcut_enabled",), ("clipboard.monitor",),
        ])
    (data / "update-check.json").write_text(json.dumps({"automatic_enabled": False}), encoding="utf-8")
    health_dir = fixture / ".Orchestrate-update-package-verification"
    health_dir.mkdir()
    health = health_dir / "startup.json"
    started = time.monotonic()
    app = subprocess.Popen(
        [str(package / "Orchestrate.exe"), "--update-health-file", str(health)],
        cwd=fixture, env=environment,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    try:
        # Natural completion only: there is deliberately no option to disable or
        # close Splash. Health is meaningful only after the visible home handoff.
        deadline = started + 15
        splash_seen = False
        while time.monotonic() < deadline and not health.exists() and app.poll() is None:
            splash_seen = splash_seen or any(
                window["title"] == "Orchestrate — Startup"
                and window["visible"] and not window["minimized"]
                for window in native_windows(app.pid)
            )
            time.sleep(.05)
        assert health.exists(), f"Startup did not complete: {app.poll()}"
        home_health = verify_home_health(health, version, app.pid, splash_seen, schema >= 11)
        home_health["elapsed_ms"] = round((time.monotonic() - started) * 1000)
    finally:
        quit_application(app)
    assert app.returncode == 0
    database_result = verify_database(data / "orchestrate.sqlite3", schema)
    return {
        "source_commit": build_info["source_commit"], "schema": schema, "sha256": expected,
        "verified_files": len(verified), "worker_formulas": 3, "unsupported_fallback": True,
        "native_startup": home_health["status"], "home_health": home_health,
        "executable": executable_metadata, "database": database_result,
        "clean_exit": True, "sdk_paths_removed": True, "fixture": str(fixture),
    }


def main():
    root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version", help="Application version, e.g. 1.2.0 or v1.2.0")
    parser.add_argument("schema", type=int, help="Expected SQLite schema version")
    parser.add_argument("--archive", type=Path, help="Archive path (defaults to dist/)")
    parser.add_argument("--source-commit", help="Expected source commit (defaults to HEAD)")
    parser.add_argument("--fixture-root", type=Path, default=root / "app/build-qt")
    args = parser.parse_args()
    version = args.version.removeprefix("v")
    if not re.fullmatch(r"\d+\.\d+\.\d+", version) or args.schema < 1:
        parser.error("Use a three-part version and a positive schema version")
    source_commit = args.source_commit or subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=root, text=True,
    ).strip()
    archive_path = (args.archive or root / f"dist/Orchestrate-v{version}-windows-x64.zip").resolve()
    print(json.dumps(verify(version, args.schema, archive_path, source_commit, args.fixture_root.resolve()), ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
