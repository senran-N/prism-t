package server

import (
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"prism-t/internal/config"
)

func TestModelDiscoveryUsesOnlyDraftEndpointCredentials(t *testing.T) {
	provider := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method != "GET" || r.Header.Get("X-Prism-Token") != "" {
			t.Error("invalid upstream request")
		}
		auth := r.Header.Get("Authorization")
		switch r.URL.Path {
		case "/v1/models":
			if auth != "Bearer saved-secret" && auth != "" {
				t.Errorf("unexpected key")
			}
			if auth == "" {
				io.WriteString(w, `{"data":[]}`)
				return
			}
			io.WriteString(w, `{"data":[{"id":"z"},{"id":"a"},{"id":"a"},{"id":" "}]}`)
		case "/other/models":
			if auth != "" {
				t.Error("saved key crossed endpoints")
			}
			io.WriteString(w, `{"data":[{"id":"other"}]}`)
		case "/custom/models":
			if auth != "Bearer draft-secret" {
				t.Error("draft key missing")
			}
			io.WriteString(w, `{"data":[{"id":"custom"}]}`)
		case "/redirect/models":
			http.Redirect(w, r, "/other/models", 302)
		case "/invalid/models":
			io.WriteString(w, `{"error":"saved-secret"}`)
		case "/missing/models":
			http.Error(w, "missing", 404)
		case "/denied/models":
			http.Error(w, "draft-secret", 401)
		default:
			t.Errorf("unexpected path %q", r.URL.Path)
		}
	}))
	defer provider.Close()
	cfg := config.Default()
	cfg.AdminToken, cfg.ProxyURL, cfg.LLMBaseURL, cfg.LLMModel, cfg.LLMAPIKey = "admin", "", provider.URL+"/v1", "", "saved-secret"
	s := &Server{cfg: cfg}
	handler := s.Handler()
	for _, tc := range []struct {
		token, body string
		code        int
		want        string
	}{
		{"", `{}`, 401, ""},
		{"admin", `{}`, 200, `["a","z"]`},
		{"admin", `{"llm_model":"","clear_api_key":true}`, 200, `[]`},
		{"admin", `{"llm_base_url":"%s/other/"}`, 200, `["other"]`},
		{"admin", `{"llm_base_url":"%s/custom/chat/completions","llm_api_key":"draft-secret"}`, 200, `["custom"]`},
		{"admin", `{"llm_base_url":"%s/redirect"}`, 502, "302"},
		{"admin", `{"llm_base_url":"%s/invalid"}`, 502, ""},
		{"admin", `{"llm_base_url":"%s/denied"}`, 502, "model_list_forbidden"},
		{"admin", `{"llm_base_url":"%s/missing"}`, 502, "model_list_unsupported"},
		{"admin", `{"llm_base_url":""}`, 400, ""},
		{"admin", `{"llm_base_url":"file:///tmp"}`, 400, ""},
	} {
		body := tc.body
		if strings.Contains(body, "%s") {
			body = fmt.Sprintf(body, provider.URL)
		}
		req := httptest.NewRequest("POST", "/api/v1/settings/models", strings.NewReader(body))
		req.Header.Set("X-Prism-Token", tc.token)
		w := httptest.NewRecorder()
		handler.ServeHTTP(w, req)
		if w.Code != tc.code || !strings.Contains(w.Body.String(), tc.want) || strings.Contains(w.Body.String(), "secret") {
			t.Errorf("%d: %s; want %d %s", w.Code, w.Body.String(), tc.code, tc.want)
		}
	}
	if got := s.currentConfig(); got.LLMModel != "" || got.LLMAPIKey != cfg.LLMAPIKey || got.LLMBaseURL != cfg.LLMBaseURL {
		t.Fatal("discovery mutated settings")
	}
}
