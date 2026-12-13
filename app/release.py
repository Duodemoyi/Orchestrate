"""Orchestrate release checks, reproducible candidate selection and AtomGit publishing."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
PROJECT = "Duodemoyi/Orchestrate"
API = f"https://api.gitcode.com/api/v5/repos/{PROJECT}/releases"
PUBLIC = f"https://api.atomgit.com/api/v5/repos/{PROJECT}/releases"
SITE = f"https://atomgit.com/{PROJECT}/releases"
ORIGIN = f"https://gitcode.com/{PROJECT}.git"
MAX_ARCHIVE = 512 << 20


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def git(*args, stdin=None):
    result = subprocess.run(["git", *args], input=stdin, capture_output=True, encoding="utf-8",
                            cwd=ROOT, timeout=60, env={**os.environ, "GIT_TERMINAL_PROMPT": "0",
                                                       "GCM_INTERACTIVE": "Never"})
    require(result.returncode == 0, f"git {args[0]} failed ({result.returncode})")
    return result.stdout.strip()


def check_trailers(trailers, author):
    signed = re.findall(r"^Signed-off-by: (.+)$", trailers, re.M)
    assisted = re.findall(r"^Assisted-by: (.+)$", trailers, re.M)
    require(author in signed and all(re.fullmatch(r"[^<>\n]+ <[^<>\s@]+@[^<>\s@]+>", s) for s in signed),
            "Signed-off-by must include the author name and <email>")
    require(assisted and all(s.strip() and not s.startswith(("<", "#")) for s in assisted),
            "Missing Assisted-by tool name")


def notes_for(history, tag, publishing):
    sections = re.split(r"^## ", history, flags=re.M)
    require(len(sections) > 1, "Missing changelog")
    heading, _, notes = sections[1].partition("\n")
    version, _, date = heading.partition(" · ")
    require(version == tag and notes.strip(), "Top CHANGELOG entry must match CMake")
    require(sum(s.startswith(tag + " ") for s in sections[1:]) == 1, "Duplicate changelog entry")
    if publishing or date != "开发中":
        datetime.date.fromisoformat(date.strip())
    return notes.strip()


def metadata(expected=None, publishing=False):
    sha = git("rev-parse", "HEAD")
    check_trailers(git("show", "-s", "--format=%(trailers:unfold=true)", sha),
                   git("show", "-s", "--format=%an <%ae>", sha))
    cmake = (ROOT / "app/CMakeLists.txt").read_text(encoding="utf-8")
    match = re.search(r"project\(Orchestrate VERSION (\d+\.\d+\.\d+) ", cmake)
    require(match, "Missing CMake version")
    tag = "v" + match[1]
    require(expected is None or tag == expected, "Requested tag differs from CMake")
    schema = re.search(r"CurrentSchemaVersion = (\d+);",
                       (ROOT / "app/src/data/appdatabase.h").read_text(encoding="utf-8"))
    require(schema, "Missing database schema")
    notes = notes_for((ROOT / "CHANGELOG.md").read_text(encoding="utf-8"), tag, publishing)
    if git("tag", "--list", tag):
        require(git("rev-parse", tag + "^{commit}") == sha, "Local tag points at a different commit")
    return tag, sha, int(schema[1]), notes


def digest(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def inspect_archive(path, tag, sha):
    require(path.name == f"Orchestrate-{tag}-windows-x64.zip", "Unexpected archive name")
    require(0 < path.stat().st_size <= MAX_ARCHIVE, "Archive exceeds updater limit")
    sidecar = path.with_suffix(".zip.sha256")
    build = path.with_suffix(".build.json")
    require(sidecar.stat().st_size < 512 and build.stat().st_size < 16384, "Invalid sidecars")
    checksum = digest(path)
    require(sidecar.read_bytes() == f"{checksum}  {path.name}\n".encode(), "Wrong ZIP checksum or filename")
    record = json.loads(build.read_bytes())
    with zipfile.ZipFile(path) as z:
        info = z.getinfo(path.stem + "/build-info.json")
        require(info.file_size < 16384, "Invalid build-info")
        packed = json.loads(z.read(info))
        history = z.getinfo(path.stem + "/CHANGELOG.md")
        require(history.file_size <= 2 << 20 and z.read(history).decode("utf-8-sig").splitlines()
                == (ROOT / "CHANGELOG.md").read_text(encoding="utf-8-sig").splitlines(), "Stale packaged history")
    expected = dict(version=tag[1:], release_tag=tag, source_commit=sha,
                    architecture="windows-x64", configuration="Release")
    require(all(record.get(k) == v == packed.get(k) for k, v in expected.items())
            and all(record.get(k) == v for k, v in packed.items())
            and record.get("archive_bytes") == path.stat().st_size
            and record.get("archive_sha256") == checksum, "ZIP / build record / Git mismatch")
    return {p.name: (p.stat().st_size, digest(p)) for p in (sidecar, path)}


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def request(url, method="GET", headers=None, data=None, *, missing=False, download=False):
    # Only anonymous public downloads may follow redirects. Never log signed URLs.
    transport = urllib.request.build_opener() if download else urllib.request.build_opener(NoRedirect)
    try:
        req = urllib.request.Request(url, data, headers or {}, method=method)
        with transport.open(req, timeout=90) as response:
            if download:
                require(response.url.startswith("https://"), "Insecure public download")
                h, size = hashlib.sha256(), 0
                while chunk := response.read(256 * 1024):
                    size += len(chunk)
                    require(size <= MAX_ARCHIVE, "Download too large")
                    h.update(chunk)
                return size, h.hexdigest()
            if method == "PUT":
                return None
            raw = response.read(2**20 + 1)
            require(len(raw) <= 2**20, "API response too large")
            return json.loads(raw)
    except urllib.error.HTTPError as exc:
        if missing and exc.code == 404:
            return None
        raise ValueError(f"{method} HTTP {exc.code}") from None
    except (OSError, urllib.error.URLError):
        raise ValueError(f"{method} network error; retry with the same archive") from None


class AtomGit:
    def __init__(self):
        token = os.getenv("ATOMGIT_TOKEN") or os.getenv("GITCODE_TOKEN")
        if not token:
            lines = git("-c", "credential.interactive=false", "credential", "fill",
                        stdin=f"url={ORIGIN}\n\n").splitlines()
            token = next((s[9:] for s in lines if s.startswith("password=")), "")
        require(token, "Missing AtomGit API credentials")
        self.headers = {"Authorization": f"Bearer {token}"}

    def api(self, path, method="GET", payload=None, missing=False):
        return request(API + path, method, {**self.headers, "Content-Type": "application/json"},
                       json.dumps(payload, ensure_ascii=False).encode() if payload else None, missing=missing)

    def upload(self, tag, file, expected):
        spec = self.api(f"/{tag}/upload_url?file_name={file.name}")
        uri = urllib.parse.urlsplit(spec["url"])
        require(uri.scheme == "https" and uri.netloc in ("file.gitcode.com", "file.atomgit.com"),
                "Unexpected upload destination")
        headers = {k: spec["headers"][k] for k in
                   ("x-obs-meta-project-id", "x-obs-acl", "x-obs-callback", "Content-Type")}
        with file.open("rb") as stream:
            require(file.stat().st_size == expected[0] and digest(file) == expected[1], "Asset changed")
            headers["Content-Length"] = str(expected[0])
            request(spec["url"], "PUT", headers, stream)

    def public(self, path):
        return request(PUBLIC + path)

    def download(self, url):
        return request(url, download=True)


def remote_state(tag, sha):
    require(git("branch", "--show-current") == "main", "Publish from main only")
    for options in ([], ["--push"]):
        require(git("remote", "get-url", *options, "origin") == ORIGIN, "Unexpected origin")
    refs = {}
    ref = "refs/tags/" + tag
    for line in git("ls-remote", "origin", "refs/heads/main", ref, ref + "^{}").splitlines():
        value, name = line.split()
        refs[name] = value
    require(refs.get("refs/heads/main") == sha, "Remote main differs from the verified commit")
    require(refs.get(ref + "^{}", refs.get(ref, sha)) == sha, "Published tag is immutable")
    return ref in refs


def ensure_tag(tag, sha):
    exists = remote_state(tag, sha)
    if not git("tag", "--list", tag):
        if exists:
            git("fetch", "--no-tags", "origin", f"refs/tags/{tag}:refs/tags/{tag}")
        else:
            git("tag", tag, sha)
    require(git("rev-parse", tag + "^{commit}") == sha, "Local tag changed")
    if not exists:
        git("push", "--no-follow-tags", "origin", f"refs/tags/{tag}:refs/tags/{tag}")
    require(remote_state(tag, sha), "Missing remote tag")


def validate_remote(release, spec, files, complete=False):
    require(all(release.get(k) == v for k, v in spec.items()), "Release identity or notes mismatch")
    found = set()
    for item in release.get("assets", []):
        if item.get("type") != "attach":
            continue
        name = item["name"]
        require(name in files and name not in found, "Unexpected or duplicate attachment")
        size, checksum = files[name]
        require(item["size"] == size and item["digest"] == "sha256:" + checksum,
                "Remote attachment differs; will not replace it")
        found.add(name)
    if complete:
        require(found == files.keys(), "Missing attachment")
    return found


def publish(client, tag, sha, notes, path, files, tag_guard=ensure_tag):
    base = f"{SITE}/download/{tag}"
    body = (f"## Windows x64 便携版\n\n下载 [{path.name}]({base}/{path.name})，完整解压到可写目录，"
            f"运行 \x60Orchestrate.exe\x60。[SHA-256 校验文件]({base}/{path.name}.sha256)\n\n"
            f"## {tag} 更新与升级说明\n\n{notes}\n\nSHA-256 \x60{files[path.name][1]}\x60")
    spec = dict(tag_name=tag, target_commitish=sha, name="Orchestrate " + tag, body=body)
    route = "/tags/" + tag
    release = client.api(route, missing=True)
    latest = client.api("/latest", missing=True)
    if latest and latest["tag_name"] != tag:
        require(tuple(map(int, latest["tag_name"][1:].split("."))) < tuple(map(int, tag[1:].split("."))),
                "Refusing to supersede a newer release")
    if release:
        validate_remote(release, spec, files, release.get("release_status") != "pre")
    tag_guard(tag, sha)
    if not release:
        client.api("", "POST", {**spec, "release_status": "pre"})
        release = client.api(route)
    present = validate_remote(release, spec, files)
    for name, expected in files.items():
        if name not in present:
            require(release.get("release_status") == "pre", "Cannot modify a published version")
            client.upload(tag, path.parent / name, expected)
    public = client.public(route)
    validate_remote(public, spec, files, True)
    for asset in public["assets"]:
        if asset.get("type") == "attach":
            url = f"{base}/{asset['name']}"
            require(asset["browser_download_url"] == url and client.download(url) == files[asset["name"]],
                    "Public download verification failed")
    if public.get("release_status") == "pre":
        tag_guard(tag, sha)
        client.api("/" + tag, "PATCH", dict(name=spec["name"], body=body, release_status="latest"))
    latest = client.public("/latest")
    validate_remote(latest, spec, files, True)
    require(latest.get("release_status") == "latest" and latest.get("prerelease") is False,
            "Latest release not confirmed")
    print(f"{SITE}/{tag}")


def run(*args, seconds=3600, env=None):
    subprocess.run(args, cwd=ROOT, check=True, timeout=seconds, env=env)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=("check", "candidate", "publish"))
    cli.add_argument("tag", nargs="?")
    cli.add_argument("--archive", type=Path, help="Reuse a previously built candidate")
    args = cli.parse_args()
    live = args.action == "publish"
    require(not live or args.tag, "Publishing requires an explicit tag")
    source = metadata(args.tag, live)
    tag, sha, schema, notes = source
    print(f"{tag} {sha} schema {schema}", flush=True)
    if args.action == "check":
        return
    require(not git("status", "--porcelain"), "Commit all changes before building")
    if live:
        remote_state(tag, sha)
    run("pwsh", "-NoProfile", "-File", "app/check.ps1", "-Mode", "all")
    run("pwsh", "-NoProfile", "-File", "app/native-check.ps1", seconds=240)
    out = ROOT / "dist" / tag / sha[:12]
    archive = args.archive.resolve() if args.archive else out / f"Orchestrate-{tag}-windows-x64.zip"
    if not args.archive and not archive.exists():
        run("pwsh", "-NoProfile", "-File", "app/package.ps1", "-ReleaseTag", tag, "-OutputDir", str(out))
    files = inspect_archive(archive, tag, sha)
    run(sys.executable, "-I", "app/tests/verify_package.py", tag, str(schema), "--archive", str(archive),
        "--source-commit", sha, seconds=120)
    require(metadata(tag, live) == source and not git("status", "--porcelain"), "Checkout changed")
    require(files == inspect_archive(archive, tag, sha), "Archive changed")
    print("Verified", archive, files[archive.name][1], flush=True)
    if live:
        publish(AtomGit(), tag, sha, notes, archive, files)
        run("pwsh", "-NoProfile", "-File", "app/native-check.ps1", "-LiveTag", tag, seconds=210)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, subprocess.SubprocessError, zipfile.BadZipFile) as error:
        sys.exit(f"Release stopped: {error}")
