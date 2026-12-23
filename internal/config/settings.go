package config

import (
	"bytes"
	"encoding/json"
	"fmt"
	"net/url"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"prism-t/internal/apperr"
)

// RuntimeSettings holds mutable server/engine/LLM configuration persisted under DataDir/settings.json.
type RuntimeSettings struct {
	Device             string `json:"device"`
	MaxConcurrency     int    `json:"max_concurrency"`
	LLMMaxConcurrency  int    `json:"llm_max_concurrency"`
	TargetLang         string `json:"target_lang"`
	ProxyURL           string `json:"proxy_url"`
	LLMBaseURL         string `json:"llm_base_url"`
	LLMAPIKey          string `json:"llm_api_key,omitempty"`
	LLMModel           string `json:"llm_model"`
	LLMReasoningEffort string `json:"llm_reasoning_effort"`
	LLMTimeoutSeconds  int    `json:"llm_timeout_seconds"`
	LLMVision          bool   `json:"llm_vision"`
	LLMSourcePrepass   bool   `json:"llm_source_prepass"`
	LLMVisionAudit     bool   `json:"llm_vision_audit"`
	PreserveArtText      bool   `json:"preserve_art_text"`
	LLMBatchSize         int    `json:"llm_batch_size"`
	TranslationStyle     string `json:"translation_style"`
	TranslationContext   string `json:"translation_context"`
	TranslationCacheSize int    `json:"translation_cache_size"`
}

// ModelPreset describes a locally discovered OpenAI-compatible model endpoint without exposing secrets.
type ModelPreset struct {
	Provider       string `json:"provider"`
	ModelID        string `json:"model_id"`
	DisplayName    string `json:"display_name"`
	BaseURL        string `json:"base_url"`
	SupportsVision bool   `json:"supports_vision"`
	HasAPIKey      bool   `json:"has_api_key"`
}

type piModelsFile struct {
	Providers map[string]struct {
		BaseURL string `json:"baseUrl"`
		APIKey  string `json:"apiKey"`
		Models  []struct {
			ID    string   `json:"id"`
			Name  string   `json:"name"`
			Input []string `json:"input"`
		} `json:"models"`
	} `json:"providers"`
}

type piModelEntry struct {
	preset ModelPreset
	rawKey string
}

// SettingsPath returns the persistent JSON path for Web Studio runtime settings.
func SettingsPath(dataDir string) string {
	dir := strings.TrimSpace(dataDir)
	if dir == "" {
		dir = "data"
	}
	return filepath.Join(dir, "settings.json")
}

// FormatReasoningEffortSetting converts internal Config.LLMReasoningEffort into UI/storage notation.
func FormatReasoningEffortSetting(v string) string {
	norm := NormalizeReasoningEffort(v)
	if norm == "" {
		return "omit"
	}
	return norm
}

// SettingsFromConfig extracts RuntimeSettings from a Config value.
func SettingsFromConfig(cfg Config) RuntimeSettings {
	timeoutSec := int(cfg.LLMRequestTimeout.Seconds())
	if timeoutSec <= 0 {
		timeoutSec = 300
	}
	batchSize := cfg.LLMBatchSize
	if batchSize <= 0 {
		batchSize = 32
	}
	maxConc := cfg.MaxConcurrency
	if maxConc <= 0 {
		maxConc = 1
	}
	llmMaxConc := cfg.LLMMaxConcurrency
	if llmMaxConc <= 0 {
		llmMaxConc = 8
	}
	targetLang := strings.TrimSpace(cfg.TargetLang)
	if targetLang == "" {
		targetLang = "zh-CN"
	}
	dev := strings.TrimSpace(cfg.Device)
	if dev == "" {
		dev = "auto"
	}
	style, err := ValidateTranslationStyle(cfg.TranslationStyle)
	if err != nil {
		style = "natural"
	}
	cacheSize := cfg.TranslationCacheSize
	if cacheSize < 0 {
		cacheSize = 512
	}
	return RuntimeSettings{
		Device:               dev,
		MaxConcurrency:       maxConc,
		LLMMaxConcurrency:    llmMaxConc,
		TargetLang:           targetLang,
		ProxyURL:             strings.TrimSpace(cfg.ProxyURL),
		LLMBaseURL:           strings.TrimRight(strings.TrimSpace(cfg.LLMBaseURL), "/"),
		LLMAPIKey:            strings.TrimSpace(cfg.LLMAPIKey),
		LLMModel:             strings.TrimSpace(cfg.LLMModel),
		LLMReasoningEffort:   FormatReasoningEffortSetting(cfg.LLMReasoningEffort),
		LLMTimeoutSeconds:    timeoutSec,
		LLMVision:            cfg.LLMVision,
		LLMSourcePrepass:     cfg.LLMSourcePrepass,
		LLMVisionAudit:       cfg.LLMVisionAudit,
		PreserveArtText:      cfg.PreserveArtText,
		LLMBatchSize:         batchSize,
		TranslationStyle:     style,
		TranslationContext:   strings.TrimSpace(cfg.TranslationContext),
		TranslationCacheSize: cacheSize,
	}
}

