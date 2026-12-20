"""Run harmless documentation adapters and explicit declarations in a temporary copy."""
from datetime import date, datetime
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
from unittest.mock import patch


source = Path(__file__).resolve().parents[2] / "docs/examples/tool-adapter/adapter.py"
manifest_source = source.with_name("orchestrate-tool.json")
with tempfile.TemporaryDirectory(prefix="orchestrate-example-") as temporary:
    root = Path(temporary) / "中文 tool with spaces"
    root.mkdir()
    script = root / "adapter.py"
    shutil.copy2(source, script)
    # The consumer reads the selected file's contents; its name and extension are irrelevant.
    manifest_path = root / "中文 声明.任意扩展"
    shutil.copy2(manifest_source, manifest_path)
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    assert manifest["schema"] == "orchestrate-tool/v1" and manifest["id"] == "example-adapter"
    assert len(manifest["commands"]) == 4
    assert len({command["id"] for command in manifest["commands"]}) == 4
    state_path = root / "state/current.json"

    def run(*args, env=None):
        return subprocess.run([sys.executable, str(script), *args], cwd=temporary,
                              capture_output=True, encoding="utf-8", timeout=10, env=env)

    def run_declared(command, values, env=None):
        assert command["executable"] == "python"
        arguments = []
        for argument in command["arguments"]:
            if argument == "adapter.py":
                argument = str(script)
            else:
                for key, value in values.items():
                    argument = argument.replace("{" + key + "}", value)
            if argument:
                arguments.append(argument)
        working_directory = manifest_path.parent / manifest.get("working_directory", ".")
        return subprocess.run([sys.executable, *arguments], cwd=working_directory,
                              capture_output=True, encoding="utf-8", timeout=10, env=env)

    completed = run("run", "--message", "中文 {other} ' spaces", "--count", "3")
    assert completed.returncode == 0, completed.stderr
    state = json.loads(state_path.read_text(encoding="utf-8"))
    assert state["schema"] == "orchestrate-state/v1" and state["tool_id"] == "example-adapter"
    assert state["result"] == "success" and len(state["items"]) == 3
    assert state["items"][0]["summary"] == "中文 {other} ' spaces"
    assert "orchestrate_run" not in state
    assert datetime.fromisoformat(state["updated_at"]).tzinfo is not None
    assert date.fromisoformat(state["current_date"])

    declared = run_declared(manifest["commands"][0], {
        "message": "来自中文空格任意扩展名声明", "count": "1", "uppercase": "",
    })
    assert declared.returncode == 0, declared.stderr
    declared_state = json.loads(state_path.read_text(encoding="utf-8"))
    assert declared_state["result"] == "success" and declared_state["settings"]["count"] == 1
    assert declared_state["items"][0]["summary"] == "来自中文空格任意扩展名声明"

    for args in [("fail",), ("run", "--count", "99")]:
        failed = run(*args)
        assert failed.returncode == 1 and failed.stderr
        assert json.loads(state_path.read_text(encoding="utf-8"))["result"] == "failure"
    assert run("run", "--uppercase", "--message", "hello").returncode == 0

    # Real launcher/worker pairs prove that success and failure fixtures return only
    # the injected identity, never the rest of the inherited environment.
    for index, (action, expected) in enumerate((("background-run", "success"),
                                                ("background-fail", "failure")), start=1):
        run_id = f"adapter-example-run-{index}"
        command_id = f"id:background-{expected}"
        environment = dict(os.environ)
        environment.update({
            "ORCHESTRATE_RUN_ID": run_id,
            "ORCHESTRATE_COMMAND_ID": command_id,
            "ORCHESTRATE_TEST_SECRET": "must-not-appear-in-state",
        })
        launched = run(action, env=environment)
        assert launched.returncode == 0, launched.stderr
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            current = json.loads(state_path.read_text(encoding="utf-8"))
            if current.get("orchestrate_run") == {"run_id": run_id, "command_id": command_id} \
                    and current["result"] == expected:
                break
            time.sleep(0.02)
        else:
            raise AssertionError(f"Background fixture did not finish: {current}")
        assert current["orchestrate_run"] == {"run_id": run_id, "command_id": command_id}
        assert current["result"] == expected
        assert current["settings"] == {"fixture": action}
        serialized = json.dumps(current, ensure_ascii=False)
        assert "must-not-appear-in-state" not in serialized
        assert "ORCHESTRATE_TEST_SECRET" not in serialized
        assert not list((root / "state").glob("*.tmp"))

    spec = importlib.util.spec_from_file_location("adapter_example", script)
    adapter = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(adapter)
    if os.name == "nt":
        # A Windows reader can deny replacement. Release the handle on the first retry.
        with state_path.open("rb") as reader, patch.object(adapter.time, "sleep", lambda _: reader.close()):
            adapter.atomic_json(state_path, {"result": "refreshed"})
        assert json.loads(state_path.read_text(encoding="utf-8")) == {"result": "refreshed"}

    before = state_path.read_bytes()
    busy = PermissionError("simulated sharing violation")
    busy.winerror = 32
    with patch.object(adapter.os, "replace", side_effect=busy) as replace, patch.object(adapter.time, "sleep"):
        try:
            adapter.atomic_json(state_path, {"result": "failure"})
            raise AssertionError("Expected replace failure")
        except PermissionError:
            assert 1 < replace.call_count <= 6
    assert state_path.read_bytes() == before
    assert not list((root / "state").glob("*.tmp"))
print("PASS adapter foreground/background success/failure, paired identity, arbitrary-name declaration, atomic writes")
