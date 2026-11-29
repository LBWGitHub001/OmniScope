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


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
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
