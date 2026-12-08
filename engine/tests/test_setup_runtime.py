"""Exercise the first-run installer in a new interpreter with real local wheel files and indexes."""
import base64
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import threading
import zipfile

import pytest


def build_wheel(name, version, dependencies=()):
    dist = name.replace("-", "_")
    folder = f"{dist}-{version}.dist-info"
    metadata = f"Metadata-Version: 2.1\nName: {name}\nVersion: {version}\n"
    metadata += "".join(f"Requires-Dist: {req}\n" for req in dependencies)
    files = {
        folder + "/METADATA": (metadata + "\n").encode(),
        folder + "/WHEEL": b"Wheel-Version: 1.0\nGenerator: prism-test\nRoot-Is-Purelib: true\nTag: py3-none-any\n",
        f"{dist}/__init__.py": f"VERSION = '{version}'\n".encode(),
    }
    rows = []
    for path, content in files.items():
        digest = base64.urlsafe_b64encode(hashlib.sha256(content).digest()).decode().rstrip("=")
        rows.append(f"{path},sha256={digest},{len(content)}")
    files[folder + "/RECORD"] = ("\n".join(rows + [folder + "/RECORD,,"]) + "\n").encode()
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w") as z:
        for path, content in files.items():
            z.writestr(path, content)
    return f"{dist}-{version}-py3-none-any.whl", out.getvalue(), files[folder + "/METADATA"]


@pytest.mark.skipif(shutil.which("uv") is None, reason="requires uv")
def test_runtime_installer_resumes_verified_wheels_and_reuses_plan(tmp_path):
    uv = shutil.which("uv")
    venv = tmp_path / "venv"
    subprocess.run([sys.executable, "-m", "venv", "--without-pip", str(venv)], check=True)
    py = venv / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
    project = tmp_path / "engine"
    project.mkdir()
    (project / "pyproject.toml").write_text(
        '[project]\nname="prism-fixture"\nversion="1.0"\ndependencies=["torch>=2", "onnxruntime-gpu>=1", "reader>=1"]\n'
        '[build-system]\nrequires=[]\nbuild-backend="backend"\nbackend-path=["."]\n'
        '[tool.uv]\noverride-dependencies=["onnxruntime; sys_platform == \'never\'"]\n'
    )
    local_name, local_data, _ = build_wheel("prism-fixture", "1.0")
    (project / local_name).write_bytes(local_data)
    (project / "backend.py").write_text(
        f"from pathlib import Path\nimport shutil\ndef build_wheel(wheel_directory,*a,**kw):\n"
        f"    shutil.copyfile(Path(__file__).parent / '{local_name}',Path(wheel_directory) / '{local_name}')\n"
        f"    return '{local_name}'\n"
    )
    collections = {
        "torch-index": {"torch": build_wheel("torch", "2.0", ["helper"])},
        "simple": {n: build_wheel(n, "1.0", ["onnxruntime"] if n == "reader" else [])
                   for n in ("onnxruntime", "onnxruntime-gpu", "reader", "helper")},
    }
    index = {}
    torch_name = collections["torch-index"]["torch"][0]
    for source, packages in collections.items():
        for package, (filename, body, metadata) in packages.items():
            link = "/dist/" + filename
            index[f"/{source}/{package}/"] = (
                f'<a href="{link}#sha256={hashlib.sha256(body).hexdigest()}" '
                f'data-dist-info-metadata="sha256={hashlib.sha256(metadata).hexdigest()}">{filename}</a>'
            ).encode()
            index[link] = body
            index[link+".metadata"] = metadata
    resume_enabled = threading.Event()
    cut = 157
    requests = []

    class Handler(BaseHTTPRequestHandler):
        def serve(self, head=False):
            path = self.path
            body = index.get(path)
            if body is None:
                self.send_error(404)
                return
            byte_range = self.headers.get("Range")
            requests.append((path, byte_range))
            status = 200
            start, end = 0, len(body)-1
            if byte_range:
                first, last = byte_range.removeprefix("bytes=").split("-")
                if first:
                    start = int(first)
                    end = min(end, int(last)) if last else end
                else:
                    start = max(0, len(body)-int(last))
                status = 206
            is_torch_download = not head and path == "/dist/"+torch_name and "Python-urllib" in self.headers.get("User-Agent","")
            if is_torch_download and not resume_enabled.is_set() and byte_range:
                self.send_error(503)
                return
            self.send_response(status)
            self.send_header("Content-Type", "text/html" if path.endswith("/") else "application/octet-stream")
            self.send_header("Content-Length", str(end-start+1))
            self.send_header("Accept-Ranges", "bytes")
            if status == 206:
                self.send_header("Content-Range", f"bytes {start}-{end}/{len(body)}")
            self.end_headers()
            if not head:
                limit = cut if is_torch_download and not resume_enabled.is_set() else end+1
                self.wfile.write(body[start:limit])

        do_GET = serve

        def do_HEAD(self):
            self.serve(head=True)

        def log_message(self, *args):
            pass

    script = Path(__file__).resolve().parents[1] / "prism_t_engine/setup_runtime.py"
    cache = tmp_path / "cache"
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        url = f"http://127.0.0.1:{server.server_port}"
        command = [str(py), "-I", "-u", str(script), "--uv", uv, "--project", str(project),
                   "--profile", "cpu", "--torch-index", url+"/torch-index", "--index", url+"/simple", "--cache", str(cache)]
        env = {**os.environ, "UV_CACHE_DIR": str(tmp_path/"uv"), "NO_PROXY":"127.0.0.1"}
        try:
            fail = subprocess.run(command, env=env, capture_output=True, text=True, timeout=45)
            assert fail.returncode != 0
            partials = list(cache.rglob("*.whl.download"))
            assert len(partials)==1, fail.stderr
            assert partials[0].stat().st_size == cut
            resume_enabled.set()
            requests.clear()
            good = subprocess.run(command, env=env, capture_output=True, text=True, timeout=45)
            assert good.returncode == 0, good.stderr
            assert ("/dist/"+torch_name, f"bytes={cut}-") in requests
            assert not any(path.startswith("/torch-index/") for path, _ in requests)
            subprocess.run([str(py), "-I", "-c", "import torch,helper,reader,onnxruntime,prism_fixture"], check=True)
            requests.clear()
            subprocess.run(command, env=env, capture_output=True, check=True, timeout=45)
            assert requests == []
            cuda = command.copy()
            cuda[cuda.index("cpu")] = "cuda"
            cuda_env = tmp_path / "cuda-venv"
            subprocess.run([sys.executable, "-m", "venv", "--without-pip", str(cuda_env)], check=True)
            cuda[0] = str(cuda_env / py.relative_to(venv))
            check = subprocess.run(cuda, env=env, capture_output=True, text=True, timeout=45)
            assert check.returncode == 0, check.stderr
            subprocess.run([cuda[0], "-I", "-c", "import torch,reader,helper,onnxruntime_gpu; import importlib.util; assert importlib.util.find_spec('onnxruntime') is None"], check=True)
        finally:
            server.shutdown()
