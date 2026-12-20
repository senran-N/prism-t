package server

import (
	"context"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"sync/atomic"
	"testing"
	"time"

	"prism-t/internal/engine"
)

func TestSetupChecksTheInstalledModelAndReportsSavedBytes(t *testing.T) {
	s, cfg, cleanup := newSetupTestServer(t, "setup-test-token")
	defer cleanup()
	const want = "complete weights"
	spec := ModelAssetSpec{Name: "test", Filename: "test.onnx", SHA256: fmt.Sprintf("%x", sha256.Sum256([]byte(want)))}
	s.setup.assets = []ModelAssetSpec{spec}
	if err := os.MkdirAll(cfg.ModelsDir, 0755); err != nil {
		t.Fatal(err)
	}
	p := filepath.Join(cfg.ModelsDir, spec.Filename)
	if err := os.WriteFile(p, []byte(want), 0644); err != nil {
		t.Fatal(err)
	}
	if !s.setup.Status(cfg).Ready {
		t.Fatal("verified model must be ready")
	}
	if err := os.WriteFile(p, []byte("corrupt weights!"), 0644); err != nil {
		t.Fatal(err)
	}
	stamp := time.Now().Add(time.Minute)
	if err := os.Chtimes(p, stamp, stamp); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(p+".download", []byte("comp"), 0644); err != nil {
		t.Fatal(err)
	}
	st := s.setup.Status(cfg)
	if st.Ready || st.ModelsReady || st.Models[0].DownloadedBytes != 4 {
		t.Fatalf("damaged final file plus four saved bytes must require repair: %+v", st)
	}
}

func TestSetupRestoresPreviousProfileOnFailedHealthProbe(t *testing.T) {
	uv, ok := engine.LocateUV("")
	if !ok {
		t.Skip("requires uv")
	}
	t.Setenv("UV_OFFLINE", "1")
	t.Setenv("UV_PYTHON_DOWNLOADS", "never")
	if err := exec.Command(uv, "python", "find", ">=3.12,<3.14").Run(); err != nil {
		t.Skip("requires a local Python 3.12 or 3.13")
	}
	s, cfg, cleanup := newSetupTestServer(t, "test-token")
	defer cleanup()
	s.setup.assets = nil
	pkg := filepath.Join(cfg.EngineDir, "prism_t_engine")
	if err := os.MkdirAll(pkg, 0755); err != nil {
		t.Fatal(err)
	}
	// This fixture controls the candidate runtime. Wheel transfer is exercised by test_setup_runtime.py.
	const fixture = `from pathlib import Path
import sysconfig
site=Path(sysconfig.get_path("purelib"))
for name in ["torch","onnxruntime","rapidocr_onnxruntime"]:
    (site/(name+".py")).touch()
(site/"prism_t_engine").mkdir(exist_ok=True)
(site/"prism_t_engine"/"app.py").write_text("app = object()")
`
	if err := os.WriteFile(filepath.Join(pkg, "setup_runtime.py"), []byte(fixture), 0644); err != nil {
		t.Fatal(err)
	}
	req := SetupInstallRequest{Profile: "cuda"}
	run := func(activate func(context.Context, bool) error) SetupStatus {
		t.Helper()
		_, err := s.setup.StartInstall(req, cfg, activate)
		if err != nil {
			t.Fatal(err)
		}
		s.setup.mu.Lock()
		done := s.setup.done
		s.setup.mu.Unlock()
		if done != nil {
			select {
			case <-done:
			case <-time.After(30 * time.Second):
				t.Fatal("setup did not finish")
			}
		}
		return s.setup.Status(cfg)
	}
	first := run(func(context.Context, bool) error { return errors.New("test health probe failed") })
	if first.RuntimeProfile != "cpu" || first.ErrorCode != "engine_unavailable" || first.Ready {
		t.Fatalf("failed switch: %+v", first)
	}
	marker := filepath.Join(cfg.DataDir, "runtime", "profiles", "cuda", "retained-on-retry")
	if err := os.WriteFile(marker, []byte("retained"), 0600); err != nil {
		t.Fatal(err)
	}
	second := run(func(context.Context, bool) error { return nil })
	if !second.Ready || second.RuntimeProfile != "cuda" {
		t.Fatalf("successful retry: %+v", second)
	}
	if _, err := os.Stat(marker); err != nil {
		t.Fatal("retry cleared the candidate venv", err)
	}
}