// ApplyRuntimeSettings validates and copies RuntimeSettings onto cfg.
func ApplyRuntimeSettings(cfg *Config, rs RuntimeSettings) error {
	dev, err := ValidateDevice(rs.Device)
	if err != nil {
		return err
	}
	proxyURL, err := ValidateProxyURL(rs.ProxyURL)
	if err != nil {
		return err
	}
	baseURL, err := NormalizeLLMBaseURL(rs.LLMBaseURL)
	if err != nil {
		return err
	}
	style, err := ValidateTranslationStyle(rs.TranslationStyle)
	if err != nil {
		return err
	}
	if len([]rune(strings.TrimSpace(rs.TranslationContext))) > 2000 {
		return fmt.Errorf("translation_context must be at most 2000 characters")
	}
	for _, limit := range []struct {
		field            string
		value, low, high int
	}{
		{"max_concurrency", rs.MaxConcurrency, 1, 8},
		{"llm_max_concurrency", rs.LLMMaxConcurrency, 1, 16},
		{"llm_timeout_seconds", rs.LLMTimeoutSeconds, 15, 1800},
		{"llm_batch_size", rs.LLMBatchSize, 1, 64},
		{"translation_cache_size", rs.TranslationCacheSize, 0, 10000},
	} {
		if limit.value < limit.low || limit.value > limit.high {
			return fmt.Errorf("%s must be between %d and %d", limit.field, limit.low, limit.high)
		}
	}
	if strings.TrimSpace(rs.TargetLang) == "" {
		return fmt.Errorf("target_lang cannot be empty")
	}
	if baseURL != "" && strings.TrimSpace(rs.LLMModel) == "" {
		return fmt.Errorf("llm_model cannot be empty for a configured endpoint")
	}
	cfg.Device = dev
	cfg.MaxConcurrency = rs.MaxConcurrency
	cfg.LLMMaxConcurrency = rs.LLMMaxConcurrency
	cfg.TargetLang = strings.TrimSpace(rs.TargetLang)
	cfg.ProxyURL = proxyURL
	cfg.LLMBaseURL = baseURL
	cfg.LLMAPIKey = strings.TrimSpace(rs.LLMAPIKey)
	cfg.LLMModel = strings.TrimSpace(rs.LLMModel)
	cfg.LLMReasoningEffort = NormalizeReasoningEffort(rs.LLMReasoningEffort)
	cfg.LLMRequestTimeout = time.Duration(rs.LLMTimeoutSeconds) * time.Second
	cfg.LLMVision = rs.LLMVision
	cfg.LLMSourcePrepass = rs.LLMSourcePrepass
	cfg.LLMVisionAudit = rs.LLMVisionAudit
	cfg.PreserveArtText = rs.PreserveArtText
	cfg.LLMBatchSize = rs.LLMBatchSize
	cfg.TranslationStyle = style
	cfg.TranslationContext = strings.TrimSpace(rs.TranslationContext)
	cfg.TranslationCacheSize = rs.TranslationCacheSize
	return nil
}

func NormalizeLLMBaseURL(raw string) (string, error) {
	raw = strings.TrimSpace(raw)
	if raw == "" {
		return "", nil
	}
	u, err := url.Parse(raw)
	if err != nil || (u.Scheme != "http" && u.Scheme != "https") || u.Hostname() == "" ||
		u.User != nil || u.RawQuery != "" || u.ForceQuery || u.Fragment != "" {
		return "", fmt.Errorf("llm_base_url must be an absolute HTTP(S) URL without credentials, query or fragment")
	}
	u.Host = strings.ToLower(u.Host)
	return strings.TrimRight(u.String(), "/"), nil
}

