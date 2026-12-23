package config

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"time"
)

type Config struct {
	ListenAddr             string
	EngineURL              string
	EngineDir              string
	DataDir                string
	ModelsDir              string
	DBPath                 string
	ProxyURL               string
	AdminToken             string
	AllowedOrigins         []string
	AutoEngine             bool
	Device                 string
	TargetLang             string
	LLMBaseURL             string
	LLMAPIKey              string
	LLMModel               string
	LLMReasoningEffort     string
	LLMRequestTimeout      time.Duration
	LLMVision              bool
	LLMSourcePrepass       bool
	LLMVisionAudit         bool
	PreserveArtText        bool
	LLMBatchSize           int
	LLMSourceLineBatchSize int
	MaxConcurrency         int
	LLMMaxConcurrency      int
	TranslationStyle       string
	TranslationContext     string
	TranslationCacheSize   int
}

// ResolveDefaultDirs determines default data and engine directories for either
// a development repository checkout (go.mod present near cwd or exePath) or a
// standalone installed layout (e.g. C:\Program Files\Prism-T\prismtd.exe next to engine/).
func ResolveDefaultDirs(exePath, cwd string) (dataDir, engineDir string) {
	if hasGoModNear(cwd, 4) || hasGoModNear(filepath.Dir(strings.TrimSpace(exePath)), 2) {
		return "data", "engine"
	}

	dataDir = resolveInstalledDataDir()
	engineDir = "engine"
	if trimmedExe := strings.TrimSpace(exePath); trimmedExe != "" {
		cand := filepath.Join(filepath.Dir(trimmedExe), "engine")
		if info, err := os.Stat(cand); err == nil && info.IsDir() {
			engineDir = cand
		}
	}
	return dataDir, engineDir
}

func hasGoModNear(dir string, maxDepth int) bool {
	dir = strings.TrimSpace(dir)
	if dir == "" || dir == "." {
		return false
	}
	cur := filepath.Clean(dir)
	for i := 0; i <= maxDepth; i++ {
		if info, err := os.Stat(filepath.Join(cur, "go.mod")); err == nil && !info.IsDir() {
			return true
		}
		parent := filepath.Dir(cur)
		if parent == cur {
			break
		}
		cur = parent
	}
	return false
}

func resolveInstalledDataDir() string {
	if runtime.GOOS == "windows" {
		if localAppData := strings.TrimSpace(os.Getenv("LOCALAPPDATA")); localAppData != "" {
			return filepath.Join(localAppData, "Prism-T")
		}
		if cacheDir, err := os.UserCacheDir(); err == nil && strings.TrimSpace(cacheDir) != "" {
			return filepath.Join(cacheDir, "Prism-T")
		}
		if cfgDir, err := os.UserConfigDir(); err == nil && strings.TrimSpace(cfgDir) != "" {
			return filepath.Join(cfgDir, "Prism-T")
		}
		return "data"
	}
	if cfgDir, err := os.UserConfigDir(); err == nil && strings.TrimSpace(cfgDir) != "" {
		return filepath.Join(cfgDir, "Prism-T")
	}
	if cacheDir, err := os.UserCacheDir(); err == nil && strings.TrimSpace(cacheDir) != "" {
		return filepath.Join(cacheDir, "Prism-T")
	}
	return "data"
}

// ResolveModelsDir returns the effective model storage directory for cfg.
func ResolveModelsDir(cfg Config) string {
	if dir := strings.TrimSpace(cfg.ModelsDir); dir != "" {
		return dir
	}
	dataDir := strings.TrimSpace(cfg.DataDir)
	if dataDir == "" {
		dataDir = "data"
	}
	return filepath.Join(dataDir, "models")
}

