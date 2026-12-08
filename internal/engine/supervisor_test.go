package engine

import (
	"context"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"prism-t/internal/config"
)

func TestSupervisorWatchLoopRetriesWithoutDeadlock(t *testing.T) {
	sup := &Supervisor{
		stopCh: make(chan struct{}),
		doneCh: make(chan struct{}),
	}
	initialWait := make(chan error, 1)
	initialWait <- errors.New("simulated crash")

	var attempts int32
	recovered := make(chan struct{})

	spawn := func() (*exec.Cmd, *processTree, <-chan error, error) {
		n := atomic.AddInt32(&attempts, 1)
		if n == 1 {
			return nil, nil, nil, errors.New("transient spawn failure")
		}
		select {
		case <-recovered:
		default:
			close(recovered)
		}
		return nil, nil, make(chan error, 1), nil
	}

	go sup.watchLoop(spawn, initialWait, sup.stopCh, sup.doneCh)

	select {
	case <-recovered:
	case <-time.After(6 * time.Second):
		sup.Stop()
		t.Fatalf("watchLoop timed out after transient spawn failure (attempts=%d)", atomic.LoadInt32(&attempts))
	}

	sup.Stop()
}

func TestResolveEnginePythonPriorityAndIncompleteMarker(t *testing.T) {
	pyRel := filepath.Join("bin", "python")
	if runtime.GOOS == "windows" {
		pyRel = filepath.Join("Scripts", "python.exe")
	}

	dataDir := t.TempDir()
	engineDir := t.TempDir()

	// Nothing installed yet -> not ok
	if _, _, ok := ResolveEnginePython(dataDir, engineDir); ok {
		t.Fatalf("expected ok=false when no venv exists")
	}

	// Dev venv only -> resolves with "dev" profile
	devPy := filepath.Join(engineDir, ".venv", pyRel)
	if err := os.MkdirAll(filepath.Dir(devPy), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(devPy, []byte("stub"), 0o755); err != nil {
		t.Fatal(err)
	}
	gotPy, gotProf, ok := ResolveEnginePython(dataDir, engineDir)
	if !ok || gotPy != devPy || gotProf != "dev" {
		t.Fatalf("expected dev venv (%q, dev), got (%q, %q, %v)", devPy, gotPy, gotProf, ok)
	}

	// Installed venv takes priority over dev venv and reads profile.txt
	instPy := filepath.Join(dataDir, "runtime", "venv", pyRel)
	if err := os.MkdirAll(filepath.Dir(instPy), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(instPy, []byte("stub"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dataDir, "runtime", "profile.txt"), []byte("cuda\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	gotPy, gotProf, ok = ResolveEnginePython(dataDir, engineDir)
	if !ok || gotPy != instPy || gotProf != "cuda" {
		t.Fatalf("expected installed venv (%q, cuda), got (%q, %q, %v)", instPy, gotPy, gotProf, ok)
	}

	// Presence of .installing marker invalidates incomplete installed venv (falls back to dev venv)
	if err := os.WriteFile(filepath.Join(dataDir, "runtime", ".installing"), []byte("cuda\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	gotPy, gotProf, ok = ResolveEnginePython(dataDir, engineDir)
	if !ok || gotPy != devPy || gotProf != "dev" {
		t.Fatalf("expected fallback to dev venv when .installing marker present, got (%q, %q, %v)", gotPy, gotProf, ok)
	}
}

func TestRuntimeProfileSwitchPublishesOnlyTheSelectedInterpreter(t *testing.T) {
	data := t.TempDir()
	root := filepath.Join(data, "runtime")
	legacy := VenvPython(filepath.Join(root, "venv"))
	candidate := VenvPython(filepath.Join(root, "profiles", "cuda"))
	for _, py := range []string{legacy, candidate} {
		if err := os.MkdirAll(filepath.Dir(py), 0755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(py, []byte("interpreter fixture"), 0755); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(filepath.Join(root, "profile.txt"), []byte("cpu"), 0644); err != nil {
		t.Fatal(err)
	}
	if py, profile, ok := ResolveEnginePython(data, ""); !ok || py != legacy || profile != "cpu" {
		t.Fatalf("incomplete CUDA install replaced active legacy environment: %q %q", py, profile)
	}
	if err := os.WriteFile(filepath.Join(root, "active-profile"), []byte("cuda"), 0644); err != nil {
		t.Fatal(err)
	}
	if py, profile, ok := ResolveEnginePython(data, ""); !ok || py != candidate || profile != "cuda" {
		t.Fatalf("completed switch not used after restart: %q %q", py, profile)
	}
}

func TestWithEngineEnvAndEnsureOrDefer(t *testing.T) {
	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.ModelsDir = filepath.Join(cfg.DataDir, "models-custom")
	cfg.EngineDir = filepath.Join(t.TempDir(), "engine")
	cfg.ProxyURL = "http://127.0.0.1:7890"
	cfg.EngineURL = "http://127.0.0.1:1"

	env := withEngineEnv([]string{
		"PATH=/usr/bin",
		"PRISM_T_DATA_DIR=/old",
		"PRISM_T_MODELS_DIR=/old-models",
		"PRISM_T_PROXY_URL=http://old:1",
	}, cfg, "cpu")
	found := make(map[string]string)
	for _, kv := range env {
		if k, v, ok := strings.Cut(kv, "="); ok {
			found[k] = v
		}
	}
	if found["PRISM_DEVICE"] != "cpu" || found["PRISM_T_DATA_DIR"] != cfg.DataDir ||
		found["PRISM_T_MODELS_DIR"] != cfg.ModelsDir || found["PRISM_T_PROXY_URL"] != cfg.ProxyURL {
		t.Fatalf("unexpected engine env: %+v", found)
	}

	client := NewClient(cfg.EngineURL)
	sup, err := EnsureOrDefer(context.Background(), cfg, client)
	if err == nil {
		t.Fatalf("expected deferred warning error when runtime is absent")
	}
	if sup == nil || !sup.IsDeferred() || sup.IsManaged() {
		t.Fatalf("expected non-nil deferred supervisor, got sup=%+v", sup)
	}
	sup.Stop()
}
