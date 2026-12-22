package narrative

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prism-t/internal/config"
)

func writeSSEJSON(w http.ResponseWriter, chunks ...string) {
	w.Header().Set("Content-Type", "text/event-stream")
	w.WriteHeader(http.StatusOK)
	for _, chunk := range chunks {
		payload, _ := json.Marshal(map[string]any{
			"choices": []map[string]any{
				{"index": 0, "delta": map[string]string{"content": chunk}},
			},
		})
		_, _ = fmt.Fprintf(w, "data: %s\n\n", payload)
	}
	stop := "stop"
	endPayload, _ := json.Marshal(map[string]any{
		"choices": []map[string]any{
			{"index": 0, "delta": map[string]string{}, "finish_reason": &stop},
		},
	})
	_, _ = fmt.Fprintf(w, "data: %s\n\ndata: [DONE]\n\n", endPayload)
}

func TestParseRetryAfterHeader(t *testing.T) {
	now := time.Now()
	if d, ok := parseRetryAfterHeader("2", now); !ok || d != 2*time.Second {
		t.Fatalf("expected 2s, got %v (ok=%v)", d, ok)
	}
	// Clamped to 30s max
	if d, ok := parseRetryAfterHeader("120", now); !ok || d != 30*time.Second {
		t.Fatalf("expected clamped 30s, got %v (ok=%v)", d, ok)
	}
	future := now.Add(3 * time.Second).UTC().Format(http.TimeFormat)
	if d, ok := parseRetryAfterHeader(future, now); !ok || d <= 0 || d > 5*time.Second {
		t.Fatalf("expected positive RFC1123 duration <=5s, got %v (ok=%v)", d, ok)
	}
	if _, ok := parseRetryAfterHeader("not-a-date", now); ok {
		t.Fatal("expected invalid Retry-After to return ok=false")
	}
	if _, ok := parseRetryAfterHeader("", now); ok {
		t.Fatal("expected empty Retry-After to return ok=false")
	}
}

func TestOpenAIBackendTransientRetryAndStreamDelta(t *testing.T) {
	var attempts atomic.Int32
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n := attempts.Add(1)
		if n == 1 {
			w.Header().Set("Retry-After", "0")
			w.WriteHeader(http.StatusTooManyRequests)
			_, _ = w.Write([]byte(`{"error":{"message":"rate limited"}}`))
			return
		}
		if n == 2 {
			w.WriteHeader(http.StatusServiceUnavailable)
			_, _ = w.Write([]byte(`{"error":{"message":"overloaded"}}`))
			return
		}
		writeSSEJSON(w, `{"ok":`, `true}`)
	}))
	defer srv.Close()

	cfg := config.Default()
	cfg.LLMBaseURL = srv.URL
	cfg.LLMModel = "test-model"
	cfg.LLMReasoningEffort = ""
	b := NewOpenAICompatibleBackend(cfg)
	b.retryBaseDelay = 2 * time.Millisecond

	var mu sync.Mutex
	var deltas []string
	ctx := WithStreamDeltaCallback(context.Background(), func(d string) {
		mu.Lock()
		deltas = append(deltas, d)
		mu.Unlock()
	})

	comp, streamErr, _, _, err := b.executeChatCompletionStream(ctx, "sys", "hi", map[string]any{"type": "json_object"})
	if err != nil || streamErr != nil {
		t.Fatalf("expected success after transient retries, got err=%v streamErr=%v", err, streamErr)
	}
	if attempts.Load() != 3 {
		t.Fatalf("expected 3 attempts, got %d", attempts.Load())
	}
	if comp.Content != `{"ok":true}` {
		t.Fatalf("unexpected content: %q", comp.Content)
	}
	mu.Lock()
	gotDeltas := strings.Join(deltas, "|")
	mu.Unlock()
	if gotDeltas != `{"ok":|true}` {
		t.Fatalf("expected streamed deltas, got %q", gotDeltas)
	}
}

func TestOpenAIBackendJSONSchemaFallbackAndCaching(t *testing.T) {
	var schemaAttempts atomic.Int32
	var jsonObjectAttempts atomic.Int32
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var body struct {
			ResponseFormat map[string]any `json:"response_format"`
		}
		if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		if body.ResponseFormat["type"] == "json_schema" {
			schemaAttempts.Add(1)
			w.WriteHeader(http.StatusBadRequest)
			_, _ = w.Write([]byte(`{"error":{"message":"response_format type json_schema is not supported by this model"}}`))
			return
		}
		jsonObjectAttempts.Add(1)
		writeSSEJSON(w, `{"ok":true}`)
	}))
	defer srv.Close()

	cfg := config.Default()
	cfg.LLMBaseURL = srv.URL
	cfg.LLMModel = "legacy-model"
	cfg.LLMReasoningEffort = ""
	b := NewOpenAICompatibleBackend(cfg)
	b.retryBaseDelay = 2 * time.Millisecond

	schemaFmt := map[string]any{
		"type": "json_schema",
		"json_schema": map[string]any{
			"name":   "probe",
			"strict": true,
			"schema": map[string]any{"type": "object"},
		},
	}

	// First call: tries json_schema -> 400 -> automatically falls back to json_object.
	comp, streamErr, _, _, err := b.executeChatCompletionStream(context.Background(), "sys", "hi", schemaFmt)
	if err != nil || streamErr != nil || comp.Content != `{"ok":true}` {
		t.Fatalf("first call fallback failed: err=%v streamErr=%v content=%q", err, streamErr, comp.Content)
	}
	if !b.jsonSchemaUnsupported.Load() {
		t.Fatal("expected backend to remember jsonSchemaUnsupported=true")
	}

	// Second call: should immediately use json_object without hitting json_schema again.
	comp2, streamErr2, _, _, err2 := b.executeChatCompletionStream(context.Background(), "sys", "hi again", schemaFmt)
	if err2 != nil || streamErr2 != nil || comp2.Content != `{"ok":true}` {
		t.Fatalf("second call failed: err=%v streamErr=%v content=%q", err2, streamErr2, comp2.Content)
	}
	if schemaAttempts.Load() != 1 {
		t.Fatalf("expected json_schema to only be attempted once, got %d", schemaAttempts.Load())
	}
	if jsonObjectAttempts.Load() != 2 {
		t.Fatalf("expected 2 json_object calls, got %d", jsonObjectAttempts.Load())
	}
}

func TestOpenAIBackendImmediateCancellationDuringBackoff(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Retry-After", "10")
		w.WriteHeader(http.StatusTooManyRequests)
		_, _ = w.Write([]byte(`{"error":{"message":"slow down"}}`))
	}))
	defer srv.Close()

	cfg := config.Default()
	cfg.LLMBaseURL = srv.URL
	cfg.LLMModel = "test-model"
	cfg.LLMReasoningEffort = ""
	b := NewOpenAICompatibleBackend(cfg)

	ctx, cancel := context.WithTimeout(context.Background(), 40*time.Millisecond)
	defer cancel()

	started := time.Now()
	_, _, _, _, err := b.executeChatCompletionStream(ctx, "sys", "hi", map[string]any{"type": "json_object"})
	elapsed := time.Since(started)
	if !errors.Is(err, context.DeadlineExceeded) && !errors.Is(err, context.Canceled) {
		t.Fatalf("expected context cancellation error, got %v", err)
	}
	if elapsed > time.Second {
		t.Fatalf("cancellation did not abort retry backoff promptly: took %s", elapsed)
	}
}
