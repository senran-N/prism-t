package engine

import (
	"context"
	"errors"
	"fmt"
	"log"
	"net"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"time"

	"prism-t/internal/config"
)

var (
	ErrExternalEngineNotManaged = errors.New("prism-t-engine is externally managed; restart it manually to switch compute devices")
	ErrRuntimeNotInstalled      = errors.New("prism-t-engine python runtime is not installed")
)

type Supervisor struct {
	mu        sync.Mutex
	restartMu sync.Mutex
	managed   bool
	deferred  bool
	cmd       *exec.Cmd
	job       *processTree
	client    *Client
	stopCh    chan struct{}
	doneCh    chan struct{}
	stopped   bool
}

// NewDeferredSupervisor returns a Supervisor in deferred/stopped-engine state
// so prismtd serve can stay online while first-run setup installs Python/models.
func NewDeferredSupervisor(client *Client) *Supervisor {
	return &Supervisor{
		client:   client,
		managed:  false,
		deferred: true,
	}
}

func VenvPython(venv string) string {
	if runtime.GOOS == "windows" {
		return filepath.Join(venv, "Scripts", "python.exe")
	}
	return filepath.Join(venv, "bin", "python")
}

// ResolveEnginePython prefers the activated profile, then the legacy install, then a development venv.
func ResolveEnginePython(dataDir, engineDir string) (pythonPath, profile string, ok bool) {
	if d := strings.TrimSpace(dataDir); d != "" {
		if raw, err := os.ReadFile(filepath.Join(d, "runtime", "active-profile")); err == nil {
			p := strings.TrimSpace(string(raw))
			if p == "cuda" || p == "cpu" {
				cand := VenvPython(filepath.Join(d, "runtime", "profiles", p))
				if info, err := os.Stat(cand); err == nil && info.Mode().IsRegular() {
					return cand, p, true
				}
			}
		}
		installingMarker := filepath.Join(d, "runtime", ".installing")
		if _, mErr := os.Stat(installingMarker); os.IsNotExist(mErr) {
			cand := VenvPython(filepath.Join(d, "runtime", "venv"))
			if info, err := os.Stat(cand); err == nil && !info.IsDir() {
				prof := "installed"
				if raw, rErr := os.ReadFile(filepath.Join(d, "runtime", "profile.txt")); rErr == nil {
					if trimmed := strings.ToLower(strings.TrimSpace(string(raw))); trimmed != "" {
						prof = trimmed
					}
				}
				return cand, prof, true
			}
		}
	}

	if e := strings.TrimSpace(engineDir); e != "" {
		cand := VenvPython(filepath.Join(e, ".venv"))
		if info, err := os.Stat(cand); err == nil && !info.IsDir() {
			return cand, "dev", true
		}
	}
	return "", "", false
}

// LocateUV finds a bundled uv binary next to exePath or on PATH.
func LocateUV(exePath string) (string, bool) {
	if strings.TrimSpace(exePath) == "" {
		exePath, _ = os.Executable()
	}
	uvName := "uv"
	if runtime.GOOS == "windows" {
		uvName = "uv.exe"
	}
	if trimmedExe := strings.TrimSpace(exePath); trimmedExe != "" {
		exeDir := filepath.Dir(trimmedExe)
		for _, cand := range []string{
			filepath.Join(exeDir, "runtime", uvName),
			filepath.Join(exeDir, uvName),
		} {
			if info, err := os.Stat(cand); err == nil && !info.IsDir() {
				return cand, true
			}
		}
	}
	if p, err := exec.LookPath("uv"); err == nil {
		return p, true
	}
	return "", false
}

func EnsureRunning(ctx context.Context, cfg config.Config, client *Client) (*Supervisor, error) {
	if _, err := config.ValidateDevice(cfg.Device); err != nil {
		return nil, err
	}

	hCtx, cancel := context.WithTimeout(ctx, 1500*time.Millisecond)
	_, hErr := client.Health(hCtx)
	cancel()
	if hErr == nil {
		return &Supervisor{client: client, managed: false}, nil
	}
	if !cfg.AutoEngine {
		return nil, fmt.Errorf("prism-t-engine unreachable at %s and auto-spawn disabled: %w", cfg.EngineURL, hErr)
	}

	sup := &Supervisor{client: client, managed: true}
	cmd, job, spawn, waitCh, err := startManagedEngine(ctx, cfg, client)
	if err != nil {
		return nil, err
	}
	sup.cmd = cmd
	sup.job = job
	stopCh := make(chan struct{})
	doneCh := make(chan struct{})
	sup.stopCh = stopCh
	sup.doneCh = doneCh
	go sup.watchLoop(spawn, waitCh, stopCh, doneCh)
	return sup, nil
}

