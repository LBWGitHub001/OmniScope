"""CLI: invoked by host/*.sh via python -m rdbg"""

import argparse
import sys


def _parser():
    p = argparse.ArgumentParser(
        prog="rdbg",
        description="Remote Debugger host (stdlib only)",
    )
    sub = p.add_subparsers(dest="cmd")

    serve = sub.add_parser("serve", aliases=["hub"], help="unified portal (default)")
    serve.add_argument("--host", default="0.0.0.0", help="HTTP bind address")
    serve.add_argument("--port", type=int, default=8080, help="HTTP port")
    serve.add_argument("--no-browser", action="store_true")
    serve.add_argument("--open", default="/", dest="open_path",
                       help="path to open in browser")

    watch = sub.add_parser("watch", aliases=["debugger"], help="open portal home")
    watch.add_argument("--port", type=int, default=8080, help="HTTP port")
    watch.add_argument("--data-port", type=int, default=15001, help="ignored (feature starts from UI)")
    watch.add_argument("--peer-port", type=int, default=15100, help="ignored")
    watch.add_argument("--discover-port", type=int, default=15999, help="ignored")
    watch.add_argument("--control-port", type=int, default=15000, help="ignored")
    watch.add_argument("--download-assets", action="store_true", help="ignored")
    watch.add_argument("--no-browser", action="store_true", help="do not open a browser")

    cal = sub.add_parser("calibrate", help="open portal home (Calibrate is a hub feature)")
    cal.add_argument("--port", type=int, default=8080, help="HTTP port")
    cal.add_argument("--data-port", type=int, default=15001, help="ignored (feature starts from UI)")
    cal.add_argument("--peer-port", type=int, default=15100, help="ignored")
    cal.add_argument("--discover-port", type=int, default=15999, help="ignored")
    cal.add_argument("--no-browser", action="store_true", help="do not open a browser")

    rpl = sub.add_parser("replay", help="open portal home")
    rpl.add_argument("rlog", help="path to .rlog")
    rpl.add_argument("--host", default="127.0.0.1", help="HTTP bind address")
    rpl.add_argument("--port", type=int, default=8765, help="HTTP port (auto +1 if busy)")
    rpl.add_argument("--max-mb", type=int, default=1024, help="ignored; replay loads by chunk")
    rpl.add_argument("--no-browser", action="store_true", help="do not open a browser")

    dump = sub.add_parser("dump", help="export .rlog to a folder (log/plot/video)")
    dump.add_argument("rlog", help="path to .rlog")
    dump.add_argument("-o", "--output", default=None,
                      help="output directory (default: <stem>_dump next to rlog)")
    dump.add_argument("--fps", type=float, default=None,
                      help="images.mp4 frame rate (default: detect from timestamps)")

    swd = sub.add_parser("swd", help="OpenOCD SWD live memory symbol monitor")
    swd.add_argument("--port", type=int, default=8080, help="HTTP port")
    swd.add_argument("--no-browser", action="store_true")
    return p


def _open_hub(args, host="0.0.0.0", open_path="/"):
    """打开统一门户。旧子命令仍解析、仍忽略多余参数。

    @param args: 已解析的 argparse 结果，需有 ``port`` 与 ``no_browser``。
    @param host: HTTP 绑定地址。
    @param open_path: 浏览器打开的路径。
    @return: ``hub_app.run`` 的退出码。
    """
    from .apps.hub_app import run
    return run(host, args.port, args.no_browser, open_path)


def _binding_path():
    import os
    return os.path.expanduser("~/.config/omniscope/binding.json")


def _load_binding():
    import json
    import os
    path = _binding_path()
    if not os.path.exists(path):
        return {}
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def _save_binding(data):
    import json
    import os
    path = _binding_path()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2, ensure_ascii=False)


def _pick_editor():
    import os
    import shutil
    for env in ("VISUAL", "EDITOR"):
        val = os.environ.get(env, "").strip()
        if val:
            return val
    for candidate in ("nano", "vim", "vi"):
        if shutil.which(candidate):
            return candidate
    return "vi"