// SetLLMEndpoint applies an explicit CLI override without reusing another endpoint's saved key.
func (cfg *Config) SetLLMEndpoint(raw string) error {
	endpoint, err := NormalizeLLMBaseURL(raw)
	if err != nil {
		return err
	}
	if endpoint != cfg.LLMBaseURL {
		cfg.LLMAPIKey = ""
		envEndpoint, err := NormalizeLLMBaseURL(os.Getenv("PRISM_T_LLM_BASE_URL"))
		if err == nil && (envEndpoint == endpoint || (envEndpoint == "" && cfg.LLMBaseURL == "")) {
			cfg.LLMAPIKey = strings.TrimSpace(os.Getenv("PRISM_T_LLM_API_KEY"))
		}
	}
	cfg.LLMBaseURL = endpoint
	return nil
}

// LoadSettingsFile reads RuntimeSettings from disk. When the file is absent, exists=false and err=nil.
func LoadSettingsFile(path string) (RuntimeSettings, bool, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		if os.IsNotExist(err) {
			return RuntimeSettings{}, false, nil
		}
		return RuntimeSettings{}, false, err
	}
	if !bytes.HasPrefix(bytes.TrimSpace(raw), []byte("{")) {
		return RuntimeSettings{}, true, apperr.New(400, "invalid_settings", fmt.Sprintf("settings %s must contain a JSON object", path))
	}
	rs := SettingsFromConfig(Default())
	var fields struct {
		BaseURL *string `json:"llm_base_url"`
	}
	if err := json.Unmarshal(raw, &fields); err != nil {
		return RuntimeSettings{}, true, apperr.Wrap(400, "invalid_settings", fmt.Sprintf("parse settings %s: %v", path, err), err)
	}
	if fields.BaseURL != nil {
		// Earlier full snapshots omit an explicitly cleared API key.
		rs.LLMAPIKey = ""
	}
	if err := json.Unmarshal(raw, &rs); err != nil {
		return RuntimeSettings{}, true, apperr.Wrap(400, "invalid_settings", fmt.Sprintf("parse settings %s: %v", path, err), err)
	}
	return rs, true, nil
}

// LoadRuntimeConfig merges environment defaults and Studio settings before CLI flags.
func LoadRuntimeConfig() (Config, error) {
	cfg := Default()
	path := SettingsPath(cfg.DataDir)
	rs, found, err := LoadSettingsFile(path)
	if err != nil {
		return Config{}, err
	}
	if !found {
		rs = SettingsFromConfig(cfg)
	}
	if err := ApplyRuntimeSettings(&cfg, rs); err != nil {
		return Config{}, apperr.Wrap(400, "invalid_settings", "runtime settings: "+err.Error(), err)
	}
	return cfg, nil
}

// SaveSettingsFile atomically persists RuntimeSettings with 0600 file permissions.
func SaveSettingsFile(path string, rs RuntimeSettings) error {
	rs.LLMReasoningEffort = FormatReasoningEffortSetting(rs.LLMReasoningEffort)
	return writeSettingsFile(path, rs)
}

// SaveSettingsChanges preserves existing overrides. Values inherited from environment
// variables or process flags, including credentials, stay out of unrelated edits.
func SaveSettingsChanges(path string, before, after RuntimeSettings) error {
	if before == after {
		return nil
	}
	existing := make(map[string]json.RawMessage)
	raw, err := os.ReadFile(path)
	if err == nil {
		if err := json.Unmarshal(raw, &existing); err != nil || existing == nil {
			return fmt.Errorf("cannot update invalid settings file %s", path)
		}
	} else if !os.IsNotExist(err) {
		return err
	}
	fields := func(rs RuntimeSettings) map[string]json.RawMessage {
		// All fields in RuntimeSettings are JSON scalars.
		raw, _ := json.Marshal(rs)
		var values map[string]json.RawMessage
		_ = json.Unmarshal(raw, &values)
		return values
	}
	oldFields, newFields := fields(before), fields(after)
	for name, value := range newFields {
		if !bytes.Equal(oldFields[name], value) {
			existing[name] = value
		}
	}
	if before.LLMBaseURL != after.LLMBaseURL || before.LLMAPIKey != after.LLMAPIKey {
		existing["llm_base_url"] = newFields["llm_base_url"]
		if after.LLMAPIKey == "" {
			delete(existing, "llm_api_key")
		} else {
			existing["llm_api_key"] = newFields["llm_api_key"]
		}
	}
	return writeSettingsFile(path, existing)
}