// ValidateProxyURL validates an optional outbound proxy URL (http/https/socks5/socks5h).
func ValidateProxyURL(raw string) (string, error) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return "", nil
	}
	u, err := url.Parse(trimmed)
	if err != nil {
		return "", fmt.Errorf("invalid proxy_url")
	}
	scheme := strings.ToLower(strings.TrimSpace(u.Scheme))
	switch scheme {
	case "http", "https", "socks5", "socks5h":
	default:
		return "", fmt.Errorf("unsupported proxy_url scheme %q (valid: http, https, socks5, socks5h)", u.Scheme)
	}
	if strings.TrimSpace(u.Hostname()) == "" {
		return "", fmt.Errorf("proxy_url is missing host")
	}
	u.Scheme = scheme
	return u.String(), nil
}

// NewHTTPTransport clones http.DefaultTransport and configures proxy routing from proxyURL
// when set, or falls back to standard HTTP(S)_PROXY environment variables.
func NewHTTPTransport(proxyURL string) *http.Transport {
	tr := http.DefaultTransport.(*http.Transport).Clone()
	if normalized, err := ValidateProxyURL(proxyURL); err == nil && normalized != "" {
		if u, pErr := url.Parse(normalized); pErr == nil {
			tr.Proxy = http.ProxyURL(u)
			return tr
		}
	}
	tr.Proxy = http.ProxyFromEnvironment
	return tr
}

func Default() Config {
	exePath, _ := os.Executable()
	cwd, _ := os.Getwd()
	defDataDir, defEngineDir := ResolveDefaultDirs(exePath, cwd)
	dataDir := envOr("PRISM_T_DATA_DIR", defDataDir)
	engineDir := envOr("PRISM_T_ENGINE_DIR", defEngineDir)
	modelsDir := envOr("PRISM_T_MODELS_DIR", filepath.Join(dataDir, "models"))
	proxyURL := strings.TrimSpace(os.Getenv("PRISM_T_PROXY_URL"))
	if normProxy, err := ValidateProxyURL(proxyURL); err == nil {
		proxyURL = normProxy
	}
	return Config{
		ListenAddr:             envOr("PRISM_T_LISTEN", "127.0.0.1:3090"),
		EngineURL:              envOr("PRISM_T_ENGINE_URL", "http://127.0.0.1:18775"),
		EngineDir:              engineDir,
		DataDir:                dataDir,
		ModelsDir:              modelsDir,
		DBPath:                 envOr("PRISM_T_DB_PATH", filepath.Join(dataDir, "prism_t.db")),
		ProxyURL:               proxyURL,
		AdminToken:             strings.TrimSpace(os.Getenv("PRISM_T_ADMIN_TOKEN")),
		AllowedOrigins:         splitCSV(os.Getenv("PRISM_T_CORS_ORIGINS")),
		AutoEngine:             envBool("PRISM_T_AUTO_ENGINE", true),
		Device:                 envOr("PRISM_T_DEVICE", "auto"),
		TargetLang:             envOr("PRISM_T_TARGET_LANG", "zh-CN"),
		LLMBaseURL:             envOr("PRISM_T_LLM_BASE_URL", ""),
		LLMAPIKey:              envOr("PRISM_T_LLM_API_KEY", ""),
		LLMModel:               envOr("PRISM_T_LLM_MODEL", "gpt-4o-mini"),
		LLMReasoningEffort:     NormalizeReasoningEffort(envOr("PRISM_T_LLM_REASONING_EFFORT", "none")),
		LLMRequestTimeout:      time.Duration(envInt("PRISM_T_LLM_TIMEOUT_SECONDS", 300)) * time.Second,
		LLMVision:              envBool("PRISM_T_LLM_VISION", false),
		LLMSourcePrepass:       envBool("PRISM_T_LLM_SOURCE_PREPASS", false),
		LLMVisionAudit:         envBool("PRISM_T_LLM_VISION_AUDIT", false),
		PreserveArtText:        envBool("PRISM_T_PRESERVE_ART_TEXT", false),
		LLMBatchSize:           envInt("PRISM_T_LLM_BATCH_SIZE", 32),
		LLMSourceLineBatchSize: envInt("PRISM_T_SOURCE_LINES_PER_REQUEST", 24),
		MaxConcurrency:         envInt("PRISM_T_CONCURRENCY", 1),
		LLMMaxConcurrency:      envInt("PRISM_T_LLM_MAX_CONCURRENCY", envInt("PRISM_LLM_MAX_CONCURRENCY", 8)),
		TranslationStyle:       normalizeStyleDefault(os.Getenv("PRISM_T_TRANSLATION_STYLE")),
		TranslationContext:     strings.TrimSpace(os.Getenv("PRISM_T_TRANSLATION_CONTEXT")),
		TranslationCacheSize:   envIntNonNeg("PRISM_T_TRANSLATION_CACHE_SIZE", 512),
	}
}

