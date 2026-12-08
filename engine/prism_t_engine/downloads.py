"""Install SHA-256 pinned HTTP assets. Also used before the engine dependencies exist."""
from __future__ import annotations

from collections.abc import Callable
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import time
import urllib.error
import urllib.request


class _RetryDownload(OSError):
    pass


def _lock_download(lock_file) -> None:
    try:
        if os.name == "nt":
            import msvcrt

            lock_file.seek(0)
            msvcrt.locking(lock_file.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl

            fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as exc:
        raise OSError(f"Cannot lock {lock_file.name}; another installer may be active") from exc


def _digest(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _receive(opener, url, partial, expected, progress):
    """Return the verified digest, or None if the server supplied only part of the requested range."""
    offset = partial.stat().st_size if expected and partial.exists() else 0
    headers = {"Accept-Encoding": "identity"}
    if offset:
        headers["Range"] = f"bytes={offset}-"
    request = urllib.request.Request(url, headers=headers)
    try:
        source = opener.open(request, timeout=120)
    except urllib.error.HTTPError as exc:
        exc.close()
        if exc.code == 416 and offset:
            partial.unlink()
            raise _RetryDownload("Saved byte range no longer available") from exc
        if exc.code >= 500 or exc.code in (408, 429):
            raise _RetryDownload(f"HTTP {exc.code} downloading {partial.name}") from exc
        raise
    except (OSError, http.client.HTTPException) as exc:
        raise _RetryDownload(str(exc)) from exc

    with source:
        encoding = source.headers.get("Content-Encoding", "identity").lower()
        if encoding != "identity":
            raise ValueError(f"Unexpected Content-Encoding {encoding!r}")
        end = total = int(source.headers.get("Content-Length", -1))
        if source.status == 206:
            match = re.fullmatch(r"bytes (\d+)-(\d+)/(\d+)", source.headers.get("Content-Range", ""))
            if not offset or not match:
                partial.unlink(missing_ok=True)
                raise _RetryDownload("Invalid Content-Range")
            first, last, total = map(int, match.groups())
            if first != offset or not first <= last < total or (end >= 0 and end != last-first+1):
                partial.unlink()
                raise _RetryDownload("Content-Range does not match saved bytes")
            end = last + 1
        elif source.status == 200:
            offset = 0
        else:
            raise ValueError(f"Unexpected download status {source.status}")

        with partial.open("ab" if offset else "wb") as dest:
            written = offset
            if progress:
                progress(written, total)
            while True:
                try:
                    chunk = source.read(256 * 1024)
                except (OSError, http.client.HTTPException) as exc:
                    raise _RetryDownload(str(exc)) from exc
                if not chunk:
                    break
                if end >= 0 and len(chunk) > end - written:
                    dest.truncate(offset)
                    raise _RetryDownload("Response exceeds declared range")
                dest.write(chunk)
                written += len(chunk)
                if progress:
                    progress(written, total)
    if written == 0 or (end >= 0 and written != end):
        raise _RetryDownload(f"Incomplete transfer: received {written} of {end} bytes")
    if total >= 0 and written < total:
        return None
    digest = _digest(partial)
    if expected and digest != expected:
        partial.unlink()
        message = f"{partial.name}: downloaded file differs from the pinned publisher digest"
        if offset:
            raise _RetryDownload(message)
        raise ValueError(message)
    return digest


def _install_locked(target, url, expected, progress):
    partial = target.with_name(target.name + ".download")
    for path in (target, partial):
        if expected and path.is_file() and _digest(path) == expected:
            if path == partial:
                partial.replace(target)
            return expected
    proxy = os.environ.get("PRISM_T_PROXY_URL", "").strip()
    handlers = [urllib.request.ProxyHandler({"http": proxy, "https": proxy})] if proxy else []
    opener = urllib.request.build_opener(*handlers)
    failures = 0
    while True:
        try:
            digest = _receive(opener, url, partial, expected, progress)
            if digest is not None:
                partial.replace(target)
                return digest
        except _RetryDownload:
            failures += 1
            if failures >= 3:
                raise
            time.sleep(0.25 * 2**(failures-1))


def download_file(target: Path, url: str, sha256: str, *, on_progress: Callable[[int, int], None] | None = None,
                  asset_name: str | None = None) -> str:
    """Publish a complete verified file, retaining interrupted bytes in target.download."""
    target = Path(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    expected = sha256.strip().lower()
    if expected and not re.fullmatch(r"[0-9a-f]{64}", expected):
        raise ValueError(f"Invalid SHA-256 for {target.name}")
    with target.with_name(target.name + ".download.lock").open("a+b") as lock:
        _lock_download(lock)
        digest = _install_locked(target, url, expected, on_progress)
        if asset_name is not None:
            record = {"name": asset_name, "source": url, "sha256": digest, "bytes": target.stat().st_size}
            receipt = target.with_name(target.name + ".provenance.json")
            temp = receipt.with_suffix(".json.tmp")
            temp.write_text(json.dumps(record, indent=2), encoding="utf-8")
            temp.replace(receipt)
        return digest
