package server

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"runtime"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"prism-t/internal/config"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

func newSetupTestServer(t *testing.T, adminToken string) (*Server, config.Config, func()) {
	t.Helper()
	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.ModelsDir = filepath.Join(cfg.DataDir, "models")
	cfg.EngineDir = t.TempDir()
	cfg.DBPath = filepath.Join(cfg.DataDir, "setup_cancel_test.db")
	cfg.AdminToken = adminToken
	cfg.ProxyURL = ""

	pyRel := filepath.Join("bin", "python")
	if runtime.GOOS == "windows" {
		pyRel = filepath.Join("Scripts", "python.exe")
	}
	stubPy := filepath.Join(cfg.DataDir, "runtime", "profiles", "cpu", pyRel)
	if err := os.MkdirAll(filepath.Dir(stubPy), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(stubPy, []byte("stub"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(cfg.DataDir, "runtime", "active-profile"), []byte("cpu\n"), 0o644); err != nil {
		t.Fatal(err)
	}

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	engClient := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	return srv, cfg, func() { _ = st.Close() }
}

func TestSetupCancelEndpointCancelsActiveInstallCleanly(t *testing.T) {
	reqStarted := make(chan struct{}, 1)
	reqCanceled := make(chan struct{}, 1)
	var serveFast atomic.Bool

	fastPayload := []byte("prism-t-resumed-model-weights-v2")
	fastSum := sha256.Sum256(fastPayload)
	fastDigest := hex.EncodeToString(fastSum[:])

	assetSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if serveFast.Load() {
			w.Header().Set("Content-Length", fmt.Sprintf("%d", len(fastPayload)))
			_, _ = w.Write(fastPayload)
			return
		}
		w.Header().Set("Content-Length", "104857600")
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte("partial-header"))
		if fl, ok := w.(http.Flusher); ok {
			fl.Flush()
		}
		select {
		case reqStarted <- struct{}{}:
		default:
		}
		<-r.Context().Done()
		select {
		case reqCanceled <- struct{}{}:
		default:
		}
	}))
	defer assetSrv.Close()

	srv, cfg, cleanup := newSetupTestServer(t, "cancel-token-123456")
	defer cleanup()
	srv.setup.assets = []ModelAssetSpec{
		{
			Name:     "slow_model",
			Label:    "Slow Test Model",
			Filename: "slow_model.onnx",
			URL:      assetSrv.URL + "/slow.onnx",
			SHA256:   fastDigest,
		},
	}

	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	// 1. Unauthenticated cancel returns 401.
	unauthResp, err := http.Post(ts.URL+"/api/v1/setup/cancel", "application/json", nil)
	if err != nil {
		t.Fatal(err)
	}
	unauthResp.Body.Close()
	if unauthResp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("expected 401 for unauthenticated setup cancel, got %d", unauthResp.StatusCode)
	}

	// 2. Invalid mirror returns 400.
	badMirrorReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/setup/install", strings.NewReader(`{"profile":"cpu","mirror":"mars"}`))
	badMirrorReq.Header.Set("Content-Type", "application/json")
	badMirrorReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	badMirrorResp, err := http.DefaultClient.Do(badMirrorReq)
	if err != nil {
		t.Fatal(err)
	}
	badMirrorResp.Body.Close()
	if badMirrorResp.StatusCode != http.StatusBadRequest {
		t.Fatalf("expected 400 for invalid mirror, got %d", badMirrorResp.StatusCode)
	}

	// 3. Start blocking model download.
	instReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/setup/install", strings.NewReader(`{"profile":"cpu","mirror":"official","install_runtime":false,"download_models":true}`))
	instReq.Header.Set("Content-Type", "application/json")
	instReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	instResp, err := http.DefaultClient.Do(instReq)
	if err != nil {
		t.Fatal(err)
	}
	instResp.Body.Close()
	if instResp.StatusCode != http.StatusAccepted {
		t.Fatalf("expected 202 from setup install, got %d", instResp.StatusCode)
	}

	select {
	case <-reqStarted:
	case <-time.After(3 * time.Second):
		t.Fatal("timed out waiting for active download request to start")
	}

	// 4. Cancel active install via POST /api/v1/setup/cancel.
	cancelReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/setup/cancel", nil)
	cancelReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	cancelResp, err := http.DefaultClient.Do(cancelReq)
	if err != nil {
		t.Fatal(err)
	}
	var canceledStatus SetupStatus
	_ = json.NewDecoder(cancelResp.Body).Decode(&canceledStatus)
	cancelResp.Body.Close()
	if cancelResp.StatusCode != http.StatusOK {
		t.Fatalf("expected 200 from setup cancel, got %d", cancelResp.StatusCode)
	}
	if canceledStatus.Stage != "canceled" || canceledStatus.Installing || canceledStatus.Error != "" {
		t.Fatalf("unexpected canceled status: %+v", canceledStatus)
	}
	if canceledStatus.Message != setupCanceledMessage {
		t.Fatalf("unexpected canceled message: got %q, want %q", canceledStatus.Message, setupCanceledMessage)
	}

	// 5. Underlying HTTP download context must be canceled promptly.
	select {
	case <-reqCanceled:
	case <-time.After(3 * time.Second):
		t.Fatal("timed out waiting for canceled download request to abort")
	}

	// 6. Status must stay "canceled" with empty error after background goroutine unwinds.
	time.Sleep(100 * time.Millisecond)
	pollResp, err := http.Get(ts.URL + "/api/v1/setup/status")
	if err != nil {
		t.Fatal(err)
	}
	var polled SetupStatus
	_ = json.NewDecoder(pollResp.Body).Decode(&polled)
	pollResp.Body.Close()
	if polled.Stage != "canceled" || polled.Installing || polled.Error != "" {
		t.Fatalf("background goroutine overwrote canceled status: %+v", polled)
	}

	// 7. Retrying install after cancel must succeed cleanly.
	serveFast.Store(true)
	retryReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/setup/install", strings.NewReader(`{"profile":"cpu","mirror":"cn","install_runtime":false,"download_models":true}`))
	retryReq.Header.Set("Content-Type", "application/json")
	retryReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	retryResp, err := http.DefaultClient.Do(retryReq)
	if err != nil {
		t.Fatal(err)
	}
	retryResp.Body.Close()
	if retryResp.StatusCode != http.StatusAccepted {
		t.Fatalf("expected 202 from retry install, got %d", retryResp.StatusCode)
	}

	deadline := time.Now().Add(5 * time.Second)
	var finalStatus SetupStatus
	for time.Now().Before(deadline) {
		r, gErr := http.Get(ts.URL + "/api/v1/setup/status")
		if gErr != nil {
			t.Fatal(gErr)
		}
		_ = json.NewDecoder(r.Body).Decode(&finalStatus)
		r.Body.Close()
		if !finalStatus.Installing {
			break
		}
		time.Sleep(25 * time.Millisecond)
	}
	if !finalStatus.Ready || finalStatus.Stage != "ready" || finalStatus.Error != "" {
		t.Fatalf("expected ready after retry install, got %+v", finalStatus)
	}
}

