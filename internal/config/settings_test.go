package config

import (
	"os"
	"path/filepath"
	"testing"
)

func TestSaveAndLoadSettingsFileRoundTrip(t *testing.T) {
	path := filepath.Join(t.TempDir(), "settings.json")

	// Missing file returns exists=false without error
	if _, exists, err := LoadSettingsFile(path); err != nil || exists {
		t.Fatalf("expected missing file without error, got exists=%v err=%v", exists, err)
	}

	// Default omits settings.json unless explicitly saved, preserving ErrNoTranslationBackend invariant
	defCfg := Default()
	if defCfg.LLMBaseURL != "" && os.Getenv("PRISM_T_LLM_BASE_URL") == "" {
		t.Fatalf("expected empty default LLMBaseURL when env unset, got %q", defCfg.LLMBaseURL)
	}

	in := RuntimeSettings{
		Device:             "cuda",
		MaxConcurrency:     2,
		LLMMaxConcurrency:  12,
		TargetLang:         "en",
		LLMBaseURL:         "https://example.invalid/v1/",
		LLMAPIKey:          "sk-test-secret-1234",
		LLMModel:           "vision-fast",
		LLMReasoningEffort: "omit",
		LLMTimeoutSeconds:  120,
		LLMVision:          true,
		LLMSourcePrepass:   true,
		LLMVisionAudit:     false,
		PreserveArtText:    true,
		LLMBatchSize:       16,
	}
	if err := SaveSettingsFile(path, in); err != nil {
		t.Fatalf("save settings: %v", err)
	}

	loaded, exists, err := LoadSettingsFile(path)
	if err != nil || !exists {
		t.Fatalf("load settings: exists=%v err=%v", exists, err)
	}
	if err := ApplyRuntimeSettings(&defCfg, loaded); err != nil {
		t.Fatalf("apply settings: %v", err)
	}
	if defCfg.Device != "cuda" || defCfg.MaxConcurrency != 2 || defCfg.LLMMaxConcurrency != 12 || defCfg.TargetLang != "en" || !defCfg.PreserveArtText {
		t.Fatalf("unexpected basic runtime fields: %+v", defCfg)
	}
	roundTripped := SettingsFromConfig(defCfg)
	if roundTripped.LLMMaxConcurrency != 12 || !roundTripped.PreserveArtText {
		t.Fatalf("SettingsFromConfig dropped fields: %+v", roundTripped)
	}
	if defCfg.LLMBaseURL != "https://example.invalid/v1" || defCfg.LLMAPIKey != "sk-test-secret-1234" {
		t.Fatalf("unexpected LLM credentials: url=%q key=%q", defCfg.LLMBaseURL, defCfg.LLMAPIKey)
	}
	// "omit" must survive round-trip as empty ReasoningEffort instead of reverting to "none"
	if defCfg.LLMReasoningEffort != "" {
		t.Fatalf("expected empty ReasoningEffort from omit, got %q", defCfg.LLMReasoningEffort)
	}
	if FormatReasoningEffortSetting(defCfg.LLMReasoningEffort) != "omit" {
		t.Fatalf("expected omit formatting for empty reasoning effort")
	}

	// Test "none" survives round-trip as "none"
	loaded.LLMReasoningEffort = "none"
	if err := SaveSettingsFile(path, loaded); err != nil {
		t.Fatal(err)
	}
	loaded2, _, err := LoadSettingsFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if err := ApplyRuntimeSettings(&defCfg, loaded2); err != nil {
		t.Fatal(err)
	}
	if defCfg.LLMReasoningEffort != "none" {
		t.Fatalf("expected ReasoningEffort=none, got %q", defCfg.LLMReasoningEffort)
	}
}

func TestDiscoverAndResolvePiModelPresets(t *testing.T) {
	path := filepath.Join(t.TempDir(), "models.json")
	payload := `{
  "providers": {
    "demo": {
      "baseUrl": "https://api.example.test/v1/",
      "apiKey": "DEMO_TEST_API_KEY",
      "models": [
        {"id": "text-only", "name": "Text Only", "input": ["text"]},
        {"id": "vl-fast", "name": "VL Fast", "input": ["text", "image"]}
      ]
    }
  }
}`
	if err := os.WriteFile(path, []byte(payload), 0o600); err != nil {
		t.Fatal(err)
	}
	t.Setenv("DEMO_TEST_API_KEY", "resolved-env-secret-9999")

	presets := discoverLocalModelPresetsFromPath(path)
	if len(presets) != 2 {
		t.Fatalf("expected 2 presets, got %+v", presets)
	}
	if presets[0].ModelID != "text-only" || presets[0].SupportsVision {
		t.Fatalf("unexpected first preset: %+v", presets[0])
	}
	if presets[1].ModelID != "vl-fast" || !presets[1].SupportsVision || !presets[1].HasAPIKey {
		t.Fatalf("unexpected second preset: %+v", presets[1])
	}

	url, key, model, vision, err := resolveLocalPresetCredentialsFromPath(path, "demo", "vl-fast")
	if err != nil {
		t.Fatal(err)
	}
	if url != "https://api.example.test/v1" || key != "resolved-env-secret-9999" || model != "vl-fast" || !vision {
		t.Fatalf("unexpected resolved credentials: url=%q key=%q model=%q vision=%v", url, key, model, vision)
	}
	if MaskSecret(key) != "****9999" || MaskSecret("") != "" || MaskSecret("abc") != "****" {
		t.Fatalf("unexpected MaskSecret output")
	}
}

