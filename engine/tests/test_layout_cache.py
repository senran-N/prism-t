from concurrent.futures import ThreadPoolExecutor

import numpy as np

from prism_t_engine.layout_cache import LayoutCache, retained_bytes


def test_nested_masks_and_views_share_storage():
    page = np.zeros((100, 100, 3), dtype=np.uint8)
    mask = np.zeros((20, 20), dtype=np.uint8)
    region = {"ink": mask, "evidence": (page[:3, :4], mask[:, 1:])}
    assert retained_bytes({"raw": page[:5], "stage1_meta": [region]}) == page.nbytes + mask.nbytes


def test_lru_respects_both_limits_and_replacement():
    cache = LayoutCache(max_entries=2, max_bytes=10)
    small = {"a": np.zeros(4, dtype=np.uint8)}
    cache.put("a", small)
    cache.put("b", small)
    assert cache.get("a") is small
    cache.put("c", {})
    assert cache.get("b") is None
    cache.put("c", {"a": np.zeros(7, dtype=np.uint8)})
    assert cache.get("a") is None
    cache.put("d", {"a": np.zeros(11, dtype=np.uint8)})
    assert cache.get("d") is None
    assert cache.stats() == dict(entries=1, array_bytes=7, max_bytes=10, hits=1, misses=3, evictions=2, oversized=1)
    cache.put("c", small)
    assert cache.stats()["array_bytes"] == 4


def test_concurrent_layout_and_restore():
    cache = LayoutCache(max_entries=24, max_bytes=100)

    def restore(i):
        cache.put(str(i), {"mask": np.full(30, i, dtype=np.int32)[:1]})
        assert cache.stats()["array_bytes"] <= 100
        cache.put(str(i), {"mask": np.full(10, i, dtype=np.int32)})
        hit = cache.get(str(i))
        assert hit is None or hit["mask"][0] == i

    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(restore, range(100)))
    assert cache.stats()["array_bytes"] == 80