type roundTripFunc func(*http.Request) (*http.Response, error)

func (f roundTripFunc) RoundTrip(r *http.Request) (*http.Response, error) {
	return f(r)
}

func TestSetupMirrorURLResolutionAndFallback(t *testing.T) {
	t.Setenv("PRISM_T_PYTORCH_INDEX_URL", "")

	// Mirror normalization.
	if m, err := normalizeSetupMirror(""); err != nil || m != "official" {
		t.Fatalf("empty mirror: got (%q, %v), want (official, nil)", m, err)
	}
	if m, err := normalizeSetupMirror("official"); err != nil || m != "official" {
		t.Fatalf("official mirror: got (%q, %v), want (official, nil)", m, err)
	}
	if m, err := normalizeSetupMirror("CN"); err != nil || m != "cn" {
		t.Fatalf("CN mirror: got (%q, %v), want (cn, nil)", m, err)
	}
	if _, err := normalizeSetupMirror("invalid"); err == nil {
		t.Fatalf("expected error for invalid mirror")
	}

	// PyPI index args.

	// PyTorch wheel index URLs.
	cases := []struct {
		profile string
		mirror  string
		want    string
	}{
		{"cuda", "official", "https://download.pytorch.org/whl/cu128"},
		{"cpu", "official", "https://download.pytorch.org/whl/cpu"},
		{"cuda", "cn", "https://mirrors.nju.edu.cn/pytorch/whl/cu128"},
		{"cpu", "cn", "https://mirrors.nju.edu.cn/pytorch/whl/cpu"},
	}
	for _, tc := range cases {
		if got := resolvePyTorchIndexURL(tc.profile, tc.mirror); got != tc.want {
			t.Fatalf("resolvePyTorchIndexURL(%q, %q) = %q, want %q", tc.profile, tc.mirror, got, tc.want)
		}
	}

	// Env override takes precedence over mirror selection.
	t.Setenv("PRISM_T_PYTORCH_INDEX_URL", "https://custom.internal/pytorch/cu128")
	if got := resolvePyTorchIndexURL("cuda", "cn"); got != "https://custom.internal/pytorch/cu128" {
		t.Fatalf("env override ignored: got %q", got)
	}

	// Model URL rewriting for HuggingFace assets in CN mode.
	hfURL := "https://huggingface.co/muscgab/manga-ocr-nar-small/resolve/abc/model.onnx"
	ghURL := "https://github.com/Sanster/models/releases/download/v1/lama.pt"

	wantCNHF := []string{
		"https://hf-mirror.com/muscgab/manga-ocr-nar-small/resolve/abc/model.onnx",
		hfURL,
	}
	if got := resolveModelAssetURLs(hfURL, "cn"); !reflect.DeepEqual(got, wantCNHF) {
		t.Fatalf("cn HF URLs: got %v, want %v", got, wantCNHF)
	}
	if got := resolveModelAssetURLs(hfURL, "official"); !reflect.DeepEqual(got, []string{hfURL}) {
		t.Fatalf("official HF URLs: got %v, want [%s]", got, hfURL)
	}
	if got := resolveModelAssetURLs(ghURL, "cn"); !reflect.DeepEqual(got, []string{ghURL}) {
		t.Fatalf("cn GitHub URLs should remain unchanged: got %v", got)
	}

	// Verify automatic fallback from failing hf-mirror.com back to official huggingface.co.
	payload := []byte("verified-hf-fallback-weights")
	digestBytes := sha256.Sum256(payload)
	digest := hex.EncodeToString(digestBytes[:])

	var visited []string
	mockClient := &http.Client{
		Transport: roundTripFunc(func(r *http.Request) (*http.Response, error) {
			visited = append(visited, r.URL.String())
			if r.URL.Host == "hf-mirror.com" {
				return &http.Response{
					StatusCode: http.StatusBadGateway,
					Body:       io.NopCloser(strings.NewReader("mirror unavailable")),
					Header:     make(http.Header),
				}, nil
			}
			return &http.Response{
				StatusCode:    http.StatusOK,
				ContentLength: int64(len(payload)),
				Body:          io.NopCloser(bytes.NewReader(payload)),
				Header:        make(http.Header),
			}, nil
		}),
	}

	target := filepath.Join(t.TempDir(), "model.onnx")
	err := downloadAssetWithMirrors(context.Background(), mockClient, ModelAssetSpec{
		Name:     "source_ocr",
		Label:    "Manga OCR",
		Filename: "model.onnx",
		URL:      hfURL,
		SHA256:   digest,
	}, "cn", target, nil)
	if err != nil {
		t.Fatalf("expected fallback download to succeed, got %v", err)
	}
	if !reflect.DeepEqual(visited, wantCNHF) {
		t.Fatalf("expected mirror then official fallback attempts %v, got %v", wantCNHF, visited)
	}
	gotBytes, err := os.ReadFile(target)
	if err != nil || !bytes.Equal(gotBytes, payload) {
		t.Fatalf("downloaded file mismatch: err=%v len=%d", err, len(gotBytes))
	}
}

