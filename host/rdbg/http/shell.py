"""HTTP shell: static files, SSE, REST (GET/POST/PUT/DELETE), and WebSocket upgrade routes."""

import sys
import threading
from http.server import BaseHTTPRequestHandler
from urllib.parse import parse_qs, urlparse

from .httputil import ThreadingHTTPServer, serve_page, try_serve_static
from .sse import SSEQueue, write_sse

# JSON API 足够；更大的 POST（dump 上传）留给 handler 从 rfile 流式读。
_MAX_BUFFERED_POST = 8 * 1024 * 1024


class Shell:
    def __init__(self, name="rdbg"):
        self.name = name
        self.sse = SSEQueue()
        self.last_bind_error = None
        self._pages = {}
        self._exact = {}
        self._prefixes = []
        self._ws_prefixes = []

    def page(self, path, html_name):
        self._pages[path] = html_name

    def route(self, path, fn, methods=("GET",), prefix=False):
        for method in methods:
            method = method.upper()
            if prefix:
                self._prefixes.append((method, path, fn))
            else:
                self._exact[(method, path)] = fn
        self._prefixes.sort(key=lambda item: len(item[1]), reverse=True)

    def ws_route(self, prefix, fn):
        """注册 WebSocket Upgrade 前缀路由。"""
        self._ws_prefixes.append((prefix, fn))
        self._ws_prefixes.sort(key=lambda item: len(item[0]), reverse=True)

    def unroute(self, prefix):
        """卸掉某个实例前缀下的精确路由和前缀路由。"""
        prefix = (prefix or "").rstrip("/")
        if not prefix:
            return
        boundary = prefix + "/"
        dead = [
            key for key in self._exact
            if key[1] == prefix or key[1].startswith(boundary)
        ]
        for key in dead:
            del self._exact[key]
        self._prefixes = [
            item for item in self._prefixes
            if not (item[1] == prefix or item[1].startswith(boundary))
        ]

    def sse_route(self, path="/events", on_connect=None):
        def _events(handler):
            write_sse(handler, self.sse, on_connect=on_connect)

        self.route(path, _events)

    def bind(self, host, port, tries=1):
        handler = self._make_handler()
        self.last_bind_error = None
        n = max(1, int(tries))
        for p in range(port, port + n):
            try:
                return ThreadingHTTPServer((host, p), handler), p
            except OSError as e:
                self.last_bind_error = e
        return None, 0

    def serve(self, httpd, *, threaded=False, on_stop=None):
        try:
            if threaded:
                t = threading.Thread(target=httpd.serve_forever, daemon=True)
                t.start()
                while t.is_alive():
                    t.join(timeout=0.5)
            else:
                httpd.serve_forever()
        except KeyboardInterrupt:
            print(f"\n[{self.name}] shutting down...", file=sys.stderr)
        finally:
            if threaded:
                httpd.shutdown()
            httpd.server_close()
            if on_stop:
                on_stop()
        return 0

    def _make_handler(self):
        shell = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def send(self, code, body, ctype="application/octet-stream", cache="no-cache"):
                if isinstance(body, str):
                    body = body.encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", cache)
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                if (self.headers.get("Upgrade") or "").lower() == "websocket":
                    parsed = urlparse(self.path)
                    path = parsed.path
                    self.route_path = path
                    self.query = parse_qs(parsed.query)
                    for prefix, fn in shell._ws_prefixes:
                        if path.startswith(prefix):
                            fn(self)
                            return
                self._dispatch("GET")

            def do_POST(self):
                self._dispatch("POST")

            def do_PUT(self):
                self._dispatch("PUT")

            def do_DELETE(self):
                self._dispatch("DELETE")

            def _dispatch(self, method):
                parsed = urlparse(self.path)
                path = parsed.path
                self.route_path = path
                self.query = parse_qs(parsed.query)
                self.body = b""
                self.body_length = 0
                if method in ("POST", "PUT", "DELETE"):
                    n = int(self.headers.get("Content-Length") or 0)
                    self.body_length = n
                    if 0 < n <= _MAX_BUFFERED_POST:
                        self.body = self.rfile.read(n)

                if method == "GET":
                    html = shell._pages.get(path)
                    if html:
                        serve_page(self, html)
                        return

                fn = shell._exact.get((method, path))
                if fn:
                    fn(self)
                    return

                for m, prefix, fn in shell._prefixes:
                    if m == method and path.startswith(prefix):
                        fn(self)
                        return

                if method in ("POST", "PUT", "DELETE") and not self.body and self.body_length:
                    left = self.body_length
                    while left > 0:
                        chunk = self.rfile.read(min(1024 * 1024, left))
                        if not chunk:
                            break
                        left -= len(chunk)

                if method == "GET" and try_serve_static(self, self.path):
                    return
                self.send_error(404)

            def do_OPTIONS(self):
                self.send_response(204)
                self.send_header("Access-Control-Allow-Origin", "*")
                self.send_header("Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS")
                self.send_header("Access-Control-Allow-Headers", "Content-Type")
                self.end_headers()

        return Handler
