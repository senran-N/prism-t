package server

import (
	"archive/zip"
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"image"
	"image/color"
	"image/png"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
	"prism-t/internal/version"
)

func encodeNRGBAPNG(t *testing.T, im *image.NRGBA) []byte {
	t.Helper()
	var buf bytes.Buffer
	if err := png.Encode(&buf, im); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

func TestCompareSemVerAndUpdateCheckEndpoint(t *testing.T) {
	if CompareSemVer("0.1.0", "0.1.0") != 0 {
		t.Fatalf("expected 0.1.0 == 0.1.0")
	}
	if !HasNewerVersion("0.1.0", "v0.2.0") || !HasNewerVersion("0.1.0", "0.1.1") || !HasNewerVersion("0.1.0-rc.1", "0.1.0") {
		t.Fatalf("expected newer versions to return true")
	}
	if HasNewerVersion("0.1.0", "0.1.0") || HasNewerVersion("0.2.0", "v0.1.9") || HasNewerVersion("0.2.0", "0.2.0-beta.1") {
		t.Fatalf("expected equal/older/prerelease versions to return false")
	}

	var mode atomic.Int32 // 0=newer, 1=same, 2=404
	ghSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch mode.Load() {
		case 0:
			w.Header().Set("Content-Type", "application/json")
			_ = json.NewEncoder(w).Encode(map[string]any{
				"tag_name": "v9.9.9",
				"html_url": "https://github.com/senran-N/prism-t/releases/tag/v9.9.9",
				"body":     "Release notes v9.9.9",
			})
		case 1:
			w.Header().Set("Content-Type", "application/json")
			_ = json.NewEncoder(w).Encode(map[string]any{
				"tag_name": "v" + version.Version,
				"html_url": "https://github.com/senran-N/prism-t/releases/tag/v" + version.Version,
				"body":     "Current release",
			})
		default:
			http.NotFound(w, r)
		}
	}))
	defer ghSrv.Close()

	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.ModelsDir = filepath.Join(cfg.DataDir, "models")
	cfg.DBPath = filepath.Join(cfg.DataDir, "test.db")
	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	engClient := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	srv.setup.updateAPI = ghSrv.URL
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	// 1. Newer release available
	resp, err := http.Get(ts.URL + "/api/v1/update/check")
	if err != nil {
		t.Fatal(err)
	}
	var out UpdateCheckResult
	_ = json.NewDecoder(resp.Body).Decode(&out)
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK || !out.HasUpdate || out.LatestVersion != "9.9.9" || out.ReleaseNotes != "Release notes v9.9.9" {
		t.Fatalf("unexpected update check response (newer): status=%d out=%+v", resp.StatusCode, out)
	}

	// 2. Current version already latest
	mode.Store(1)
	resp, err = http.Get(ts.URL + "/api/v1/update/check")
	if err != nil {
		t.Fatal(err)
	}
	out = UpdateCheckResult{}
	_ = json.NewDecoder(resp.Body).Decode(&out)
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK || out.HasUpdate || out.LatestVersion != version.Version {
		t.Fatalf("unexpected update check response (same): status=%d out=%+v", resp.StatusCode, out)
	}

	// 3. 404 from GitHub must still return 200 with has_update=false and releases URL fallback
	mode.Store(2)
	resp, err = http.Get(ts.URL + "/api/v1/update/check")
	if err != nil {
		t.Fatal(err)
	}
	out = UpdateCheckResult{}
	_ = json.NewDecoder(resp.Body).Decode(&out)
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK || out.HasUpdate || out.ReleaseURL != version.ReleasesURL || out.Error == "" {
		t.Fatalf("unexpected update check response (404): status=%d out=%+v", resp.StatusCode, out)
	}

	// 4. Offline/unreachable server must still return 200 with error field (never 500)
	srv.setup.updateAPI = "http://127.0.0.1:1/unreachable"
	resp, err = http.Get(ts.URL + "/api/v1/update/check")
	if err != nil {
		t.Fatal(err)
	}
	out = UpdateCheckResult{}
	_ = json.NewDecoder(resp.Body).Decode(&out)
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK || out.HasUpdate || out.ReleaseURL != version.ReleasesURL || out.Error == "" {
		t.Fatalf("unexpected update check response (offline): status=%d out=%+v", resp.StatusCode, out)
	}
}

