package narrative

import (
	"context"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func TestTranslationCacheLRUAndTTL(t *testing.T) {
	now := time.Date(2026, 12, 22, 12, 0, 0, 0, time.UTC)
	cache := NewTranslationCache(2, 5*time.Minute)
	cache.now = func() time.Time { return now }

	cache.Set("k1", []byte("v1"))
	cache.Set("k2", []byte("v2"))
	// Touch k1 so k2 becomes LRU.
	if got, ok := cache.Get("k1"); !ok || string(got) != "v1" {
		t.Fatalf("expected hit for k1, got %q %v", got, ok)
	}
	// Inserting k3 should evict k2.
	cache.Set("k3", []byte("v3"))
	if _, ok := cache.Get("k2"); ok {
		t.Fatal("expected k2 to be evicted by LRU")
	}
	if got, ok := cache.Get("k1"); !ok || string(got) != "v1" {
		t.Fatalf("expected k1 to survive, got %q %v", got, ok)
	}
	if stats := cache.Stats(); stats.Evictions != 1 || stats.Entries != 2 || stats.Hits != 2 || stats.Misses != 1 {
		t.Fatalf("unexpected stats: %+v", stats)
	}

	// Advance past TTL: k1 and k3 should expire.
	now = now.Add(6 * time.Minute)
	if _, ok := cache.Get("k1"); ok {
		t.Fatal("expected k1 to expire after TTL")
	}

	// Resize down and Clear.
	cache.Set("k4", []byte("v4"))
	cache.Set("k5", []byte("v5"))
	cache.Resize(1)
	if stats := cache.Stats(); stats.Entries != 1 || stats.Capacity != 1 {
		t.Fatalf("unexpected stats after resize: %+v", stats)
	}
	cache.Clear()
	if stats := cache.Stats(); stats.Entries != 0 {
		t.Fatalf("expected 0 entries after clear, got %d", stats.Entries)
	}
}

func TestTranslationCacheSingleflightDeduplication(t *testing.T) {
	cache := NewTranslationCache(16, time.Minute)
	var calls atomic.Int32
	started := make(chan struct{})
	release := make(chan struct{})

	const workers = 6
	var wg sync.WaitGroup
	results := make([]string, workers)
	hits := make([]bool, workers)

	for i := range workers {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			val, hit, err := cache.Do(context.Background(), "same-key", func(ctx context.Context) ([]byte, error) {
				if calls.Add(1) == 1 {
					close(started)
				}
				<-release
				return []byte("shared-result"), nil
			})
			if err != nil {
				t.Errorf("worker %d failed: %v", idx, err)
				return
			}
			results[idx] = string(val)
			hits[idx] = hit
		}(i)
	}

	<-started
	time.Sleep(20 * time.Millisecond)
	close(release)
	wg.Wait()

	if calls.Load() != 1 {
		t.Fatalf("expected exactly 1 upstream call, got %d", calls.Load())
	}
	for i, r := range results {
		if r != "shared-result" {
			t.Fatalf("worker %d got %q", i, r)
		}
	}
	stats := cache.Stats()
	if stats.Deduped < 1 || stats.Entries != 1 {
		t.Fatalf("expected deduped >= 1 and 1 entry, got %+v", stats)
	}
}

func TestTranslationCacheWaiterCancellationDoesNotAbortLeader(t *testing.T) {
	cache := NewTranslationCache(16, time.Minute)
	started := make(chan struct{})
	release := make(chan struct{})

	leaderDone := make(chan string, 1)
	go func() {
		val, _, err := cache.Do(context.Background(), "key", func(ctx context.Context) ([]byte, error) {
			close(started)
			<-release
			return []byte("leader-ok"), nil
		})
		if err == nil {
			leaderDone <- string(val)
		}
	}()

	<-started
	waitCtx, cancel := context.WithCancel(context.Background())
	cancel()
	_, _, err := cache.Do(waitCtx, "key", func(ctx context.Context) ([]byte, error) {
		t.Error("waiter should not invoke leader fn")
		return nil, nil
	})
	if err != context.Canceled {
		t.Fatalf("expected context.Canceled for canceled waiter, got %v", err)
	}
	close(release)
	if got := <-leaderDone; got != "leader-ok" {
		t.Fatalf("expected leader-ok, got %q", got)
	}
}
