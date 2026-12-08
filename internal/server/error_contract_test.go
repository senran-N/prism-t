package server

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
)

func TestHTTPErrorContract(t *testing.T) {
	cfg := config.Config{AdminToken: "test-token"}
	h := New(cfg, nil, nil, nil, narrative.NewCompiler(cfg)).Handler()
	for _, tc := range []struct {
		method, path, token, code string
		status                    int
	}{
		{"GET", "/missing", "", "not_found", 404},
		{"POST", "/api/v1/works", "", "method_not_allowed", 405},
		{"GET", "/api/v1/settings", "", "unauthorized", 401},
		{"POST", "/api/v1/pages/1/translate-box", cfg.AdminToken, "no_translation_backend", 422},
		{"POST", "/api/v1/pages/x/review", cfg.AdminToken, "invalid_request", 400},
	} {
		r := httptest.NewRequest(tc.method, tc.path, nil)
		r.Header.Set("X-Prism-Token", tc.token)
		w := httptest.NewRecorder()
		h.ServeHTTP(w, r)
		var body map[string]string
		err := json.Unmarshal(w.Body.Bytes(), &body)
		if w.Code != tc.status || err != nil || body["code"] != tc.code || body["error"] == "" || !strings.Contains(w.Header().Get("Content-Type"), "application/json") {
			t.Errorf("%s %s: status=%d body=%s", tc.method, tc.path, w.Code, w.Body.String())
		}
		if tc.status == 405 && !strings.Contains(w.Header().Get("Allow"), "GET") {
			t.Error("missing Allow header")
		}
	}
}

func TestOperatorErrorSurvivesControlPlane(t *testing.T) {
	operator := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(422)
		fmt.Fprint(w, `{"error":"dom.width: field required","code":"invalid_request"}`)
	}))
	client := engine.NewClient(operator.URL)
	check := func(wantStatus int, wantCode string) {
		t.Helper()
		_, err := client.CheckSeam(context.Background(), nil, nil)
		if err == nil {
			t.Fatal("expected engine failure")
		}
		w := httptest.NewRecorder()
		writeFailure(w, 500, fmt.Errorf("check seam: %w", err))
		var response map[string]string
		if err := json.Unmarshal(w.Body.Bytes(), &response); err != nil {
			t.Fatal(err)
		}
		if w.Code != wantStatus || response["code"] != wantCode || response["error"] == "" {
			t.Fatalf("got %d %v", w.Code, response)
		}
	}
	check(422, "invalid_request")
	operator.Close()
	check(503, "engine_unavailable")
}

func TestFailedLLMProbeDoesNotEchoProviderBody(t *testing.T) {
	const secret = "example-private-key"
	endpoint := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.Error(w, "invalid key "+secret, http.StatusUnauthorized)
	}))
	defer endpoint.Close()
	cfg := config.Default()
	cfg.AdminToken = "test"
	cfg.LLMBaseURL, cfg.LLMModel, cfg.LLMAPIKey = endpoint.URL, "test-model", secret
	h := New(cfg, nil, nil, nil, narrative.NewCompiler(cfg)).Handler()
	req := httptest.NewRequest("POST", "/api/v1/settings/test-llm", strings.NewReader("{}"))
	req.Header.Set("X-Prism-Token", cfg.AdminToken)
	w := httptest.NewRecorder()
	h.ServeHTTP(w, req)
	var result map[string]any
	if err := json.Unmarshal(w.Body.Bytes(), &result); err != nil {
		t.Fatal(err)
	}
	if w.Code != 502 || result["code"] != "upstream_error" || result["ok"] != false || result["latency_ms"] == nil ||
		!strings.Contains(w.Body.String(), "401") || strings.Contains(w.Body.String(), secret) {
		t.Fatalf("unexpected probe response %d: %s", w.Code, w.Body.String())
	}
}
