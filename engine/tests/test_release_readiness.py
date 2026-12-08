from __future__ import annotations

import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import platform
import threading

import pytest

from prism_t_engine import models
from prism_t_engine.source_ocr import source_ocr_directory
from prism_t_engine.typesetter_sdf import resolve_font_path


@pytest.mark.skipif(platform.machine().lower() not in {"amd64", "x86_64"}, reason="x86 CPU floating-point mode")
def test_cpu_inference_worker_flushes_subnormal_activations():
    import numpy as np
    import onnxruntime as ort
    from onnxruntime.datasets import get_example

    model = get_example("mul_1.onnx")
    # OCR may initialize ORT before Prism creates its detector.
    options = ort.SessionOptions()
    options.intra_op_num_threads = 1
    ort.InferenceSession(model, sess_options=options, providers=["CPUExecutionProvider"])
    session = models.create_ort_session(model, ["CPUExecutionProvider"])
    name = session.get_inputs()[0].name

    def multiply(x):
        return models.run_ort_on_pinned_thread(lambda: session.run(None, {name: x})[0])

    tiny = np.ones((3, 2), dtype=np.uint32).view(np.float32)
    assert not multiply(tiny).view(np.uint32).any()
    assert np.all(multiply(np.ones_like(tiny)) > 0)


def test_models_root_respects_env_overrides(monkeypatch, tmp_path):
    custom_models = tmp_path / "override_models"
    custom_data = tmp_path / "override_data"

    monkeypatch.setenv("PRISM_T_MODELS_DIR", str(custom_models))
    monkeypatch.setenv("PRISM_T_DATA_DIR", str(custom_data))
    monkeypatch.delenv("PRISM_T_LAMA_MODEL", raising=False)
    monkeypatch.delenv("PRISM_T_SOURCE_OCR_DIR", raising=False)

    assert models.models_root() == custom_models
    assert models.model_path("lama") == custom_models / models.ASSETS["lama"][0]
    assert source_ocr_directory() == custom_models / "manga_ocr_nar_small"

    # Falling back to PRISM_T_DATA_DIR/models when PRISM_T_MODELS_DIR is unset
    monkeypatch.delenv("PRISM_T_MODELS_DIR", raising=False)
    assert models.models_root() == custom_data / "models"
    assert models.model_path("comic_text") == custom_data / "models" / models.ASSETS["comic_text"][0]
    assert source_ocr_directory() == custom_data / "models" / "manga_ocr_nar_small"

    # Default repo-relative path when both are unset
    monkeypatch.delenv("PRISM_T_DATA_DIR", raising=False)
    assert models.models_root() == Path(models.__file__).resolve().parents[2] / "data" / "models"


def test_models_download_atomic_proxy_and_digest_verification(monkeypatch, tmp_path):
    payload = b"prism-t-python-model-bytes"
    expected_sha = hashlib.sha256(payload).hexdigest()
    hits = {"count": 0}

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            hits["count"] += 1
            if self.path.endswith("/good.bin"):
                self.send_response(200)
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)
            else:
                bad = b"corrupted-payload"
                self.send_response(200)
                self.send_header("Content-Length", str(len(bad)))
                self.end_headers()
                self.wfile.write(bad)

        def log_message(self, format, *args):
            return

    server = HTTPServer(("127.0.0.1", 0), Handler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        monkeypatch.setenv("PRISM_T_MODELS_DIR", str(tmp_path))
        monkeypatch.delenv("PRISM_T_PROXY_URL", raising=False)
        monkeypatch.setitem(models.ASSETS, "test_good", ("sub/good.bin", f"http://127.0.0.1:{port}/good.bin"))
        monkeypatch.setitem(models.ASSET_DIGESTS, "test_good", expected_sha)
        monkeypatch.setitem(models.ASSETS, "test_bad", ("sub/bad.bin", f"http://127.0.0.1:{port}/bad.bin"))
        monkeypatch.setitem(models.ASSET_DIGESTS, "test_bad", expected_sha)

        # Good download writes target + provenance atomically
        prov = models.download("test_good")
        target = tmp_path / "sub" / "good.bin"
        assert target.read_bytes() == payload
        assert not target.with_name(target.name + ".download").exists()
        assert prov["sha256"] == expected_sha
        prov_disk = json.loads(target.with_name(target.name + ".provenance.json").read_text(encoding="utf-8"))
        assert prov_disk["sha256"] == expected_sha

        # Bad digest raises and leaves no corrupt target or .download file
        with pytest.raises(ValueError, match="pinned publisher digest"):
            models.download("test_bad")
        bad_target = tmp_path / "sub" / "bad.bin"
        assert not bad_target.exists()
        assert not bad_target.with_name(bad_target.name + ".download").exists()

        # Proxy URL is routed through ProxyHandler when PRISM_T_PROXY_URL is set
        monkeypatch.setenv("PRISM_T_PROXY_URL", f"http://127.0.0.1:{port}")
        monkeypatch.setitem(models.ASSETS, "test_proxied", ("sub/proxied.bin", "http://example.invalid/good.bin"))
        monkeypatch.setitem(models.ASSET_DIGESTS, "test_proxied", expected_sha)
        before_hits = hits["count"]
        models.download("test_proxied")
        assert hits["count"] == before_hits + 1
        assert (tmp_path / "sub" / "proxied.bin").read_bytes() == payload
    finally:
        server.shutdown()
        server.server_close()


def test_resolve_font_path_comic_alias():
    comic_path = resolve_font_path("comic", needs_cjk=False, bold=False, required_text="HELLO")
    comic_sans_path = resolve_font_path("comic_sans", needs_cjk=False, bold=False, required_text="HELLO")
    assert comic_path is not None
    assert comic_path == comic_sans_path
