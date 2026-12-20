package server

import (
	"sync"
	"time"
)

// Sessions retain compressed inputs. Page decoding and HTTP writes happen outside the lock.
const bookIdle = 30 * time.Minute
const maxBooks = 8
const maxBookBytes = 2 * bookLimit

type bookCache struct {
	mu       sync.Mutex
	sessions map[string]*readerBook
	bytes    int
}

func (c *bookCache) add(id string, b *readerBook) bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.sessions[id] != nil || c.bytes+b.size > maxBookBytes || len(c.sessions) >= maxBooks {
		return false
	}
	if c.sessions == nil {
		c.sessions = make(map[string]*readerBook)
	}
	c.sessions[id] = b
	c.bytes += b.size
	b.deadline = time.Now().Add(bookIdle)
	b.expiry = time.AfterFunc(bookIdle, func() { c.expire(id, b) })
	return true
}

func (c *bookCache) page(id string, index int) (bookEntry, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	b := c.sessions[id]
	if b == nil || index < 0 || index >= len(b.pages) {
		return bookEntry{}, false
	}
	b.deadline = time.Now().Add(bookIdle)
	return b.pages[index], true
}

// A timer callback may already be waiting for the lock when the reader turns a page.
func (c *bookCache) expire(id string, b *readerBook) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.sessions[id] != b {
		return
	}
	if remaining := time.Until(b.deadline); remaining > 0 {
		b.expiry.Reset(remaining)
		return
	}
	c.dropLocked(id)
}

func (c *bookCache) drop(id string) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.dropLocked(id)
}

func (c *bookCache) dropLocked(id string) {
	if b := c.sessions[id]; b != nil {
		b.expiry.Stop()
		c.bytes -= b.size
		delete(c.sessions, id)
	}
}
