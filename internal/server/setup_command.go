package server

import (
	"context"
	"fmt"
	"os"
	"os/exec"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	"prism-t/internal/engine"
)

type uvOutputTracker struct {
	mu       sync.Mutex
	maxTail  int
	tail     []byte
	lineBuf  []byte
	lastLine string
}

func newUVOutputTracker(maxTail int) *uvOutputTracker {
	if maxTail <= 0 {
		maxTail = 1200
	}
	return &uvOutputTracker{maxTail: maxTail}
}

func (t *uvOutputTracker) Write(p []byte) (int, error) {
	t.mu.Lock()
	defer t.mu.Unlock()

	t.tail = append(t.tail, p...)
	keepLimit := t.maxTail * 3
	if len(t.tail) > keepLimit {
		t.tail = append([]byte(nil), t.tail[len(t.tail)-(t.maxTail*2):]...)
	}

	for _, b := range p {
		if b == '\n' || b == '\r' {
			if cleaned := sanitizeProgressLine(string(t.lineBuf), 120); cleaned != "" {
				t.lastLine = cleaned
			}
			t.lineBuf = t.lineBuf[:0]
			continue
		}
		if len(t.lineBuf) < 512 {
			t.lineBuf = append(t.lineBuf, b)
		}
	}
	return len(p), nil
}

func (t *uvOutputTracker) LastLine() string {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.lastLine != "" {
		return t.lastLine
	}
	return sanitizeProgressLine(string(t.lineBuf), 120)
}

func (t *uvOutputTracker) Tail() string {
	t.mu.Lock()
	defer t.mu.Unlock()
	raw := strings.TrimSpace(stripANSI(string(t.tail)))
	if len(raw) <= t.maxTail {
		return raw
	}
	cut := raw[len(raw)-t.maxTail:]
	for len(cut) > 0 && !utf8.RuneStart(cut[0]) {
		cut = cut[1:]
	}
	return strings.TrimSpace(cut)
}

func stripANSI(s string) string {
	if !strings.ContainsRune(s, '\x1b') {
		return s
	}
	var b strings.Builder
	b.Grow(len(s))
	for i := 0; i < len(s); i++ {
		if s[i] == '\x1b' {
			if i+1 < len(s) && s[i+1] == '[' {
				i += 2
				for i < len(s) && !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z')) {
					i++
				}
				continue
			}
			if i+1 < len(s) {
				i++
			}
			continue
		}
		b.WriteByte(s[i])
	}
	return b.String()
}

func sanitizeProgressLine(s string, maxRunes int) string {
	cleaned := strings.Join(strings.Fields(stripANSI(s)), " ")
	if cleaned == "" || maxRunes <= 0 {
		return cleaned
	}
	runes := []rune(cleaned)
	if len(runes) <= maxRunes {
		return cleaned
	}
	if maxRunes <= 3 {
		return string(runes[:maxRunes])
	}
	return string(runes[:maxRunes-3]) + "..."
}

func runSetupCommand(
	ctx context.Context,
	uvBin, workDir, proxyURL string,
	args []string,
	onProgress func(time.Duration, string),
) error {
	if ctx.Err() != nil {
		return ctx.Err()
	}

	cmd := exec.CommandContext(ctx, uvBin, args...)
	cmd.Dir = workDir
	cmd.Env = withProxyEnv(os.Environ(), proxyURL)
	engine.HideCommandWindow(cmd)
	configureSetupProcessGroup(cmd)
	cmd.WaitDelay = 2 * time.Second

	tracker := newUVOutputTracker(1200)
	cmd.Stdout = tracker
	cmd.Stderr = tracker

	if err := cmd.Start(); err != nil {
		return err
	}

	proc := cmd.Process
	tree, err := attachSetupProcessTree(proc)
	if err != nil {
		_ = proc.Kill()
		_ = cmd.Wait()
		return fmt.Errorf("supervise setup process: %w", err)
	}
	defer tree.Close()

	waitDone := make(chan struct{})
	cancelDone := make(chan struct{})
	go func() {
		defer close(cancelDone)
		select {
		case <-ctx.Done():
			tree.Close()
		case <-waitDone:
		}
	}()

	tickerDone := make(chan struct{})
	go func() {
		defer close(tickerDone)
		if onProgress == nil {
			return
		}
		start := time.Now()
		ticker := time.NewTicker(1 * time.Second)
		defer ticker.Stop()

		for {
			select {
			case <-waitDone:
				return
			case <-ctx.Done():
				return
			case now := <-ticker.C:
				if ctx.Err() != nil {
					return
				}
				onProgress(now.Sub(start), tracker.LastLine())
			}
		}
	}()

	waitErr := cmd.Wait()
	close(waitDone)
	<-tickerDone
	<-cancelDone

	if waitErr != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		tail := tracker.Tail()
		if tail != "" {
			return fmt.Errorf("%w: %s", waitErr, tail)
		}
		return waitErr
	}
	return nil
}

func withProxyEnv(base []string, proxyURL string) []string {
	p := strings.TrimSpace(proxyURL)
	out := make([]string, 0, len(base)+6)
	for _, kv := range base {
		upper := strings.ToUpper(kv)
		if strings.HasPrefix(upper, "PRISM_T_PROXY_URL=") {
			continue
		}
		if p != "" && (strings.HasPrefix(upper, "HTTP_PROXY=") ||
			strings.HasPrefix(upper, "HTTPS_PROXY=") ||
			strings.HasPrefix(upper, "ALL_PROXY=")) {
			continue
		}
		out = append(out, kv)
	}
	if p == "" {
		return out
	}
	out = append(out,
		"PRISM_T_PROXY_URL="+p,
		"HTTP_PROXY="+p,
		"HTTPS_PROXY="+p,
		"ALL_PROXY="+p,
		"http_proxy="+p,
		"https_proxy="+p,
		"all_proxy="+p,
	)
	return out
}