func TestSetupStatusDownloadSHA256AndHealthMetadata(t *testing.T) {
	goodPayload := []byte("prism-t-test-model-weights-v1")
	sum := sha256.Sum256(goodPayload)
	goodDigest := hex.EncodeToString(sum[:])

	assetSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/good.onnx":
			w.Header().Set("Content-Length", "29")
			_, _ = w.Write(goodPayload)
		case "/corrupt.onnx":
			_, _ = w.Write([]byte("tampered-bytes"))
		default:
			http.NotFound(w, r)
		}
	}))
	defer assetSrv.Close()

	// Verify DownloadAndVerifyAsset rejects bad SHA-256 without leaving corrupt target or .download file
	badTarget := filepath.Join(t.TempDir(), "sub", "bad.onnx")
	badErr := DownloadAndVerifyAsset(context.Background(), assetSrv.Client(), ModelAssetSpec{
		Name:     "bad_model",
		Filename: "sub/bad.onnx",
		URL:      assetSrv.URL + "/corrupt.onnx",
		SHA256:   goodDigest,
	}, badTarget, nil)
	if badErr == nil || !strings.Contains(badErr.Error(), "sha256 mismatch") {
		t.Fatalf("expected sha256 mismatch error, got %v", badErr)
	}
	if _, statErr := os.Stat(badTarget); !os.IsNotExist(statErr) {
		t.Fatalf("corrupt target file must not exist after failed SHA-256 check")
	}
	if _, statErr := os.Stat(badTarget + ".download"); !os.IsNotExist(statErr) {
		t.Fatalf("temporary .download file must be cleaned up on failure")
	}

	// Setup server with isolated DataDir/ModelsDir and stub installed runtime python
	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.ModelsDir = filepath.Join(cfg.DataDir, "models")
	cfg.EngineDir = t.TempDir()
	cfg.DBPath = filepath.Join(cfg.DataDir, "setup_test.db")
	cfg.AdminToken = "setup-token-123456"
	cfg.ProxyURL = "http://127.0.0.1:7890"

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
	defer st.Close()

	engClient := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	srv.setup.assets = []ModelAssetSpec{
		{
			Name:     "test_model",
			Label:    "Test Model",
			Filename: "nested/good.onnx",
			URL:      assetSrv.URL + "/good.onnx",
			SHA256:   goodDigest,
		},
	}
	// Clear proxy on server config before downloading from local httptest server
	noProxyCfg := cfg
	noProxyCfg.ProxyURL = ""
	srv.setConfig(noProxyCfg)

	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	// 1. Initial status reports missing model and ready=false
	stResp, err := http.Get(ts.URL + "/api/v1/setup/status")
	if err != nil {
		t.Fatal(err)
	}
	var initStatus SetupStatus
	_ = json.NewDecoder(stResp.Body).Decode(&initStatus)
	stResp.Body.Close()
	if stResp.StatusCode != http.StatusOK || initStatus.Ready || !initStatus.RuntimeReady ||
		initStatus.RuntimeProfile != "cpu" || len(initStatus.MissingModels) != 1 || initStatus.MissingModels[0] != "test_model" {
		t.Fatalf("unexpected initial setup status: %+v", initStatus)
	}

	// 2. /api/v1/health exposes version, repo_url, releases_url, setup_required=true, proxy_url
	srv.setConfig(cfg)
	hResp, err := http.Get(ts.URL + "/api/v1/health")
	if err != nil {
		t.Fatal(err)
	}
	var healthOut map[string]any
	_ = json.NewDecoder(hResp.Body).Decode(&healthOut)
	hResp.Body.Close()
	if healthOut["version"] != version.Version || healthOut["repo_url"] != version.RepoURL ||
		healthOut["releases_url"] != version.ReleasesURL || healthOut["setup_required"] != true ||
		healthOut["proxy_url"] != "http://127.0.0.1:7890" {
		t.Fatalf("unexpected /api/v1/health release fields: %+v", healthOut)
	}
	srv.setConfig(noProxyCfg)

	// 3. POST /api/v1/setup/install requires auth
	unauthResp, err := http.Post(ts.URL+"/api/v1/setup/install", "application/json", strings.NewReader(`{}`))
	if err != nil {
		t.Fatal(err)
	}
	unauthResp.Body.Close()
	if unauthResp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("expected 401 for unauthenticated setup install, got %d", unauthResp.StatusCode)
	}

	// 4. Authenticated install downloads model, verifies SHA-256, writes provenance, transitions ready=true
	instReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/setup/install", strings.NewReader(`{"profile":"cpu","install_runtime":false,"download_models":true}`))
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
	if !finalStatus.Ready || finalStatus.Error != "" || len(finalStatus.MissingModels) != 0 {
		t.Fatalf("expected setup ready after install, got %+v", finalStatus)
	}

	provPath := filepath.Join(cfg.ModelsDir, "nested", "good.onnx.provenance.json")
	provBytes, err := os.ReadFile(provPath)
	if err != nil {
		t.Fatalf("expected provenance file at %s: %v", provPath, err)
	}
	if !strings.Contains(string(provBytes), goodDigest) {
		t.Fatalf("provenance missing expected sha256 %s: %s", goodDigest, string(provBytes))
	}
}