func writeSettingsFile(path string, settings any) error {
	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return fmt.Errorf("create settings dir: %w", err)
	}
	data, err := json.MarshalIndent(settings, "", "  ")
	if err != nil {
		return err
	}
	data = append(data, '\n')
	tmp, err := os.CreateTemp(dir, ".settings-*.json.tmp")
	if err != nil {
		return err
	}
	tmpPath := tmp.Name()
	cleanup := func() {
		_ = tmp.Close()
		_ = os.Remove(tmpPath)
	}
	if err := tmp.Chmod(0o600); err != nil {
		cleanup()
		return err
	}
	if _, err := tmp.Write(data); err != nil {
		cleanup()
		return err
	}
	if err := tmp.Close(); err != nil {
		_ = os.Remove(tmpPath)
		return err
	}
	if err := os.Rename(tmpPath, path); err != nil {
		_ = os.Remove(tmpPath)
		return err
	}
	return nil
}

// MaskSecret obscures sensitive tokens/keys while confirming presence to the UI.
func MaskSecret(secret string) string {
	s := strings.TrimSpace(secret)
	if s == "" {
		return ""
	}
	if len(s) < 8 {
		return "****"
	}
	return "****" + s[len(s)-4:]
}

func piModelsPath() string {
	home, err := os.UserHomeDir()
	if err != nil || strings.TrimSpace(home) == "" {
		return ""
	}
	return filepath.Join(home, ".pi", "agent", "models.json")
}

// BuiltinModelPresets returns universal public OpenAI-compatible provider presets
// available out of the box without any local credential file.
func BuiltinModelPresets() []ModelPreset {
	return []ModelPreset{
		{
			Provider:       "openai",
			ModelID:        "gpt-4.1-mini",
			DisplayName:    "OpenAI (gpt-4.1-mini)",
			BaseURL:        "https://api.openai.com/v1",
			SupportsVision: true,
			HasAPIKey:      false,
		},
		{
			Provider:       "deepseek",
			ModelID:        "deepseek-chat",
			DisplayName:    "DeepSeek (deepseek-chat)",
			BaseURL:        "https://api.deepseek.com/v1",
			SupportsVision: false,
			HasAPIKey:      false,
		},
		{
			Provider:       "google-gemini",
			ModelID:        "gemini-2.5-flash",
			DisplayName:    "Google Gemini (gemini-2.5-flash)",
			BaseURL:        "https://generativelanguage.googleapis.com/v1beta/openai",
			SupportsVision: true,
			HasAPIKey:      false,
		},
		{
			Provider:       "openrouter",
			ModelID:        "google/gemini-2.5-flash",
			DisplayName:    "OpenRouter (google/gemini-2.5-flash)",
			BaseURL:        "https://openrouter.ai/api/v1",
			SupportsVision: true,
			HasAPIKey:      false,
		},
		{
			Provider:       "siliconflow",
			ModelID:        "Qwen/Qwen2.5-VL-72B-Instruct",
			DisplayName:    "SiliconFlow (Qwen2.5-VL-72B-Instruct)",
			BaseURL:        "https://api.siliconflow.cn/v1",
			SupportsVision: true,
			HasAPIKey:      false,
		},
		{
			Provider:       "ollama",
			ModelID:        "qwen2.5vl:7b",
			DisplayName:    "Ollama Local (qwen2.5vl:7b)",
			BaseURL:        "http://127.0.0.1:11434/v1",
			SupportsVision: true,
			HasAPIKey:      false,
		},
	}
}

func mergeModelPresets(localPresets, builtinPresets []ModelPreset) []ModelPreset {
	seen := make(map[string]struct{}, len(localPresets)+len(builtinPresets))
	out := make([]ModelPreset, 0, len(localPresets)+len(builtinPresets))
	add := func(p ModelPreset) {
		key := strings.ToLower(strings.TrimSpace(p.Provider)) + "\x00" + strings.ToLower(strings.TrimSpace(p.ModelID))
		if _, dup := seen[key]; dup {
			return
		}
		seen[key] = struct{}{}
		out = append(out, p)
	}
	for _, p := range localPresets {
		add(p)
	}
	for _, p := range builtinPresets {
		add(p)
	}
	return out
}