func TestLLMMaxConcurrencyValidationAndLegacySettingsUpgrade(t *testing.T) {
	// 1. Legacy settings.json without llm_max_concurrency or preserve_art_text defaults cleanly to 8 / false
	path := filepath.Join(t.TempDir(), "legacy-settings.json")
	legacyJSON := `{
  "device": "auto",
  "max_concurrency": 3,
  "target_lang": "zh-CN",
  "llm_model": "gpt-4.1-mini",
  "llm_timeout_seconds": 180,
  "llm_batch_size": 24
}`
	if err := os.WriteFile(path, []byte(legacyJSON), 0o600); err != nil {
		t.Fatal(err)
	}
	loaded, exists, err := LoadSettingsFile(path)
	if err != nil || !exists {
		t.Fatalf("load legacy settings failed: exists=%v err=%v", exists, err)
	}
	if loaded.LLMMaxConcurrency != 8 {
		t.Fatalf("expected legacy upgrade LLMMaxConcurrency=8, got %d", loaded.LLMMaxConcurrency)
	}
	if loaded.PreserveArtText {
		t.Fatalf("expected legacy PreserveArtText=false, got true")
	}

	// An out-of-range edit must not partially update the running settings.
	cfg := Default()
	cfg.LLMMaxConcurrency = 0
	rs := SettingsFromConfig(cfg)
	if rs.LLMMaxConcurrency != 8 {
		t.Fatalf("expected SettingsFromConfig default 8, got %d", rs.LLMMaxConcurrency)
	}

	rs.LLMMaxConcurrency = 99
	rs.PreserveArtText = true
	if err := ApplyRuntimeSettings(&cfg, rs); err == nil || cfg.LLMMaxConcurrency != 0 || cfg.PreserveArtText {
		t.Fatal("invalid concurrency applied")
	}

	rs.LLMMaxConcurrency = 1
	rs.PreserveArtText = false
	if err := ApplyRuntimeSettings(&cfg, rs); err != nil {
		t.Fatal(err)
	}
	if cfg.LLMMaxConcurrency != 1 || cfg.PreserveArtText {
		t.Fatalf("expected LLMMaxConcurrency=1 and PreserveArtText=false, got %d / %v", cfg.LLMMaxConcurrency, cfg.PreserveArtText)
	}

	// 3. Env var parsing in Default()
	t.Setenv("PRISM_LLM_MAX_CONCURRENCY", "11")
	if got := Default().LLMMaxConcurrency; got != 11 {
		t.Fatalf("expected PRISM_LLM_MAX_CONCURRENCY=11, got %d", got)
	}
	t.Setenv("PRISM_T_LLM_MAX_CONCURRENCY", "6")
	if got := Default().LLMMaxConcurrency; got != 6 {
		t.Fatalf("expected PRISM_T_LLM_MAX_CONCURRENCY=6 to take precedence, got %d", got)
	}
}

func TestCLIEndpointOverrideUsesOnlyAMatchingCredential(t *testing.T) {
	t.Setenv("PRISM_T_LLM_BASE_URL", "https://env.example/v1")
	t.Setenv("PRISM_T_LLM_API_KEY", "environment-key")
	cfg := Config{LLMBaseURL: "https://saved.example/v1", LLMAPIKey: "saved-key"}
	if err := cfg.SetLLMEndpoint("https://SAVED.example/v1/"); err != nil || cfg.LLMAPIKey != "saved-key" {
		t.Fatal("same normalized endpoint lost its saved key")
	}
	if err := cfg.SetLLMEndpoint("https://new.example/v1"); err != nil || cfg.LLMAPIKey != "" {
		t.Fatal("unrelated endpoint reused a credential")
	}
	if err := cfg.SetLLMEndpoint("https://env.example/v1"); err != nil || cfg.LLMAPIKey != "environment-key" {
		t.Fatal("the explicitly configured environment endpoint did not receive its own key")
	}
}

func TestTranslationStyleContextAndCacheSettings(t *testing.T) {
	t.Setenv("PRISM_T_TRANSLATION_STYLE", "literary")
	t.Setenv("PRISM_T_TRANSLATION_CONTEXT", "Medieval fantasy")
	t.Setenv("PRISM_T_TRANSLATION_CACHE_SIZE", "256")

	cfg := Default()
	if cfg.TranslationStyle != "literary" || cfg.TranslationContext != "Medieval fantasy" || cfg.TranslationCacheSize != 256 {
		t.Fatalf("unexpected env-loaded translation settings: %+v", cfg)
	}

	rs := SettingsFromConfig(cfg)
	rs.TranslationStyle = "invalid-style"
	if err := ApplyRuntimeSettings(&cfg, rs); err == nil {
		t.Fatal("expected error for invalid translation_style")
	}

	rs = SettingsFromConfig(cfg)
	rs.TranslationCacheSize = 20000
	if err := ApplyRuntimeSettings(&cfg, rs); err == nil {
		t.Fatal("expected error for out-of-range translation_cache_size")
	}

	rs = SettingsFromConfig(cfg)
	rs.TranslationStyle = "concise"
	rs.TranslationContext = "Fast-paced action"
	rs.TranslationCacheSize = 1024
	if err := ApplyRuntimeSettings(&cfg, rs); err != nil {
		t.Fatalf("ApplyRuntimeSettings failed: %v", err)
	}
	if cfg.TranslationStyle != "concise" || cfg.TranslationContext != "Fast-paced action" || cfg.TranslationCacheSize != 1024 {
		t.Fatalf("applied settings mismatch: %+v", cfg)
	}
}