func TestSetupProgressFormattingAndClamping(t *testing.T) {
	// Byte size formatting.
	if got := formatByteSize(512); got != "512 B" {
		t.Fatalf("formatByteSize(512) = %q, want 512 B", got)
	}
	if got := formatByteSize(24 * 1024); got != "24 KB" {
		t.Fatalf("formatByteSize(24KB) = %q, want 24 KB", got)
	}
	if got := formatByteSize((842 * 1024 * 1024) / 10); got != "84.2 MB" {
		t.Fatalf("formatByteSize(84.2MB) = %q, want 84.2 MB", got)
	}
	onePointZeroThreeGB := uint64((103 * 1024 * 1024 * 1024) / 100)
	if got := formatByteSize(onePointZeroThreeGB); got != "1.03 GB" {
		t.Fatalf("formatByteSize(1.03GB) = %q, want 1.03 GB", got)
	}

	if got := formatModelDownloadMessage("模型", 1, 2, 512, 1024); got != "正在下载 模型 (1/2) · 512 B / 1 KB" {
		t.Fatal(got)
	}
	if got := formatModelDownloadMessage("模型", 1, 2, 512, -1); got != "正在下载 模型 (1/2) · 512 B" {
		t.Fatal(got)
	}
}

func TestSetupWindowsProcessTreeAndCancellation(t *testing.T) {
	if runtime.GOOS != "windows" {
		t.Skip("Windows Job Object and Process I/O counters are Windows-only")
	}

	cmd := exec.Command("cmd.exe", "/C", fmt.Sprintf("echo prism-t-probe > %q && ping -n 30 127.0.0.1 >nul", filepath.Join(t.TempDir(), "child.txt")))
	engine.HideCommandWindow(cmd)
	if err := cmd.Start(); err != nil {
		t.Fatalf("start child process: %v", err)
	}
	tree, err := attachSetupProcessTree(cmd.Process)
	if err != nil {
		_ = cmd.Process.Kill()
		_, _ = cmd.Process.Wait()
		t.Fatalf("attachSetupProcessTree failed: %v", err)
	}

	// Closing tree must terminate cmd.exe + ping.exe immediately (well under 3s, not 30s).
	tree.Close()
	tree.Close() // idempotent double-close check

	waitCh := make(chan error, 1)
	go func() {
		waitCh <- cmd.Wait()
	}()
	select {
	case waitErr := <-waitCh:
		if waitErr == nil {
			t.Fatalf("expected non-nil exit error after TerminateJobObject")
		}
	case <-time.After(3 * time.Second):
		_ = cmd.Process.Kill()
		t.Fatalf("child process tree did not terminate promptly after setupProcessTree.Close()")
	}

	// 3. runSetupCommand streams live 1s progress ticks & aborts immediately on context cancellation via Job Object cleanup.
	ctx, cancel := context.WithCancel(context.Background())
	var tickCount atomic.Int32
	var seenLine atomic.Value
	runErr := runSetupCommand(
		ctx,
		"cmd.exe",
		t.TempDir(),
		"",
		[]string{"/C", "echo Downloading torch-2.9.0 && ping -n 30 127.0.0.1 >nul"},
		func(elapsed time.Duration, lastLine string) {
			if elapsed > 0 {
				tickCount.Add(1)
			}
			if lastLine != "" {
				seenLine.Store(lastLine)
			}
			cancel()
		},
	)
	if !errors.Is(runErr, context.Canceled) {
		t.Fatalf("expected context.Canceled from runSetupCommand, got %v", runErr)
	}
	if tickCount.Load() < 1 {
		t.Fatalf("expected at least 1 live progress tick, got %d", tickCount.Load())
	}
	if gotLine, _ := seenLine.Load().(string); !strings.Contains(gotLine, "Downloading torch-2.9.0") {
		t.Fatalf("expected streamed lastLine to contain 'Downloading torch-2.9.0', got %q", gotLine)
	}
}
