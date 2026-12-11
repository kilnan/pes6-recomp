#!/usr/bin/env python3
"""Development server for the web build (docs/WEB_PORT.md): serves web/page/ plus the build output, with the
cross-origin isolation headers SharedArrayBuffer needs. Localhost only.
usage: web/serve.py [port] [--iso <path>]   --iso also serves that file at /pes6.iso (for ?iso=pes6.iso)."""
import http.server, os, sys, functools

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PAGE = os.path.join(ROOT, "web", "page")
BUILD = os.path.join(ROOT, "work", "web", "harness-build")
args = sys.argv[1:]
iso = None
if "--iso" in args:
    i = args.index("--iso"); iso = os.path.abspath(args[i + 1]); del args[i:i + 2]
port = int(args[0]) if args else 8642

class Handler(http.server.SimpleHTTPRequestHandler):
    def translate_path(self, path):
        name = path.split("?", 1)[0].lstrip("/") or "index.html"
        if name == "pes6.iso" and iso:
            return iso
        if name.startswith("pes6_web.") or name.endswith(".wgsl"):
            return os.path.join(BUILD, name)
        return os.path.join(PAGE, os.path.basename(name))
    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cache-Control", "no-cache")
        super().end_headers()
    def log_message(self, *a):
        pass

Handler.extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, ".wasm": "application/wasm", ".js": "text/javascript"}
print(f"http://localhost:{port}/", flush=True)
http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler).serve_forever()
