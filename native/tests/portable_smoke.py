"""Observe the isolated candidate while the desktop acceptance steps run."""
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time

import psutil


def stamps(folder, recursive=False):
    pattern = folder.rglob("*") if recursive else folder.iterdir()
    result = {}
    for path in pattern:
        if path.is_file():
            st = path.stat()
            result[str(path)] = [st.st_size, st.st_mtime_ns]
    return result


def snapshot(sandbox, temp):
    return {
        "isolated_directory": stamps(sandbox, True),
        "legacy_temp": stamps(temp / "ComfyWorkflowDiff", True)
        if (temp / "ComfyWorkflowDiff").is_dir() else {},
        "temp_html": {str(p): p.stat().st_mtime_ns for p in temp.glob("*.html")},
    }


def visible_window(pid):
    user = ctypes.windll.user32
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    found = {}

    @callback_type
    def inspect(hwnd, _):
        owner = wintypes.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user.IsWindowVisible(hwnd):
            title = ctypes.create_unicode_buffer(200)
            user.GetWindowTextW(hwnd, title, len(title))
            if title.value.startswith("ComfyUI "):
                found.update(hwnd=hwnd, owner_pid=owner.value, title=title.value,
                             dpi=user.GetDpiForWindow(hwnd))
                return False
        return True

    user.EnumWindows(inspect, 0)
    return found


def main(exe, output):
    exe = exe.resolve(strict=True)
    output = output.resolve()
    env = dict(os.environ)
    windows = Path(env["WINDIR"])
    env["PATH"] = str(windows / "System32") + ";" + str(windows)
    temp = Path(env["TEMP"])
    baseline = snapshot(exe.parent, temp)
    if len(baseline["isolated_directory"]) != 1:
        raise RuntimeError("The candidate directory must contain only the EXE")
    start = time.monotonic()
    proc = subprocess.Popen([str(exe)], cwd=exe.parent, env=env, stdin=subprocess.DEVNULL,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    print(f"PID {proc.pid} | clean PATH {env['PATH']}", flush=True)
    observed = psutil.Process(proc.pid)
    children = set()
    changes = {}
    wait_time_ms = None
    main_window = {}
    samples = 0
    while proc.poll() is None:
        if not main_window:
            main_window = visible_window(proc.pid)
            if main_window:
                wait_time_ms = round((time.monotonic() - start) * 1000)
                print(json.dumps(main_window, ensure_ascii=True), flush=True)
        try:
            children.update((p.pid, p.name()) for p in observed.children(recursive=True))
        except psutil.NoSuchProcess:
            pass
        current = snapshot(exe.parent, temp)
        for name, group in current.items():
            for file in baseline[name].keys() | group.keys():
                if baseline[name].get(file) != group.get(file):
                    changes[file] = [baseline[name].get(file), group.get(file)]
        samples += 1
        time.sleep(.10)

    record = {
        "windows": sys.getwindowsversion().build,
        "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
        "executable": str(exe),
        "path": env["PATH"],
        "temp_directory": str(temp),
        "pid": proc.pid,
        "main_window": main_window,
        "time_to_first_observed_window_ms": wait_time_ms,
        "sample_count": samples,
        "sample_interval_ms": 100,
        "child_processes_observed": sorted(children),
        "file_activity_observed": changes,
        "file_baseline": baseline,
        "exit_code": proc.returncode,
    }
    output.write_text(json.dumps(record, indent=2, ensure_ascii=False), encoding="utf-8")
    print(json.dumps(record, ensure_ascii=True), flush=True)
    if not main_window or children or changes or proc.returncode:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(*(Path(arg) for arg in sys.argv[1:])))
