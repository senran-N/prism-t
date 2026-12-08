package server

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"sync"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
)

func TestPartialSettingsPreserveValuesAndBindKeysToEndpoints(t *testing.T) {
	op := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		_, _ = w.Write([]byte(`{"status":"ok"}`))
	}))
	defer op.Close()
	t.Setenv("PRISM_T_DATA_DIR", t.TempDir())
	t.Setenv("PRISM_T_PROXY_URL", "http://localhost:8712")
	t.Setenv("PRISM_T_LLM_BASE_URL", "https://old.example/v1")
	t.Setenv("PRISM_T_LLM_API_KEY", "old-credential")
	t.Setenv("PRISM_T_LLM_VISION", "true")
	t.Setenv("PRISM_T_PRESERVE_ART_TEXT", "true")
	cfg := config.Default()
	cfg.EngineURL, cfg.AdminToken = op.URL, "unit-test"
	client := engine.NewClient(op.URL)
	comp := narrative.NewCompiler(cfg)
	srv := New(cfg, nil, client, engine.NewOrchestrator(cfg, nil, client, comp), comp)
	h := srv.Handler()
	send := func(method, body string, want int) {
		t.Helper()
		req := httptest.NewRequest(method, "/api/v1/settings", strings.NewReader(body))
		req.Header.Set("X-Prism-Token", cfg.AdminToken)
		w := httptest.NewRecorder()
		h.ServeHTTP(w, req)
		if w.Code != want || bytes.Contains(w.Body.Bytes(), []byte(cfg.LLMAPIKey)) {
			t.Errorf("settings status %d, want %d; must never include the key", w.Code, want)
		}
	}
	send("POST", `{"target_lang":"ja"}`, 200)
	raw, err := os.ReadFile(config.SettingsPath(cfg.DataDir))
	if err != nil || bytes.Contains(raw, []byte(cfg.LLMAPIKey)) {
		t.Fatal("language update must not write the inherited environment credential to disk")
	}
	saved, ok, err := config.LoadSettingsFile(config.SettingsPath(cfg.DataDir))
	if err != nil || !ok || saved.TargetLang != "ja" || saved.LLMAPIKey != cfg.LLMAPIKey ||
		saved.LLMBaseURL != cfg.LLMBaseURL || saved.ProxyURL != cfg.ProxyURL || !saved.LLMVision || !saved.PreserveArtText {
		t.Error("changing target language lost unrelated persisted settings")
	}
	for _, bad := range []string{`{"llm_batch_size":129}`, `{"llm_base_url":"file:///bad"}`, `{"llm_api_kye":"typo"}`, `null`, `{}{}`} {
		send("POST", bad, 400)
	}
	send("POST", `{"llm_base_url":"https://new.example/v1","llm_vision":false}`, 200)
	if next := srv.currentConfig(); next.LLMAPIKey != "" || next.LLMVision || !next.PreserveArtText {
		t.Error("new endpoint inherited an old credential or explicit false was lost")
	}
	afterRestart, err := config.LoadRuntimeConfig()
	if err != nil || afterRestart.LLMAPIKey != "" || afterRestart.LLMBaseURL != "https://new.example/v1" ||
		afterRestart.TargetLang != "ja" || afterRestart.LLMVision || !afterRestart.PreserveArtText {
		t.Error("settings or credential binding changed after restart")
	}
	var wg sync.WaitGroup
	for _, body := range []string{`{"target_lang":"fr"}`, `{"llm_batch_size":19}`} {
		wg.Add(1)
		go func() { defer wg.Done(); send("PATCH", body, 200) }()
	}
	wg.Wait()
	saved, _, err = config.LoadSettingsFile(config.SettingsPath(cfg.DataDir))
	if err != nil || saved.TargetLang != "fr" || saved.LLMBatchSize != 19 || saved.LLMAPIKey != "" {
		t.Error("concurrent partial edits diverged from the settings on disk")
	}
	w := httptest.NewRecorder()
	req := httptest.NewRequest("GET", "/api/v1/settings", nil)
	req.Header.Set("X-Prism-Token", cfg.AdminToken)
	h.ServeHTTP(w, req)
	var out struct {
		Settings config.RuntimeSettings
		HasKey   bool `json:"llm_api_key_set"`
	}
	if err := json.Unmarshal(w.Body.Bytes(), &out); err != nil || out.HasKey || out.Settings != saved {
		t.Error("settings read back through HTTP differ from persisted configuration")
	}
}
