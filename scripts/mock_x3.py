#!/usr/bin/env python3
"""Local mock search-API provider for the X3 real-network-stack E2E.
Serves canned JSON on 127.0.0.1:8765. Run: python mock_x3.py &

The install E2E case downloads /packages/demo-skill.zip: a real zip whose
SKILL.md bytes hash to the sha256 advertised in search results (the exact
contract np_skillmgr enforces on install)."""
import hashlib, io, json, zipfile
from http.server import BaseHTTPRequestHandler, HTTPServer

SKILL = (b"---\n"
         b"name: demo-skill\n"
         b"version: 1.0.0\n"
         b"description: E2E install verification package\n"
         b"entry: demo\n"
         b"---\n\n"
         b"# demo skill\n\nUse for E2E install verification.\n")
SHA = hashlib.sha256(SKILL).hexdigest()

_buf = io.BytesIO()
with zipfile.ZipFile(_buf, "w") as z:
    z.writestr("SKILL.md", SKILL)
ZIP = _buf.getvalue()

class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass

    def _json(self, code, obj):
        b = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        p = self.path.split("?")[0]
        if p == "/api/search":
            self._json(200, {"results": [{
                "name": "demo-skill",
                "html_url": "http://127.0.0.1:8765/packages/demo-skill.zip",
                "download_url": "http://127.0.0.1:8765/packages/demo-skill.zip",
                "sha256": SHA}]}
            )
        elif p == "/api/reject":
            self._json(200, {"results": [
                {"name": "demo-skill.md",
                 "html_url": "http://127.0.0.1:8765/files/demo-skill.md",
                 "sha256": SHA},
                {"name": "badsha.md", "html_url": "http://127.0.0.1:8765/f.md",
                 "sha256": "nothex"},
                {"name": "evil.md", "html_url": "http://evil.example.com/x.md",
                 "sha256": SHA}]})
        elif p == "/api/empty":
            self._json(200, {"results": []})
        elif p == "/api/auth401":
            self._json(401, {"message": "unauthorized"})
        elif p == "/api/rate429":
            self._json(429, {"message": "rate limited"})
        elif p == "/api/upstream500":
            self._json(500, {"message": "boom"})
        elif p == "/api/errfield":
            # server error carrying the caller's own key back (leak risk)
            key = self.headers.get("Authorization", "").removeprefix("Bearer ").strip()
            self._json(200, {"error": {"message": "invalid token " + (key or "none")}})
        elif p == "/api/big":
            self.send_response(200)
            self.send_header("Content-Length", str(3 * 1024 * 1024))
            self.end_headers()
            self.wfile.write(b"x" * (3 * 1024 * 1024))
        elif p == "/files/demo-skill.md":
            self.send_response(200)
            self.send_header("Content-Length", str(len(SKILL)))
            self.end_headers()
            self.wfile.write(SKILL)
        elif p == "/packages/demo-skill.zip":
            # install 场景下载的真实技能包：SKILL.md 字节哈希 = 搜索命中 sha256
            self.send_response(200)
            self.send_header("Content-Type", "application/zip")
            self.send_header("Content-Length", str(len(ZIP)))
            self.end_headers()
            self.wfile.write(ZIP)
        else:
            self._json(404, {"message": "not found"})

if __name__ == "__main__":
    print("mock listening 127.0.0.1:8765, sha256:", SHA, flush=True)
    HTTPServer(("127.0.0.1", 8765), H).serve_forever()
