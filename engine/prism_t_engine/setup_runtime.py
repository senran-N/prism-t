"""Resolve a runtime for this interpreter, then install verified local distributions."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import os
import re
import subprocess
import sys
import sysconfig
import tempfile
import time
import tomllib
from urllib.parse import unquote, urlsplit

# The setup venv has no installed engine yet; -I excludes the script directory.
if __package__:
    from .downloads import download_file
else:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from downloads import download_file


def requirement_name(spec: str) -> str:
    return re.split(r"[\s\[<>=!~;@]", spec, maxsplit=1)[0].lower().replace("_", "-")


def selected_artifact(package: dict) -> dict:
    choices = package.get("wheels") or [package.get("sdist")]
    if len(choices) != 1 or not choices[0]:
        raise ValueError(f"uv did not select a unique distribution for {package['name']} on this interpreter")
    item = choices[0]
    url = item["url"]
    name = unquote(urlsplit(url).path.rsplit("/", 1)[-1])
    sha = item.get("hashes", {}).get("sha256", "")
    if urlsplit(url).scheme not in {"http", "https"} or not re.fullmatch(r"[a-f\d]{64}", sha):
        raise ValueError(f"{package['name']}: expected an HTTP distribution with SHA-256")
    if not name or name in {".", ".."} or re.search(r'[/\\:\x00]', name):
        raise ValueError(f"{package['name']}: invalid distribution filename")
    return {"name": package["name"], "filename": name, "url": url, "sha256": sha}


def install(args: argparse.Namespace) -> None:
    project = args.project.resolve()
    config_bytes = (project / "pyproject.toml").read_bytes()
    config = tomllib.loads(config_bytes.decode("utf-8"))
    env = os.environ.copy()
    for key in ("UV_INDEX", "UV_INDEX_URL", "UV_EXTRA_INDEX_URL", "UV_DEFAULT_INDEX", "UV_FIND_LINKS"):
        env.pop(key, None)
    uv = [args.uv, "--no-config", "--no-progress", "pip"]
    python = ["--python", sys.executable]
    index = args.index or "https://pypi.org/simple"
    identity = [hashlib.sha256(config_bytes).hexdigest(), sys.version, sys.implementation.cache_tag,
                sysconfig.get_platform(), sysconfig.get_config_var("SOABI"), args.profile, args.torch_index, index,
                hashlib.sha256(Path(__file__).read_bytes()).hexdigest()]
    plans = args.cache.resolve() / "plans" / hashlib.sha256(json.dumps(identity).encode()).hexdigest()
    plans.mkdir(parents=True, exist_ok=True)
    wheel_cache = args.cache.resolve() / "artifacts"

    def resolve(label, requirements, source_index, *, no_deps=False, omit=(), overrides=()):
        plan = plans / (label + ".json")
        if plan.is_file():
            return json.loads(plan.read_text(encoding="utf-8"))
        print(f"Resolving {label} for {args.profile} / Python {sys.version.split()[0]}", flush=True)
        with tempfile.TemporaryDirectory(dir=plans) as scratch:
            directory = Path(scratch)
            requirements_path = directory / "requirements.in"
            requirements_path.write_text("\n".join(requirements) + "\n", encoding="utf-8")
            output = directory / "pylock.toml"
            command = [*uv, "compile", *python, "--quiet", "--format", "pylock.toml",
                       "--default-index", source_index, "--output-file", str(output)]
            if no_deps:
                command += ["--no-deps", "--only-binary", ":all:"]
            for name in omit:
                command += ["--no-emit-package", name]
            if overrides:
                override_path = directory / "overrides.txt"
                override_path.write_text("\n".join(overrides) + "\n", encoding="utf-8")
                command += ["--overrides", str(override_path)]
            subprocess.run([*command, str(requirements_path)], cwd=directory, env=env, check=True)
            packages = tomllib.loads(output.read_text(encoding="utf-8")).get("packages", [])
            result = [selected_artifact(package) for package in packages]
            complete = directory / "plan.json"
            complete.write_text(json.dumps(result), encoding="utf-8")
            complete.replace(plan)
        return result

    def fetch(artifacts):
        paths = []
        for artifact in artifacts:
            filename, sha = artifact["filename"], artifact["sha256"]
            target = wheel_cache / sha / filename
            print(f"Checking {filename}", flush=True)
            last_report = 0.0

            def report(received, total):
                nonlocal last_report
                now = time.monotonic()
                if now - last_report >= 1 or received == total:
                    size = f" / {total}" if total >= 0 else ""
                    print(f"{received}{size} bytes | {filename}", flush=True)
                    last_report = now

            download_file(target, artifact["url"], sha, on_progress=report)
            print(f"Verified {filename}: {target.stat().st_size} bytes", flush=True)
            paths.append(target)
        return paths

    requirements = []
    preloaded = {}
    for spec in config["project"]["dependencies"]:
        name = requirement_name(spec)
        if name == "onnxruntime-gpu" and args.profile == "cpu":
            spec = "onnxruntime" + spec[len(name):]
            name = "onnxruntime"
        if name in ("torch", "onnxruntime", "onnxruntime-gpu"):
            source_index = args.torch_index if name == "torch" else index
            selected = resolve(name, [spec], source_index, no_deps=True)
            if len(selected) != 1 or selected[0]["name"] != name:
                raise ValueError(f"No compatible {name} wheel for this runtime")
            preloaded[name] = fetch(selected)[0]
            spec = f"{name} @ {preloaded[name].as_uri()}"
        requirements.append(spec)
    # Install the declared backend too so building the bundled local project needs no index access.
    requirements.extend(config["build-system"]["requires"])
    overrides = config.get("tool", {}).get("uv", {}).get("override-dependencies", [])
    if args.profile == "cpu":
        overrides = [item for item in overrides if requirement_name(item) != "onnxruntime"]
    dependencies = resolve("dependencies", requirements, index, omit=preloaded, overrides=overrides)
    archives = [*preloaded.values(), *fetch(dependencies)]
    print(f"Installing {len(archives)} verified distributions", flush=True)
    source_builds = any(path.suffix != ".whl" for path in archives)
    source_options = ["--default-index", index] if source_builds else ["--no-index"]
    subprocess.run([*uv, "install", *python, "--no-deps", *source_options, *map(str, archives)], env=env, check=True)
    print("Installing local prism-t-engine", flush=True)
    subprocess.run([*uv, "install", *python, "--no-deps", "--no-build-isolation", "--no-index", str(project)],
                   env=env, check=True)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--project", type=Path, required=True)
    p.add_argument("--profile", choices=["cpu", "cuda"], required=True)
    p.add_argument("--torch-index", required=True)
    p.add_argument("--cache", type=Path, required=True)
    p.add_argument("--uv", required=True)
    p.add_argument("--index")
    try:
        install(p.parse_args())
    except KeyboardInterrupt:
        p.exit(130, "[canceled] Runtime installation interrupted. Downloaded bytes are retained.\n")
    except (OSError, ValueError, subprocess.CalledProcessError) as e:
        p.exit(1, f"[runtime_install_failed] {e}\n")