// EnsureOrDefer starts or attaches to prism-t-engine when ready, or falls back to
// a deferred Supervisor when the local Python runtime is not yet installed so HTTP
// startup succeeds cleanly for first-run setup.
func EnsureOrDefer(ctx context.Context, cfg config.Config, client *Client) (*Supervisor, error) {
	sup, err := EnsureRunning(ctx, cfg, client)
	if err != nil {
		return NewDeferredSupervisor(client), err
	}
	return sup, nil
}

// IsManaged reports whether prismtd spawned and supervises the local engine child process.
func (s *Supervisor) IsManaged() bool {
	if s == nil {
		return false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.managed
}

// IsDeferred reports whether the supervisor is awaiting first-run runtime setup.
func (s *Supervisor) IsDeferred() bool {
	if s == nil {
		return false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.deferred
}

// Restart terminates the managed prism-t-engine child (if any) and relaunches it under updated device/concurrency config.
func (s *Supervisor) Restart(ctx context.Context, cfg config.Config) error {
	if s == nil {
		return ErrExternalEngineNotManaged
	}
	if s.IsDeferred() {
		return ErrRuntimeNotInstalled
	}
	return s.StartOrRestart(ctx, cfg)
}

// StartOrRestart launches the managed engine if deferred (or if a previously external engine disappeared),
// or cleanly restarts the currently managed engine child under cfg.
func (s *Supervisor) StartOrRestart(ctx context.Context, cfg config.Config) error {
	if s == nil {
		return ErrExternalEngineNotManaged
	}
	devSpec, err := config.ValidateDevice(cfg.Device)
	if err != nil {
		return err
	}
	s.restartMu.Lock()
	defer s.restartMu.Unlock()

	s.mu.Lock()
	if s.stopped {
		s.mu.Unlock()
		return errors.New("engine supervisor already stopped")
	}
	wasManaged := s.managed
	wasDeferred := s.deferred
	s.mu.Unlock()

	if !wasManaged && !wasDeferred {
		hs, hErr := s.client.Health(ctx)
		if hErr == nil {
			if hs.Hardware != nil && strings.EqualFold(hs.Hardware.ConfiguredDevice, devSpec) {
				return nil
			}
			return ErrExternalEngineNotManaged
		}
		// Previously external engine is no longer reachable; allow managed takeover.
		wasDeferred = true
	}

	if wasDeferred && !wasManaged {
		hCtx, cancel := context.WithTimeout(ctx, 1200*time.Millisecond)
		_, hErr := s.client.Health(hCtx)
		cancel()
		if hErr == nil {
			s.mu.Lock()
			s.deferred = false
			s.managed = false
			s.mu.Unlock()
			return nil
		}
	}

	s.mu.Lock()
	if s.stopped {
		s.mu.Unlock()
		return errors.New("engine supervisor already stopped")
	}
	cmd := s.cmd
	job := s.job
	stopCh := s.stopCh
	doneCh := s.doneCh
	s.cmd = nil
	s.job = nil
	s.stopCh = nil
	s.doneCh = nil
	s.mu.Unlock()

	if stopCh != nil {
		close(stopCh)
	}
	if (cmd != nil && cmd.Process != nil) || job != nil {
		killEngineProcess(cmd, job)
	}
	if doneCh != nil {
		select {
		case <-doneCh:
		case <-time.After(3 * time.Second):
		}
	}

	if u, parseErr := url.Parse(cfg.EngineURL); parseErr == nil && u.Host != "" {
		waitForPortRelease(ctx, u.Host, 2500*time.Millisecond)
	}

	newCmd, newJob, spawn, waitCh, err := startManagedEngine(ctx, cfg, s.client)
	if err != nil {
		return err
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	if s.stopped {
		killEngineProcess(newCmd, newJob)
		return errors.New("engine supervisor stopped during restart")
	}
	s.managed = true
	s.deferred = false
	s.cmd = newCmd
	s.job = newJob
	stopCh = make(chan struct{})
	doneCh = make(chan struct{})
	s.stopCh = stopCh
	s.doneCh = doneCh
	go s.watchLoop(spawn, waitCh, stopCh, doneCh)
	return nil
}

func startManagedEngine(ctx context.Context, cfg config.Config, client *Client) (*exec.Cmd, *processTree, func() (*exec.Cmd, *processTree, <-chan error, error), <-chan error, error) {
	devSpec, err := config.ValidateDevice(cfg.Device)
	if err != nil {
		return nil, nil, nil, nil, err
	}
	u, err := url.Parse(cfg.EngineURL)
	if err != nil {
		return nil, nil, nil, nil, fmt.Errorf("invalid engine URL %q: %w", cfg.EngineURL, err)
	}
	host, port, err := net.SplitHostPort(u.Host)
	if err != nil {
		return nil, nil, nil, nil, fmt.Errorf("engine URL %q must specify host:port: %w", cfg.EngineURL, err)
	}
	if host == "" {
		host = "127.0.0.1"
	}

	absEngineDir, err := filepath.Abs(cfg.EngineDir)
	if err != nil {
		return nil, nil, nil, nil, err
	}

	spawn := func() (*exec.Cmd, *processTree, <-chan error, error) {
		cmd, bErr := buildEngineCmd(cfg, absEngineDir, host, port)
		if bErr != nil {
			return nil, nil, nil, bErr
		}
		cmd.Dir = absEngineDir
		cmd.Stdout = os.Stdout
		cmd.Stderr = os.Stderr
		cmd.Env = withEngineEnv(os.Environ(), cfg, devSpec)
		HideCommandWindow(cmd)
		job, jErr := newProcessTree()
		if jErr != nil {
			log.Printf("[prismtd] warning: create engine job object: %v", jErr)
		}
		if sErr := cmd.Start(); sErr != nil {
			if job != nil {
				job.Close()
			}
			return nil, nil, nil, sErr
		}
		if job != nil {
			if aErr := job.Assign(cmd.Process); aErr != nil {
				log.Printf("[prismtd] warning: assign engine pid=%d to job object: %v", cmd.Process.Pid, aErr)
				job.Close()
				job = nil
			}
		}
		waitCh := make(chan error, 1)
		go func() {
			waitCh <- cmd.Wait()
		}()
		return cmd, job, waitCh, nil
	}

	cmd, job, waitCh, err := spawn()
	if err != nil {
		return nil, nil, nil, nil, fmt.Errorf("spawn prism-t-engine: %w", err)
	}

	deadline := time.Now().Add(45 * time.Second)
	for time.Now().Before(deadline) {
		select {
		case <-ctx.Done():
			killEngineProcess(cmd, job)
			return nil, nil, nil, nil, ctx.Err()
		case exitErr := <-waitCh:
			killEngineProcess(nil, job)
			return nil, nil, nil, nil, fmt.Errorf("prism-t-engine exited prematurely: %w", exitErr)
		default:
		}
		cCtx, cCancel := context.WithTimeout(ctx, 1200*time.Millisecond)
		_, okErr := client.Health(cCtx)
		cCancel()
		if okErr == nil {
			return cmd, job, spawn, waitCh, nil
		}
		time.Sleep(250 * time.Millisecond)
	}
	killEngineProcess(cmd, job)
	return nil, nil, nil, nil, fmt.Errorf("timed out waiting for prism-t-engine health at %s", cfg.EngineURL)
}

func withEngineEnv(base []string, cfg config.Config, devSpec string) []string {
	maxConc := cfg.MaxConcurrency
	if maxConc < 1 {
		maxConc = 1
	}
	out := make([]string, 0, len(base)+5)
	for _, kv := range base {
		upper := strings.ToUpper(kv)
		if strings.HasPrefix(upper, "PRISM_DEVICE=") ||
			strings.HasPrefix(upper, "PRISM_T_CONCURRENCY=") ||
			strings.HasPrefix(upper, "PRISM_T_DATA_DIR=") ||
			strings.HasPrefix(upper, "PRISM_T_MODELS_DIR=") ||
			strings.HasPrefix(upper, "PRISM_T_PROXY_URL=") {
			continue
		}
		out = append(out, kv)
	}
	out = append(out, "PRISM_DEVICE="+devSpec, "PRISM_T_CONCURRENCY="+strconv.Itoa(maxConc))
	if dataDir := strings.TrimSpace(cfg.DataDir); dataDir != "" {
		if absData, err := filepath.Abs(dataDir); err == nil {
			dataDir = absData
		}
		out = append(out, "PRISM_T_DATA_DIR="+dataDir)
	}
	if modelsDir := strings.TrimSpace(config.ResolveModelsDir(cfg)); modelsDir != "" {
		if absModels, err := filepath.Abs(modelsDir); err == nil {
			modelsDir = absModels
		}
		out = append(out, "PRISM_T_MODELS_DIR="+modelsDir)
	}
	if proxyURL := strings.TrimSpace(cfg.ProxyURL); proxyURL != "" {
		out = append(out, "PRISM_T_PROXY_URL="+proxyURL)
	}
	return out
}

func waitForPortRelease(ctx context.Context, addr string, timeout time.Duration) {
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		conn, err := net.DialTimeout("tcp", addr, 150*time.Millisecond)
		if err != nil {
			return
		}
		_ = conn.Close()
		select {
		case <-ctx.Done():
			return
		case <-time.After(100 * time.Millisecond):
		}
	}
}

func (s *Supervisor) watchLoop(spawn func() (*exec.Cmd, *processTree, <-chan error, error), initialWait <-chan error, stopCh <-chan struct{}, doneCh chan<- struct{}) {
	defer close(doneCh)
	waitCh := initialWait
	for {
		select {
		case <-stopCh:
			return
		case err := <-waitCh:
			select {
			case <-stopCh:
				return
			default:
			}
			s.mu.Lock()
			oldJob := s.job
			s.job = nil
			if s.stopped || s.stopCh != stopCh {
				s.mu.Unlock()
				killEngineProcess(nil, oldJob)
				return
			}
			s.mu.Unlock()
			killEngineProcess(nil, oldJob)
			log.Printf("[prismtd] prism-t-engine exited (%v); restarting...", err)
			backoff := time.Second
			for {
				select {
				case <-stopCh:
					return
				case <-time.After(backoff):
				}
				newCmd, newJob, newWait, sErr := spawn()
				if sErr == nil {
					s.mu.Lock()
					if s.stopped || s.stopCh != stopCh {
						s.mu.Unlock()
						killEngineProcess(newCmd, newJob)
						return
					}
					s.cmd = newCmd
					s.job = newJob
					s.mu.Unlock()
					waitCh = newWait
					break
				}
				log.Printf("[prismtd] restart failed (%v); retrying in %s", sErr, backoff)
				if backoff < 16*time.Second {
					backoff *= 2
				}
			}
		}
	}
}

func (s *Supervisor) Stop() {
	if s == nil {
		return
	}
	s.mu.Lock()
	if s.stopped {
		s.mu.Unlock()
		return
	}
	s.stopped = true
	cmd := s.cmd
	job := s.job
	stopCh := s.stopCh
	doneCh := s.doneCh
	s.cmd = nil
	s.job = nil
	s.mu.Unlock()

	if stopCh != nil {
		close(stopCh)
	}
	if (cmd != nil && cmd.Process != nil) || job != nil {
		killEngineProcess(cmd, job)
	}
	if doneCh != nil {
		select {
		case <-doneCh:
		case <-time.After(3 * time.Second):
		}
	}
}

func killEngineProcess(cmd *exec.Cmd, job *processTree) {
	killedByJob := false
	if job != nil {
		killedByJob = job.Close()
	}
	if cmd == nil || cmd.Process == nil {
		return
	}
	if runtime.GOOS == "windows" {
		if !killedByJob {
			// Fallback if Windows Job Object attachment was unavailable.
			killCmd := exec.Command("taskkill", "/PID", strconv.Itoa(cmd.Process.Pid), "/T", "/F")
			HideCommandWindow(killCmd)
			_ = killCmd.Run()
		}
		return
	}
	_ = cmd.Process.Kill()
}

func buildEngineCmd(cfg config.Config, absEngineDir, host, port string) (*exec.Cmd, error) {
	if pyPath, _, ok := ResolveEnginePython(cfg.DataDir, absEngineDir); ok {
		return exec.Command(
			pyPath, "-m", "uvicorn", "prism_t_engine.app:app",
			"--host", host, "--port", port, "--log-level", "info",
		), nil
	}
	// Only fall back to `uv run` inside a development repo checkout (go.mod + uv.lock present),
	// never inside a read-only installed directory like C:\Program Files\Prism-T\engine.
	isDevRepo := false
	if _, err := os.Stat(filepath.Join(absEngineDir, "uv.lock")); err == nil {
		if _, gErr := os.Stat(filepath.Join(filepath.Dir(absEngineDir), "go.mod")); gErr == nil {
			isDevRepo = true
		}
	}
	if isDevRepo {
		if uvBin, ok := LocateUV(""); ok {
			return exec.Command(
				uvBin, "run", "uvicorn", "prism_t_engine.app:app",
				"--host", host, "--port", port, "--log-level", "info",
			), nil
		}
	}
	return nil, fmt.Errorf("%w (checked %s/runtime/venv and %s/.venv)", ErrRuntimeNotInstalled, cfg.DataDir, absEngineDir)
}