func TestDeletePersonaGlossaryRelationEndpoints(t *testing.T) {
	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.ModelsDir = filepath.Join(cfg.DataDir, "models")
	cfg.DBPath = filepath.Join(cfg.DataDir, "personas_delete.db")
	cfg.AdminToken = "persona-token-123456"

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "Persona Delete Work", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	if err := st.UpsertGlossaryTerm(ctx, store.GlossaryTerm{
		WorkID:     work.ID,
		SourceTerm: "霊圧",
		TargetTerm: "灵压",
	}); err != nil {
		t.Fatal(err)
	}
	terms, err := st.ListGlossary(ctx, work.ID)
	if err != nil || len(terms) != 1 {
		t.Fatalf("expected 1 glossary term, got %+v err=%v", terms, err)
	}
	c1, err := st.UpsertCharacter(ctx, store.Character{WorkID: work.ID, NameRaw: "一護", NameTarget: "一护"})
	if err != nil {
		t.Fatal(err)
	}
	c2, err := st.UpsertCharacter(ctx, store.Character{WorkID: work.ID, NameRaw: "ルキア", NameTarget: "露琪亚"})
	if err != nil {
		t.Fatal(err)
	}
	if err := st.UpsertRelation(ctx, store.CharacterRelation{
		WorkID:          work.ID,
		FromCharID:      c1,
		ToCharID:        c2,
		HonorificTarget: "露琪亚",
	}); err != nil {
		t.Fatal(err)
	}

	engClient := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	doDelete := func(path string, authed bool) *http.Response {
		req, _ := http.NewRequest(http.MethodDelete, ts.URL+path, nil)
		if authed {
			req.Header.Set("X-Prism-Token", cfg.AdminToken)
		}
		resp, dErr := http.DefaultClient.Do(req)
		if dErr != nil {
			t.Fatal(dErr)
		}
		return resp
	}

	// Auth required
	rUnauth := doDelete("/api/v1/works/1/glossary/1", false)
	rUnauth.Body.Close()
	if rUnauth.StatusCode != http.StatusUnauthorized {
		t.Fatalf("expected 401 without token, got %d", rUnauth.StatusCode)
	}

	// Delete glossary term -> 200, second delete -> 404
	r1 := doDelete("/api/v1/works/1/glossary/1", true)
	r1.Body.Close()
	if r1.StatusCode != http.StatusOK {
		t.Fatalf("expected 200 deleting glossary term, got %d", r1.StatusCode)
	}
	r1Again := doDelete("/api/v1/works/1/glossary/1", true)
	r1Again.Body.Close()
	if r1Again.StatusCode != http.StatusNotFound {
		t.Fatalf("expected 404 deleting already-deleted glossary term, got %d", r1Again.StatusCode)
	}

	// Delete relation via from/to -> 200, second delete via from_char_id/to_char_id -> 404
	rRel := doDelete("/api/v1/works/1/relations?from=1&to=2", true)
	rRel.Body.Close()
	if rRel.StatusCode != http.StatusOK {
		t.Fatalf("expected 200 deleting relation, got %d", rRel.StatusCode)
	}
	rRelAgain := doDelete("/api/v1/works/1/relations?from_char_id=1&to_char_id=2", true)
	rRelAgain.Body.Close()
	if rRelAgain.StatusCode != http.StatusNotFound {
		t.Fatalf("expected 404 deleting already-deleted relation, got %d", rRelAgain.StatusCode)
	}

	// Delete character -> 200, verify remaining personas
	rChar := doDelete("/api/v1/works/1/characters/2", true)
	rChar.Body.Close()
	if rChar.StatusCode != http.StatusOK {
		t.Fatalf("expected 200 deleting character, got %d", rChar.StatusCode)
	}

	pResp, err := http.Get(ts.URL + "/api/v1/works/1/personas")
	if err != nil {
		t.Fatal(err)
	}
	var personas struct {
		Characters []store.Character         `json:"characters"`
		Relations  []store.CharacterRelation `json:"relations"`
		Glossary   []store.GlossaryTerm      `json:"glossary"`
	}
	_ = json.NewDecoder(pResp.Body).Decode(&personas)
	pResp.Body.Close()
	if len(personas.Glossary) != 0 || len(personas.Relations) != 0 || len(personas.Characters) != 1 || personas.Characters[0].ID != c1 {
		t.Fatalf("unexpected personas after deletions: %+v", personas)
	}
}

