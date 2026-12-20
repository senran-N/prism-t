package server

import (
	"testing"
	"time"
)

func TestBookCacheRejectsStaleTimersAndEnforcesBudget(t *testing.T) {
	var cache bookCache
	book := &readerBook{size: bookLimit, pages: []bookEntry{{name: "one"}}}
	if !cache.add("a", book) || !cache.add("b", &readerBook{size: bookLimit}) {
		t.Fatal("valid book rejected")
	}
	defer cache.drop("a")
	defer cache.drop("b")
	if cache.add("c", &readerBook{size: 1}) {
		t.Fatal("exceeded compressed book budget")
	}
	if _, ok := cache.page("a", 0); !ok {
		t.Fatal("missing page")
	}
	cache.expire("a", book)
	if _, ok := cache.page("a", 0); !ok {
		t.Fatal("evicted active reader")
	}
	cache.drop("a")
	cache.drop("a")
	next := &readerBook{size: 2, pages: []bookEntry{{name: "two"}}}
	if !cache.add("a", next) {
		t.Fatal("book budget not released")
	}
	cache.expire("a", book)
	if p, ok := cache.page("a", 0); !ok || p.name != "two" {
		t.Fatal("stale timer removed new book")
	}
	cache.mu.Lock()
	next.deadline = time.Now().Add(-time.Second)
	cache.mu.Unlock()
	cache.expire("a", next)
	if _, ok := cache.page("a", 0); ok || cache.bytes != bookLimit {
		t.Fatal("idle expiry failed")
	}
}
