package narrative

import (
	"container/list"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"sync"
	"time"
)

// TranslationCacheStats reports live hit/miss/dedup/eviction counters for the translation cache.
type TranslationCacheStats struct {
	Enabled   bool  `json:"enabled"`
	Entries   int   `json:"entries"`
	Capacity  int   `json:"capacity"`
	Hits      int64 `json:"hits"`
	Misses    int64 `json:"misses"`
	Deduped   int64 `json:"deduped"`
	Evictions int64 `json:"evictions"`
}

type cacheEntry struct {
	key       string
	value     []byte
	expiresAt time.Time
}

type inflightCall struct {
	done chan struct{}
	val  []byte
	err  error
}

// TranslationCache is a bounded thread-safe LRU + TTL cache with singleflight deduplication
// so repeated or concurrent identical translation requests avoid redundant LLM calls.
type TranslationCache struct {
	mu        sync.Mutex
	capacity  int
	ttl       time.Duration
	ll        *list.List
	items     map[string]*list.Element
	inflight  map[string]*inflightCall
	hits      int64
	misses    int64
	deduped   int64
	evictions int64
	now       func() time.Time
}

// NewTranslationCache creates a bounded LRU cache. capacity <= 0 disables caching (while still allowing stats).
func NewTranslationCache(capacity int, ttl time.Duration) *TranslationCache {
	if ttl <= 0 {
		ttl = 30 * time.Minute
	}
	return &TranslationCache{
		capacity: capacity,
		ttl:      ttl,
		ll:       list.New(),
		items:    make(map[string]*list.Element),
		inflight: make(map[string]*inflightCall),
		now:      time.Now,
	}
}

// CacheKey hashes any JSON-serializable key tuple into a fixed-length hex digest.
func CacheKey(parts any) (string, error) {
	raw, err := json.Marshal(parts)
	if err != nil {
		return "", err
	}
	sum := sha256.Sum256(raw)
	return hex.EncodeToString(sum[:]), nil
}

// Get retrieves a cached payload by key if present and unexpired.
func (c *TranslationCache) Get(key string) ([]byte, bool) {
	if c == nil || c.capacity <= 0 || key == "" {
		return nil, false
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	elem, ok := c.items[key]
	if !ok {
		c.misses++
		return nil, false
	}
	entry := elem.Value.(*cacheEntry)
	if !entry.expiresAt.IsZero() && c.now().After(entry.expiresAt) {
		c.removeElement(elem)
		c.misses++
		return nil, false
	}
	c.ll.MoveToFront(elem)
	c.hits++
	out := make([]byte, len(entry.value))
	copy(out, entry.value)
	return out, true
}

// Set stores a payload in the LRU cache, evicting the least-recently-used item if full.
func (c *TranslationCache) Set(key string, value []byte) {
	if c == nil || c.capacity <= 0 || key == "" {
		return
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	cp := make([]byte, len(value))
	copy(cp, value)
	exp := c.now().Add(c.ttl)
	if elem, ok := c.items[key]; ok {
		entry := elem.Value.(*cacheEntry)
		entry.value = cp
		entry.expiresAt = exp
		c.ll.MoveToFront(elem)
		return
	}
	for c.ll.Len() >= c.capacity {
		oldest := c.ll.Back()
		if oldest == nil {
			break
		}
		c.removeElement(oldest)
		c.evictions++
	}
	elem := c.ll.PushFront(&cacheEntry{key: key, value: cp, expiresAt: exp})
	c.items[key] = elem
}

// Do executes fn with cache lookup and in-flight deduplication (singleflight).
// Waiters respect their own ctx cancellation without aborting the shared leader call.
func (c *TranslationCache) Do(ctx context.Context, key string, fn func(context.Context) ([]byte, error)) ([]byte, bool, error) {
	if c == nil || key == "" {
		val, err := fn(ctx)
		return val, false, err
	}

	c.mu.Lock()
	if c.capacity > 0 {
		if elem, ok := c.items[key]; ok {
			entry := elem.Value.(*cacheEntry)
			if entry.expiresAt.IsZero() || !c.now().After(entry.expiresAt) {
				c.ll.MoveToFront(elem)
				c.hits++
				out := make([]byte, len(entry.value))
				copy(out, entry.value)
				c.mu.Unlock()
				return out, true, nil
			}
			c.removeElement(elem)
		}
	}
	if call, ok := c.inflight[key]; ok {
		c.deduped++
		c.mu.Unlock()
		select {
		case <-ctx.Done():
			return nil, false, ctx.Err()
		case <-call.done:
			if call.err != nil {
				return nil, false, call.err
			}
			out := make([]byte, len(call.val))
			copy(out, call.val)
			return out, true, nil
		}
	}
	c.misses++
	call := &inflightCall{done: make(chan struct{})}
	c.inflight[key] = call
	c.mu.Unlock()

	val, err := fn(ctx)

	c.mu.Lock()
	call.val = val
	call.err = err
	delete(c.inflight, key)
	if err == nil && c.capacity > 0 && len(val) > 0 {
		cp := make([]byte, len(val))
		copy(cp, val)
		exp := c.now().Add(c.ttl)
		if elem, ok := c.items[key]; ok {
			entry := elem.Value.(*cacheEntry)
			entry.value = cp
			entry.expiresAt = exp
			c.ll.MoveToFront(elem)
		} else {
			for c.ll.Len() >= c.capacity {
				oldest := c.ll.Back()
				if oldest == nil {
					break
				}
				c.removeElement(oldest)
				c.evictions++
			}
			elem := c.ll.PushFront(&cacheEntry{key: key, value: cp, expiresAt: exp})
			c.items[key] = elem
		}
	}
	close(call.done)
	c.mu.Unlock()

	return val, false, err
}

// Clear removes all cached entries (useful when settings/glossary change).
func (c *TranslationCache) Clear() {
	if c == nil {
		return
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	c.ll.Init()
	c.items = make(map[string]*list.Element)
}

// Resize updates cache capacity, evicting oldest entries if shrunk.
func (c *TranslationCache) Resize(capacity int) {
	if c == nil {
		return
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	c.capacity = capacity
	if capacity <= 0 {
		c.ll.Init()
		c.items = make(map[string]*list.Element)
		return
	}
	for c.ll.Len() > capacity {
		oldest := c.ll.Back()
		if oldest == nil {
			break
		}
		c.removeElement(oldest)
		c.evictions++
	}
}

// Stats returns a snapshot of cache counters.
func (c *TranslationCache) Stats() TranslationCacheStats {
	if c == nil {
		return TranslationCacheStats{}
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	return TranslationCacheStats{
		Enabled:   c.capacity > 0,
		Entries:   c.ll.Len(),
		Capacity:  c.capacity,
		Hits:      c.hits,
		Misses:    c.misses,
		Deduped:   c.deduped,
		Evictions: c.evictions,
	}
}

func (c *TranslationCache) removeElement(elem *list.Element) {
	c.ll.Remove(elem)
	entry := elem.Value.(*cacheEntry)
	delete(c.items, entry.key)
}
