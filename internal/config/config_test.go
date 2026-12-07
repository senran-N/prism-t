package config

import (
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func TestResolveDefaultDirsDevRepoVsInstalled(t *testing.T) {
	// 1. Dev repo: go.mod in cwd (or parent of cwd, as during `go test ./internal/config`)
	devRoot := t.TempDir()
	if err := os.WriteFile(filepath.Join(devRoot, "go.mod"), []byte("module example\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	subDir := filepath.Join(devRoot, "internal", "config")
	if err := os.MkdirAll(subDir, 0o755); err != nil {
		t.Fatal(err)
	}
	dataDir, engDir := ResolveDefaultDirs(filepath.Join(t.TempDir(), "prismtd.exe"), subDir)
	if dataDir != "data" || engDir != "engine" {
		t.Fatalf("expected dev repo dirs (data, engine), got (%q, %q)", dataDir, engDir)
	}

	// 2. Dev repo detected via exePath near go.mod even when cwd is outside repo
	outsideCwd := t.TempDir()
	devExe := filepath.Join(devRoot, "bin", "prismtd.exe")
	dataDir, engDir = ResolveDefaultDirs(devExe, outsideCwd)
	if dataDir != "data" || engDir != "engine" {
		t.Fatalf("expected dev repo dirs near exePath, got (%q, %q)", dataDir, engDir)
	}

	// 3. Installed layout: exe next to engine/, no go.mod anywhere near exePath or cwd
	installRoot := filepath.Join(t.TempDir(), "ProgramFiles", "Prism-T")
	installedEngine := filepath.Join(installRoot, "engine")
	if err := os.MkdirAll(installedEngine, 0o755); err != nil {
		t.Fatal(err)
	}
	installedExe := filepath.Join(installRoot, "prismtd.exe")

	fakeLocalAppData := filepath.Join(t.TempDir(), "LocalAppData")
	if runtime.GOOS == "windows" {
		t.Setenv("LOCALAPPDATA", fakeLocalAppData)
	} else {
		t.Setenv("XDG_CONFIG_HOME", fakeLocalAppData)
	}

	dataDir, engDir = ResolveDefaultDirs(installedExe, outsideCwd)
	if engDir != installedEngine {
		t.Fatalf("expected installed engineDir %q, got %q", installedEngine, engDir)
	}
	if runtime.GOOS == "windows" {
		wantData := filepath.Join(fakeLocalAppData, "Prism-T")
		if dataDir != wantData {
			t.Fatalf("expected installed dataDir %q, got %q", wantData, dataDir)
		}
	} else if !strings.HasSuffix(dataDir, "Prism-T") {
		t.Fatalf("expected installed dataDir ending in Prism-T, got %q", dataDir)
	}
}

func TestDefaultEnvOverridesAlwaysWin(t *testing.T) {
	customData := filepath.Join(t.TempDir(), "custom-data")
	customEngine := filepath.Join(t.TempDir(), "custom-engine")
	customDB := filepath.Join(t.TempDir(), "custom.db")
	customModels := filepath.Join(t.TempDir(), "custom-models")
	customProxy := "socks5h://127.0.0.1:1080"

	t.Setenv("PRISM_T_DATA_DIR", customData)
	t.Setenv("PRISM_T_ENGINE_DIR", customEngine)
	t.Setenv("PRISM_T_DB_PATH", customDB)
	t.Setenv("PRISM_T_MODELS_DIR", customModels)
	t.Setenv("PRISM_T_PROXY_URL", customProxy)

	cfg := Default()
	if cfg.DataDir != customData || cfg.EngineDir != customEngine || cfg.DBPath != customDB || cfg.ModelsDir != customModels || cfg.ProxyURL != customProxy {
		t.Fatalf("env overrides did not win: %+v", cfg)
	}
}

func TestValidateProxyURLAndRuntimeSettings(t *testing.T) {
	for _, valid := range []string{
		"",
		"http://127.0.0.1:7890",
		"https://proxy.example.com:8443",
		"socks5://127.0.0.1:1080",
		"SOCKS5H://user:pass@127.0.0.1:1081",
	} {
		if _, err := ValidateProxyURL(valid); err != nil {
			t.Fatalf("expected valid proxy %q, got error: %v", valid, err)
		}
	}
	for _, invalid := range []string{
		"ftp://127.0.0.1:21",
		"http://",
		"127.0.0.1:7890",
	} {
		if _, err := ValidateProxyURL(invalid); err == nil {
			t.Fatalf("expected invalid proxy %q to fail validation", invalid)
		}
	}

	cfg := Default()
	rs := SettingsFromConfig(cfg)
	rs.ProxyURL = "http://127.0.0.1:7890"
	if err := ApplyRuntimeSettings(&cfg, rs); err != nil {
		t.Fatalf("ApplyRuntimeSettings failed for valid proxy: %v", err)
	}
	if cfg.ProxyURL != "http://127.0.0.1:7890" {
		t.Fatalf("expected cfg.ProxyURL updated, got %q", cfg.ProxyURL)
	}

	rs.ProxyURL = "ftp://bad-proxy:21"
	if err := ApplyRuntimeSettings(&cfg, rs); err == nil {
		t.Fatalf("expected ApplyRuntimeSettings to reject ftp proxy")
	}
}

func TestBuiltinPresetsMergeAndResolve(t *testing.T) {
	builtins := BuiltinModelPresets()
	if len(builtins) < 6 {
		t.Fatalf("expected at least 6 built-in presets, got %d", len(builtins))
	}

	local := []ModelPreset{
		{
			Provider:       "openai",
			ModelID:        "gpt-4.1-mini",
			DisplayName:    "Local Custom OpenAI",
			BaseURL:        "https://custom.openai.local/v1",
			SupportsVision: true,
			HasAPIKey:      true,
		},
		{
			Provider:       "custom-local",
			ModelID:        "my-model",
			DisplayName:    "My Local Model",
			BaseURL:        "http://127.0.0.1:8000/v1",
			SupportsVision: false,
			HasAPIKey:      true,
		},
	}

	merged := mergeModelPresets(local, builtins)
	// Local presets must come first and deduplicate openai/gpt-4.1-mini.
	if len(merged) != len(builtins)+1 {
		t.Fatalf("expected %d merged presets after dedupe, got %d", len(builtins)+1, len(merged))
	}
	if merged[0].DisplayName != "Local Custom OpenAI" || merged[1].Provider != "custom-local" {
		t.Fatalf("expected local presets first, got %+v", merged[:2])
	}

	url, _, model, vision, err := ResolveLocalPresetCredentials("ollama", "qwen2.5vl:7b")
	if err != nil {
		t.Fatalf("expected built-in ollama preset to resolve, got err: %v", err)
	}
	if url != "http://127.0.0.1:11434/v1" || model != "qwen2.5vl:7b" || !vision {
		t.Fatalf("unexpected resolved ollama preset: url=%q model=%q vision=%v", url, model, vision)
	}
}