func normalizeStyleDefault(v string) string {
	norm, err := ValidateTranslationStyle(v)
	if err != nil {
		return "natural"
	}
	return norm
}

// ValidateTranslationStyle validates and normalizes a translation style preset.
func ValidateTranslationStyle(raw string) (string, error) {
	norm := strings.ToLower(strings.TrimSpace(raw))
	if norm == "" {
		return "natural", nil
	}
	switch norm {
	case "natural", "faithful", "concise", "literary", "colloquial", "formal", "technical":
		return norm, nil
	default:
		return "", fmt.Errorf("unsupported translation_style %q (valid: natural, faithful, concise, literary, colloquial, formal, technical)", raw)
	}
}

func NormalizeReasoningEffort(v string) string {
	trimmed := strings.TrimSpace(v)
	switch strings.ToLower(trimmed) {
	case "default", "auto", "omit":
		return ""
	default:
		return trimmed
	}
}

func ValidateDevice(dev string) (string, error) {
	norm := strings.ToLower(strings.TrimSpace(dev))
	if norm == "" {
		return "auto", nil
	}
	switch norm {
	case "auto", "cpu", "gpu", "cuda", "dml":
		return norm, nil
	default:
		return "", fmt.Errorf("unsupported device %q (valid: auto, cpu, gpu, cuda, dml)", dev)
	}
}

func EnsureAdminToken(cfg *Config) (string, error) {
	if cfg.AdminToken != "" {
		return "", nil
	}
	if err := os.MkdirAll(cfg.DataDir, 0o755); err != nil {
		return "", fmt.Errorf("create data dir: %w", err)
	}
	keyPath := filepath.Join(cfg.DataDir, "admin.key")
	if raw, err := os.ReadFile(keyPath); err == nil {
		tok := strings.TrimSpace(string(raw))
		if len(tok) >= 16 {
			cfg.AdminToken = tok
			return keyPath, nil
		}
	}
	buf := make([]byte, 24)
	if _, err := rand.Read(buf); err != nil {
		return "", fmt.Errorf("generate admin token: %w", err)
	}
	cfg.AdminToken = hex.EncodeToString(buf)
	if err := os.WriteFile(keyPath, []byte(cfg.AdminToken+"\n"), 0o600); err != nil {
		return "", fmt.Errorf("write admin key: %w", err)
	}
	return keyPath, nil
}

func envOr(key, fallback string) string {
	if v := strings.TrimSpace(os.Getenv(key)); v != "" {
		return v
	}
	return fallback
}

func envBool(key string, fallback bool) bool {
	v := strings.ToLower(strings.TrimSpace(os.Getenv(key)))
	switch v {
	case "1", "true", "yes", "on":
		return true
	case "0", "false", "no", "off":
		return false
	default:
		return fallback
	}
}

func envInt(key string, fallback int) int {
	v := strings.TrimSpace(os.Getenv(key))
	if n, err := strconv.Atoi(v); err == nil && n > 0 {
		return n
	}
	return fallback
}

func envIntNonNeg(key string, fallback int) int {
	v := strings.TrimSpace(os.Getenv(key))
	if n, err := strconv.Atoi(v); err == nil && n >= 0 {
		return n
	}
	return fallback
}

func splitCSV(s string) []string {
	if strings.TrimSpace(s) == "" {
		return nil
	}
	parts := strings.Split(s, ",")
	out := make([]string, 0, len(parts))
	for _, p := range parts {
		if t := strings.TrimSpace(p); t != "" {
			out = append(out, t)
		}
	}
	return out
}