func TestGetPageCleanPlatePreservesLInfZeroOutsideMask(t *testing.T) {
	// Raw image: unique gradient so any unintended pixel change is immediately caught
	W, H := 40, 40
	rawImg := image.NewNRGBA(image.Rect(0, 0, W, H))
	for y := 0; y < H; y++ {
		for x := 0; x < W; x++ {
			rawImg.SetNRGBA(x, y, color.NRGBA{R: uint8(10 + x*5), G: uint8(20 + y*5), B: uint8((x + y) * 3), A: 255})
		}
	}
	rawPNG := encodeNRGBAPNG(t, rawImg)

	// ROI [10, 10, 12, 12]: clean_z0 is solid (240, 235, 230), stroke_alpha is active on inner [2..9, 2..9],
	// z2 occluder protects [4..5, 4..5], rendered_z1 is bright red (255, 0, 0) which MUST NOT appear in /clean!
	rw, rh := 12, 12
	z0Img := image.NewNRGBA(image.Rect(0, 0, rw, rh))
	alphaImg := image.NewNRGBA(image.Rect(0, 0, rw, rh))
	z2Img := image.NewNRGBA(image.Rect(0, 0, rw, rh))
	z1Img := image.NewNRGBA(image.Rect(0, 0, rw, rh))
	for y := 0; y < rh; y++ {
		for x := 0; x < rw; x++ {
			z0Img.SetNRGBA(x, y, color.NRGBA{R: 240, G: 235, B: 230, A: 255})
			if x >= 2 && x <= 9 && y >= 2 && y <= 9 {
				alphaImg.SetNRGBA(x, y, color.NRGBA{R: 255, G: 255, B: 255, A: 255})
			} else {
				alphaImg.SetNRGBA(x, y, color.NRGBA{R: 0, G: 0, B: 0, A: 255})
			}
			if x >= 4 && x <= 5 && y >= 4 && y <= 5 {
				z2Img.SetNRGBA(x, y, color.NRGBA{R: 255, G: 255, B: 255, A: 255})
			} else {
				z2Img.SetNRGBA(x, y, color.NRGBA{R: 0, G: 0, B: 0, A: 255})
			}
			z1Img.SetNRGBA(x, y, color.NRGBA{R: 255, G: 0, B: 0, A: 255})
		}
	}

	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.ModelsDir = filepath.Join(cfg.DataDir, "models")
	cfg.DBPath = filepath.Join(cfg.DataDir, "clean_test.db")
	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "Clean Plate Work", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	pageDOM := dom.PageDOM{
		SchemaVersion: 1,
		Width:         W,
		Height:        H,
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{
				ID:         "n1",
				BBox:       []int{10, 10, rw, rh},
				TargetText: "译文",
				Patches: dom.PatchLayers{
					ROI:               []int{10, 10, rw, rh},
					CleanZ0PNGB64:     base64.StdEncoding.EncodeToString(encodeNRGBAPNG(t, z0Img)),
					StrokeAlphaPNGB64: base64.StdEncoding.EncodeToString(encodeNRGBAPNG(t, alphaImg)),
					Z2OccluderMaskB64: base64.StdEncoding.EncodeToString(encodeNRGBAPNG(t, z2Img)),
					RenderedZ1PNGB64:  base64.StdEncoding.EncodeToString(encodeNRGBAPNG(t, z1Img)),
				},
			},
		},
	}
	pageID, err := st.SavePage(ctx, work.ID, "Ch1", 0, "001.png", "h1", pageDOM, rawPNG, rawPNG, "translated")
	if err != nil {
		t.Fatal(err)
	}
	// Page 2 with no clean patches -> must fall back byte-exact to RawPNG
	page2ID, err := st.SavePage(ctx, work.ID, "Ch1", 1, "002.png", "h2", dom.PageDOM{
		SchemaVersion: 1, Width: W, Height: H, FormatProfile: "manga_rtl",
	}, rawPNG, rawPNG, "translated")
	if err != nil {
		t.Fatal(err)
	}

	engClient := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	// Check page 1 clean plate
	resp, err := http.Get(ts.URL + "/api/v1/pages/1/clean")
	if err != nil {
		t.Fatal(err)
	}
	cleanBytes, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK || resp.Header.Get("Content-Type") != "image/png" {
		t.Fatalf("expected 200 image/png for page %d, got status=%d ct=%q", pageID, resp.StatusCode, resp.Header.Get("Content-Type"))
	}
	decoded, err := decodeNRGBABytes(cleanBytes)
	if err != nil {
		t.Fatal(err)
	}
	for y := 0; y < H; y++ {
		for x := 0; x < W; x++ {
			got := decoded.NRGBAAt(x, y)
			rawPx := rawImg.NRGBAAt(x, y)
			inROI := x >= 10 && x < 10+rw && y >= 10 && y < 10+rh
			inStroke := inROI && (x-10) >= 2 && (x-10) <= 9 && (y-10) >= 2 && (y-10) <= 9
			inZ2 := inROI && (x-10) >= 4 && (x-10) <= 5 && (y-10) >= 4 && (y-10) <= 5

			if inStroke && !inZ2 {
				want := color.NRGBA{R: 240, G: 235, B: 230, A: 255}
				if got != want {
					t.Fatalf("erased pixel (%d,%d) got %+v, want clean Z0 %+v (must have zero Z1 text)", x, y, got, want)
				}
			} else if got != rawPx {
				t.Fatalf("protected pixel (%d,%d) violated L_inf==0: got %+v, want raw %+v", x, y, got, rawPx)
			}
		}
	}

	// Check page 2 fallback returns exact RawPNG bytes
	resp2, err := http.Get(ts.URL + "/api/v1/pages/2/clean")
	if err != nil {
		t.Fatal(err)
	}
	fallbackBytes, _ := io.ReadAll(resp2.Body)
	resp2.Body.Close()
	if resp2.StatusCode != http.StatusOK || !bytes.Equal(fallbackBytes, rawPNG) {
		t.Fatalf("expected page %d without clean patches to fall back byte-exact to RawPNG", page2ID)
	}
}