func TestStartupHTTPDoesNotRepeatModelInspection(t *testing.T) {
	s, _, cleanup := newSetupTestServer(t, "test-token")
	defer cleanup()
	checking, release := make(chan struct{}), make(chan struct{})
	var calls atomic.Int32
	s.setup.detectCUDFn = func() bool {
		if calls.Add(1) == 1 {
			close(checking)
			<-release
		}
		return false
	}
	s.StartPreparedEngine(context.Background())
	defer s.StopSetup(context.Background())
	defer close(release)
	select {
	case <-checking:
	case <-time.After(4 * time.Second):
		t.Fatal("inspection never started")
	}
	for _, path := range []string{"/api/v1/setup/status", "/api/v1/health"} {
		r := httptest.NewRecorder()
		s.Handler().ServeHTTP(r, httptest.NewRequest("GET", path, nil))
		if r.Code != 200 || calls.Load() != 1 {
			t.Fatalf("%s: status %d, inspections %d", path, r.Code, calls.Load())
		}
		if path == "/api/v1/setup/status" {
			var status SetupStatus
			if err := json.Unmarshal(r.Body.Bytes(), &status); err != nil || !status.Installing || status.Ready || status.Stage != "starting_engine" {
				t.Fatalf("invalid startup snapshot: %s", r.Body)
			}
		}
	}
}

func TestColdStartControlPlaneServesSetupWhileEngineProbeIsPending(t *testing.T) {
	s, cfg, cleanup := newSetupTestServer(t, "test-token")
	defer cleanup()
	checking := make(chan struct{})
	operator := httptest.NewServer(http.HandlerFunc(func(_ http.ResponseWriter, r *http.Request) {
		close(checking)
		<-r.Context().Done()
	}))
	defer operator.Close()
	s.client = engine.NewClient(operator.URL)
	s.SetSupervisor(engine.NewDeferredSupervisor(s.client))
	s.StartPreparedEngine(context.Background())
	defer s.StopSetup(context.Background())
	select {
	case <-checking:
	case <-time.After(4 * time.Second):
		t.Fatal("engine probe was not started")
	}
	res := httptest.NewRecorder()
	s.Handler().ServeHTTP(res, httptest.NewRequest("GET", "/api/v1/setup/status", nil))
	if res.Code != http.StatusOK {
		t.Fatal(res.Code, res.Body.String())
	}
	if st := s.setup.Status(cfg); !st.Installing || st.Stage != "starting_engine" || st.ProgressKnown {
		t.Fatalf("unexpected probe status: %+v", st)
	}
	s.StopSetup(context.Background())
	if st := s.setup.Status(cfg); st.Installing || st.Ready {
		t.Fatalf("unexpected status after cancel: %+v", st)
	}
}

func TestCanceledSetupRetainsOwnershipUntilItsWorkerExits(t *testing.T) {
	s, cfg, cleanup := newSetupTestServer(t, "test-token")
	defer cleanup()
	s.setup.assets = nil
	started, draining, release := make(chan struct{}), make(chan struct{}), make(chan struct{})
	req := SetupInstallRequest{Profile: "auto"}
	_, err := s.setup.StartInstall(req, cfg, func(ctx context.Context, _ bool) error {
		close(started)
		<-ctx.Done()
		close(draining)
		<-release
		return ctx.Err()
	})
	if err != nil {
		t.Fatal(err)
	}
	<-started
	completed := make(chan struct{})
	go func() { s.StopSetup(context.Background()); close(completed) }()
	<-draining
	_, err = s.setup.StartInstall(req, cfg, nil)
	close(release)
	<-completed
	if err != errSetupBusy {
		t.Fatalf("allowed overlapping setup while worker was releasing files: %v", err)
	}
	if st := s.setup.Status(cfg); st.Stage != "canceled" || st.Installing {
		t.Fatalf("unexpected finished status: %+v", st)
	}
}

func TestSetupDoesNotClaimSuccessForAnEmptyPlanOrFailedActivation(t *testing.T) {
	s, cfg, cleanup := newSetupTestServer(t, "setup-test-token")
	defer cleanup()
	no := false
	if _, err := s.setup.StartInstall(SetupInstallRequest{InstallRuntime: &no, DownloadModels: &no}, cfg, nil); err == nil {
		t.Fatal("empty install request accepted")
	}
	s.setup.assets = nil
	s.setup.setRunState(s.setup.runSeq, "failed", "activation failed", -1, "health probe timeout")
	if st := s.setup.Status(cfg); st.Ready || st.Stage != "failed" {
		t.Fatalf("failed activation reported as ready: %+v", st)
	}
}
