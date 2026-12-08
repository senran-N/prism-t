import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading

import pytest

from prism_t_engine import models


@pytest.mark.parametrize("mode", ["resume", "ignore", "wrong-start", "stale-prefix", "416"])
def test_download_uses_existing_prefix_and_checks_complete_file(monkeypatch, tmp_path, mode):
    data = b"0123456789abcdefghij"
    requests = []

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            span = self.headers.get("Range")
            requests.append(span)
            if span == "bytes=7-" and mode != "ignore":
                if mode == "416":
                    self.send_error(416)
                    return
                start = 9 if mode == "wrong-start" else 7
                self.send_response(206)
                self.send_header("Content-Range", f"bytes {start}-19/20")
                body = data[start:]
            else:
                self.send_response(200)
                body = data
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            monkeypatch.setenv("PRISM_T_MODELS_DIR", str(tmp_path))
            monkeypatch.setattr(models, "ASSETS", {"fixture": ("model", f"http://127.0.0.1:{server.server_port}/weights")})
            monkeypatch.setattr(models, "ASSET_DIGESTS", {"fixture": hashlib.sha256(data).hexdigest()})
            (tmp_path / "model.download").write_bytes(b"outdate" if mode == "stale-prefix" else data[:7])
            models.main([])
            models.main(["fixture", "fixture"])
            assert (tmp_path / "model").read_bytes() == data
            expected = ["bytes=7-"] if mode in ("resume", "ignore") else ["bytes=7-", None]
            assert requests == expected
        finally:
            server.shutdown()