func TestExportWorkCBZSkipIncomplete(t *testing.T) {
	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.ModelsDir = filepath.Join(cfg.DataDir, "models")
	cfg.DBPath = filepath.Join(cfg.DataDir, "cbz_skip_test.db")
	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	ctx := context.Background()
	samplePNG := makeSmallPNG(32, 32)
	work, err := st.EnsureWork(ctx, "Partial Work", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	// Page 1 completed, Page 2 incomplete/failed
	_, err = st.SavePage(ctx, work.ID, "Ch1", 0, "001.png", "h1", dom.PageDOM{SchemaVersion: 1, Width: 32, Height: 32, FormatProfile: "manga_rtl"}, samplePNG, samplePNG, "translated")
	if err != nil {
		t.Fatal(err)
	}
	_, err = st.SavePage(ctx, work.ID, "Ch1", 1, "002.png", "h2", dom.PageDOM{SchemaVersion: 1, Width: 32, Height: 32, FormatProfile: "manga_rtl"}, samplePNG, []byte{}, "failed")
	if err != nil {
		t.Fatal(err)
	}

	// Work 2 with zero exportable pages
	emptyWork, err := st.EnsureWork(ctx, "All Incomplete Work", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	_, err = st.SavePage(ctx, emptyWork.ID, "Ch1", 0, "001.png", "h3", dom.PageDOM{SchemaVersion: 1, Width: 32, Height: 32, FormatProfile: "manga_rtl"}, samplePNG, []byte{}, "layout_detected")
	if err != nil {
		t.Fatal(err)
	}

	engClient := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	// 1. Without skip_incomplete -> 409 Conflict
	strictResp, err := http.Get(ts.URL + "/api/v1/works/1/export/cbz")
	if err != nil {
		t.Fatal(err)
	}
	strictResp.Body.Close()
	if strictResp.StatusCode != http.StatusConflict {
		t.Fatalf("expected 409 without skip_incomplete, got %d", strictResp.StatusCode)
	}

	// 2. With skip_incomplete=1 -> 200 CBZ containing only page 1 and X-Prism-Skipped-Pages: 1
	skipResp, err := http.Get(ts.URL + "/api/v1/works/1/export/cbz?skip_incomplete=1")
	if err != nil {
		t.Fatal(err)
	}
	cbzBytes, _ := io.ReadAll(skipResp.Body)
	skipResp.Body.Close()
	if skipResp.StatusCode != http.StatusOK {
		t.Fatalf("expected 200 with skip_incomplete=1, got %d: %s", skipResp.StatusCode, string(cbzBytes))
	}
	if skipResp.Header.Get("X-Prism-Skipped-Pages") != "1" {
		t.Fatalf("expected X-Prism-Skipped-Pages=1, got %q", skipResp.Header.Get("X-Prism-Skipped-Pages"))
	}
	if skipResp.Header.Get("X-Prism-Exported-Pages") != "1" || skipResp.Header.Get("X-Prism-Archive-Entries") != "1" || skipResp.ContentLength != int64(len(cbzBytes)) {
		t.Fatalf("wrong export counts or file length: %v", skipResp.Header)
	}
	zr, err := zip.NewReader(bytes.NewReader(cbzBytes), int64(len(cbzBytes)))
	if err != nil {
		t.Fatalf("invalid CBZ zip: %v", err)
	}
	if len(zr.File) != 1 || !strings.Contains(zr.File[0].Name, "001") {
		t.Fatalf("expected 1 completed page in CBZ, got %d entries", len(zr.File))
	}

	// 3. Work with 0 completed pages still returns 409 even with skip_incomplete=1
	zeroResp, err := http.Get(ts.URL + "/api/v1/works/2/export/cbz?skip_incomplete=1")
	if err != nil {
		t.Fatal(err)
	}
	zeroResp.Body.Close()
	if zeroResp.StatusCode != http.StatusConflict {
		t.Fatalf("expected 409 when 0 exportable pages exist, got %d", zeroResp.StatusCode)
	}
}

func TestUpdateSettingsPropagatesProxyToSourceClient(t *testing.T) {
	var proxyHits atomic.Int32
	proxySrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		proxyHits.Add(1)
		w.Header().Set("Content-Type", "image/png")
		_, _ = w.Write(makeSmallPNG(8, 8))
	}))
	defer proxySrv.Close()

	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.ModelsDir = filepath.Join(cfg.DataDir, "models")
	cfg.DBPath = filepath.Join(cfg.DataDir, "proxy_settings.db")
	cfg.AdminToken = "proxy-token-123456"

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	engClient := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	body, _ := json.Marshal(map[string]any{
		"device":    "auto",
		"proxy_url": proxySrv.URL,
	})
	req, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/settings", bytes.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("X-Prism-Token", cfg.AdminToken)
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("expected 200 updating proxy_url, got %d", resp.StatusCode)
	}

	// Fetch a remote cover URL through /api/v1/sources/cover; it must route through proxySrv!
	coverResp, err := http.Get(ts.URL + "/api/v1/sources/cover?url=http://example.invalid/cover.png")
	if err != nil {
		t.Fatal(err)
	}
	coverResp.Body.Close()
	if coverResp.StatusCode != http.StatusOK || proxyHits.Load() < 1 {
		t.Fatalf("expected sourceClient to route via configured proxy, status=%d proxyHits=%d", coverResp.StatusCode, proxyHits.Load())
	}
}
