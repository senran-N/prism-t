"""Bound the array storage retained between layout and restoration."""
from collections import OrderedDict
from threading import Lock

import numpy as np


def retained_bytes(state: dict) -> int:
    # A crop can keep an entire page alive. Charge the backing array once,
    # including masks and evidence nested in per-region metadata.
    seen: set[int] = set()

    def size(value) -> int:
        if isinstance(value, np.ndarray):
            while isinstance(value.base, np.ndarray):
                value = value.base
            if id(value) in seen:
                return 0
            seen.add(id(value))
            return value.nbytes
        if isinstance(value, (dict, list, tuple)):
            if id(value) in seen:
                return 0
            seen.add(id(value))
            return sum(map(size, value.values() if isinstance(value, dict) else value))
        return 0

    return size(state)


class LayoutCache:
    def __init__(self, max_entries: int, max_bytes: int):
        self._max_entries = max_entries
        self._max_bytes = max_bytes
        self._entries: OrderedDict[str, tuple[dict, int]] = OrderedDict()
        self._lock = Lock()
        self._bytes = self._hits = self._misses = self._evictions = self._oversized = 0

    def put(self, token: str, state: dict) -> None:
        weight = retained_bytes(state)
        with self._lock:
            old = self._entries.pop(token, None)
            if old:
                self._bytes -= old[1]
            if weight > self._max_bytes:
                # Restore can recompute from the original image on HTTP 410.
                self._oversized += 1
                return
            self._entries[token] = (state, weight)
            self._bytes += weight
            while len(self._entries) > self._max_entries or self._bytes > self._max_bytes:
                _, (_, removed) = self._entries.popitem(last=False)
                self._bytes -= removed
                self._evictions += 1

    def get(self, token: str) -> dict | None:
        with self._lock:
            entry = self._entries.get(token)
            if entry is None:
                self._misses += 1
                return None
            self._entries.move_to_end(token)
            self._hits += 1
            return entry[0]

    def stats(self) -> dict[str, int]:
        with self._lock:
            return dict(entries=len(self._entries), array_bytes=self._bytes, max_bytes=self._max_bytes,
                        hits=self._hits, misses=self._misses, evictions=self._evictions, oversized=self._oversized)