def _run_param_edit():
    """omniscope -p: edit temp copy, validate via param_check_bin, backup, atomic replace."""
    import os
    import shlex
    import shutil
    import subprocess
    import tempfile
    from datetime import datetime

    b = _load_binding()
    target = os.path.expanduser(b.get("robot_config_path", ""))
    template = os.path.expanduser(b.get("template_path", ""))
    checker = os.path.expanduser(b.get("param_check_bin", ""))
    backup_dir = os.path.expanduser(
        b.get("backup_dir", os.path.join(os.path.dirname(target), "backups") if target else "")
    )
    if not target or not template or not checker:
        print(
            "[omniscope] Missing binding in ~/.config/omniscope/binding.json.\n"
            "Run: omniscope param init --target <path> --template <path> --checker <param_check>",
            flush=True,
        )
        return 1
    if not os.path.exists(target):
        print(f"[omniscope] Config file not found: {target}\nRun: omniscope param init")
        return 1

    editor = shlex.split(_pick_editor())
    target_dir = os.path.dirname(target) or "."
    fd, tmp_path = tempfile.mkstemp(prefix=".robot.yaml.edit.", dir=target_dir)
    os.close(fd)
    try:
        shutil.copy2(target, tmp_path)
        while True:
            rc = subprocess.call(editor + [tmp_path])
            if rc != 0:
                print(f"[omniscope] Editor exited with code {rc}; aborting without changes.")
                return rc
            chk = subprocess.run(
                [checker, "--check", "--target", tmp_path, "--template", template],
                text=True,
                capture_output=True,
            )
            if chk.returncode == 0:
                break
            print("[omniscope] Validation FAILED:")
            if chk.stderr:
                print(chk.stderr.rstrip())
            ans = input("[R]e-edit / [A]bort? ").strip().lower()
            if ans != "r":
                print("[omniscope] Aborted; live config unchanged.")
                return 1

        if backup_dir:
            os.makedirs(backup_dir, exist_ok=True)
            stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
            shutil.copy2(target, os.path.join(backup_dir, f"robot.{stamp}.yaml"))
        from .proxy import acquire_file_lock, release_file_lock
        lock_fd = None
        try:
            lock_fd = acquire_file_lock(target, timeout_s=2.0)
            os.replace(tmp_path, target)
        finally:
            release_file_lock(lock_fd)
        print(f"[omniscope] Saved & validated: {target}")
        return 0
    finally:
        if os.path.exists(tmp_path):
            try:
                os.remove(tmp_path)
            except OSError:
                pass


def _run_param_cli(rest):
    """omniscope param <init|check|diff|sync|set|backups|restore> [args...]."""
    import os
    import subprocess

    if not rest or rest[0] in ("-h", "--help"):
        print("Usage: omniscope param <init|check|diff|sync|set|backups|restore> [options]")
        return 0

    subcmd = rest[0]
    args = rest[1:]
    b = _load_binding()

    def _pop_opt(flag, default=""):
        if flag in args:
            idx = args.index(flag)
            if idx + 1 < len(args):
                val = args[idx + 1]
                del args[idx:idx + 2]
                return os.path.expanduser(val)
        return default

    target = _pop_opt("--target", os.path.expanduser(b.get("robot_config_path", "")))
    template = _pop_opt("--template", os.path.expanduser(b.get("template_path", "")))
    checker = _pop_opt("--checker", os.path.expanduser(b.get("param_check_bin", "")))
    backup_dir = _pop_opt("--backup-dir", os.path.expanduser(b.get("backup_dir", "")))

    if subcmd == "init" and (target or template or checker or backup_dir):
        if target:
            b["robot_config_path"] = target
        if template:
            b["template_path"] = template
        if checker:
            b["param_check_bin"] = checker
        if backup_dir:
            b["backup_dir"] = backup_dir
        _save_binding(b)

    if not checker or not os.path.exists(checker):
        print(
            "[omniscope] param_check binary not configured or missing.\n"
            "Pass --checker <path/to/param_check> or re-run install.sh --checker <path>."
        )
        return 1

    cmd = [checker, f"--{subcmd}"]
    if target:
        cmd += ["--target", target]
    if template:
        cmd += ["--template", template]
    if backup_dir:
        cmd += ["--backup-dir", backup_dir]
    cmd += args
    return subprocess.call(cmd)


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv and argv[0] in ("-p", "--params"):
        return _run_param_edit()
    if argv and argv[0] == "param":
        return _run_param_cli(argv[1:])
    if not argv:
        argv = ["serve"]
    elif argv[0].startswith("-") and argv[0] not in ("-h", "--help"):
        argv = ["serve"] + argv

    args = _parser().parse_args(argv)

    if args.cmd in ("serve", "hub"):
        return _open_hub(args, args.host, args.open_path)

    if args.cmd in ("watch", "debugger", "calibrate", "swd"):
        return _open_hub(args)

    if args.cmd == "replay":
        print(f"[replay] open home, then Replay, and load: {args.rlog}", file=sys.stderr)
        return _open_hub(args, args.host)

    if args.cmd == "dump":
        from .log.dump import dump_rlog_to_path
        return dump_rlog_to_path(args.rlog, output=args.output, fps=args.fps)

    _parser().print_help()
    return 0