// DiscoverLocalModelPresets returns safe model presets parsed from ~/.pi/agent/models.json
// merged ahead of built-in universal public presets (deduped by provider+model_id).
func DiscoverLocalModelPresets() []ModelPreset {
	var local []ModelPreset
	if p := piModelsPath(); p != "" {
		local = discoverLocalModelPresetsFromPath(p)
	}
	return mergeModelPresets(local, BuiltinModelPresets())
}

// ResolveLocalPresetCredentials resolves endpoint URL, API key (checking env var names first),
// model ID, and vision capability for a preset discovered in ~/.pi/agent/models.json or built-in presets.
func ResolveLocalPresetCredentials(provider, modelID string) (string, string, string, bool, error) {
	if p := piModelsPath(); p != "" {
		if baseURL, key, model, vision, err := resolveLocalPresetCredentialsFromPath(p, provider, modelID); err == nil {
			return baseURL, key, model, vision, nil
		}
	}
	pNorm := strings.TrimSpace(provider)
	mNorm := strings.TrimSpace(modelID)
	for _, b := range BuiltinModelPresets() {
		if strings.EqualFold(b.Provider, pNorm) && strings.EqualFold(b.ModelID, mNorm) {
			return b.BaseURL, "", b.ModelID, b.SupportsVision, nil
		}
	}
	return "", "", "", false, fmt.Errorf("model preset %s/%s not found", provider, modelID)
}

func discoverLocalModelPresetsFromPath(path string) []ModelPreset {
	entries, err := loadPiModelEntries(path)
	if err != nil {
		return nil
	}
	out := make([]ModelPreset, len(entries))
	for i, e := range entries {
		out[i] = e.preset
	}
	return out
}

func resolveLocalPresetCredentialsFromPath(path, provider, modelID string) (string, string, string, bool, error) {
	entries, err := loadPiModelEntries(path)
	if err != nil {
		return "", "", "", false, err
	}
	pNorm := strings.TrimSpace(provider)
	mNorm := strings.TrimSpace(modelID)
	for _, e := range entries {
		if e.preset.Provider == pNorm && e.preset.ModelID == mNorm {
			resolvedKey := strings.TrimSpace(e.rawKey)
			if envVal := strings.TrimSpace(os.Getenv(resolvedKey)); envVal != "" {
				resolvedKey = envVal
			}
			return e.preset.BaseURL, resolvedKey, e.preset.ModelID, e.preset.SupportsVision, nil
		}
	}
	return "", "", "", false, fmt.Errorf("model preset %s/%s not found in %s", provider, modelID, path)
}

func loadPiModelEntries(path string) ([]piModelEntry, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var parsed piModelsFile
	if err := json.Unmarshal(raw, &parsed); err != nil {
		return nil, err
	}
	var entries []piModelEntry
	for provName, prov := range parsed.Providers {
		baseURL := strings.TrimRight(strings.TrimSpace(prov.BaseURL), "/")
		if baseURL == "" {
			continue
		}
		rawKey := strings.TrimSpace(prov.APIKey)
		resolvedHasKey := rawKey != ""
		for _, m := range prov.Models {
			id := strings.TrimSpace(m.ID)
			if id == "" {
				continue
			}
			vision := false
			for _, inp := range m.Input {
				if strings.EqualFold(strings.TrimSpace(inp), "image") {
					vision = true
					break
				}
			}
			display := strings.TrimSpace(m.Name)
			if display == "" {
				display = id
			}
			entries = append(entries, piModelEntry{
				preset: ModelPreset{
					Provider:       provName,
					ModelID:        id,
					DisplayName:    display,
					BaseURL:        baseURL,
					SupportsVision: vision,
					HasAPIKey:      resolvedHasKey,
				},
				rawKey: rawKey,
			})
		}
	}
	sort.Slice(entries, func(i, j int) bool {
		if entries[i].preset.Provider != entries[j].preset.Provider {
			return entries[i].preset.Provider < entries[j].preset.Provider
		}
		return entries[i].preset.ModelID < entries[j].preset.ModelID
	})
	return entries, nil
}
