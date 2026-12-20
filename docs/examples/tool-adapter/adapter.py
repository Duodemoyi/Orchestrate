"""Local-only adapter fixtures, including real background runs. Python 3.9+, stdlib only."""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parent
STATE = ROOT / "state" / "current.json"
TOOL_ID = "example-adapter"


def atomic_json(path, payload):
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        # Same directory/filesystem; close the file before replacing on Windows.
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent,
                                         prefix=".current-", suffix=".tmp", delete=False) as stream:
            temporary = Path(stream.name)
            json.dump(payload, stream, ensure_ascii=False, indent=2, allow_nan=False)
            stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
        # A Windows reader can briefly deny delete sharing on current.json.
        # Retry only the atomic rename, for at most 310 ms of backoff.
        for attempt in range(6):
            try:
                os.replace(temporary, path)
                break
            except PermissionError as exc:
                if getattr(exc, "winerror", None) not in (5, 32, 33) or attempt == 5:
                    raise
                time.sleep(0.01 * (2 ** attempt))
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def publish(result, summary, command, settings, items=None, association=None):
    now = datetime.now().astimezone()
    payload = {
        "schema": "orchestrate-state/v1",
        "tool_id": TOOL_ID,
        "current_date": now.date().isoformat(),
        "updated_at": now.isoformat(timespec="seconds"),
        "result": result,
        "summary": summary,
        "last_command": command,
        "items": items or [],
        "settings": settings,
    }
    if association is not None:
        run_id, command_id = association
        payload["orchestrate_run"] = {"run_id": run_id, "command_id": command_id}
    atomic_json(STATE, payload)


def background_identity():
    run_id = os.environ.get("ORCHESTRATE_RUN_ID", "")
    command_id = os.environ.get("ORCHESTRATE_COMMAND_ID", "")
    if not run_id.strip() or not command_id.strip():
        raise ValueError("background fixtures require ORCHESTRATE_RUN_ID and ORCHESTRATE_COMMAND_ID")
    return run_id, command_id


def start_background(action):
    association = background_identity()
    settings = {"fixture": action}
    publish("running", "确定性后台夹具已启动", action, settings, association=association)
    try:
        options = {
            "cwd": ROOT,
            "stdin": subprocess.DEVNULL,
            "stdout": subprocess.DEVNULL,
            "stderr": subprocess.DEVNULL,
            "close_fds": True,
        }
        if os.name == "nt":
            options["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.DETACHED_PROCESS
        else:
            options["start_new_session"] = True
        subprocess.Popen(
            [sys.executable, "-u", str(Path(__file__).resolve()), "_background-worker", action],
            **options,
        )
    except Exception:
        publish("failure", "无法启动确定性后台夹具", action, settings, association=association)
        raise
    print("Background fixture started", flush=True)
    return 0


def run_background_worker(action):
    association = background_identity()
    settings = {"fixture": action}
    try:
        # Fixed local work only: no network, credentials, environment dump or external state.
        time.sleep(0.2)
        if action == "background-fail":
            raise RuntimeError("确定性后台失败夹具")
        items = [
            {"name": "step-1", "result": "success", "summary": "固定输入已校验"},
            {"name": "step-2", "result": "success", "summary": "固定结果已生成"},
        ]
        publish("success", "确定性后台夹具已完成", action, settings, items, association)
        return 0
    except Exception as error:
        publish("failure", str(error), action, settings, association=association)
        return 1


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["run", "fail", "background-run", "background-fail", "_background-worker"])
    parser.add_argument("fixture", nargs="?", choices=["background-run", "background-fail"])
    parser.add_argument("--message", default="你好 Orchestrate")
    parser.add_argument("--count", type=int, default=2)
    parser.add_argument("--uppercase", action="store_true")
    args = parser.parse_args(argv)
    if args.action == "_background-worker":
        if not args.fixture:
            parser.error("_background-worker requires a fixture")
        return run_background_worker(args.fixture)
    if args.action in {"background-run", "background-fail"}:
        if args.fixture:
            parser.error("fixture is only valid for the internal worker")
        return start_background(args.action)

    settings = {"message": args.message, "count": args.count, "uppercase": args.uppercase}
    try:
        # Business validation is also required for CLI/scheduler calls outside the UI.
        if not args.message.strip() or not 1 <= args.count <= 5:
            raise ValueError("message must be non-empty and count must be between 1 and 5")
        publish("running", "正在生成示例结果", args.action, settings)
        if args.action == "fail":
            raise RuntimeError("用于验收的模拟失败，没有执行外部操作")
        message = args.message.upper() if args.uppercase else args.message
        items = [{"name": f"item-{index + 1}", "result": "success", "summary": message}
                 for index in range(args.count)]
        publish("success", f"已生成 {len(items)} 条示例结果", args.action, settings, items)
        print(f"Completed: {len(items)} items", flush=True)
        return 0
    except Exception as error:
        # A failure must replace the previous success snapshot, not merely print stderr.
        try:
            publish("failure", str(error), args.action, settings)
        except OSError as state_error:
            print(f"Cannot write failure state: {state_error}", file=sys.stderr, flush=True)
        print(str(error), file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stderr.reconfigure(encoding="utf-8")
    raise SystemExit(main())
