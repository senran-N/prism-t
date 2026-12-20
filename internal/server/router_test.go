package server

import (
	"archive/zip"
	"bufio"
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"image"
	"image/color"
	"image/png"
	"io"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"reflect"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"golang.org/x/image/bmp"
	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

type testTranslationBackend struct{}

func (testTranslationBackend) OrderSourceLines(_ context.Context, request narrative.SourceNodeRequest, lines []string) (narrative.SourceLineOrder, error) {
	order := make([]int, len(lines))
	for i := range order {
		order[i] = i
	}
	return narrative.SourceLineOrder{ID: request.ID, LineOrder: order, Reason: "explicit server test order"}, nil
}

func (testTranslationBackend) TranscribeNodes(_ context.Context, requests []narrative.SourceNodeRequest) ([]dom.SourceTranscription, error) {
	results := make([]dom.SourceTranscription, len(requests))
	for i, request := range requests {
		isText := false
		order := make([]int, max(1, len(request.SourceLines)))
		for j := range order {
			order[j] = j
		}
		results[i] = dom.SourceTranscription{ID: request.ID, IsText: &isText, LineTexts: make([]string, len(order)), LineOrder: order, Reason: "explicit non-writing source fixture"}
	}
	return results, nil
}

func (testTranslationBackend) PerceivePage(_ context.Context, _ string, nodes []narrative.NodeTranslationRequest) (narrative.PagePerception, error) {
	out := make([]narrative.PerceivedNode, len(nodes))
	order := make([]string, len(nodes))
	for i, n := range nodes {
		src := n.SourceText
		if src == "" {
			src = "テスト"
		}
		out[i] = narrative.PerceivedNode{ID: n.ID, IsText: true, Role: "dialogue", SourceText: src}
		order[i] = n.ID
	}
	return narrative.PagePerception{Nodes: out, ReadingOrder: order}, nil
}

func (testTranslationBackend) PlanChapter(_ context.Context, _ string, _ narrative.ChapterPlanInput) (narrative.ChapterPlan, error) {
	return narrative.ChapterPlan{}, nil
}

func (testTranslationBackend) LocalizeScript(_ context.Context, _ string, input narrative.ScriptLocalizationInput) ([]narrative.ScriptTurnResult, error) {
	res := make([]narrative.ScriptTurnResult, len(input.Nodes))
	for i, n := range input.Nodes {
		res[i] = narrative.ScriptTurnResult{
			ID:             n.ID,
			TargetSegments: []string{"你好", "棱镜！"},
		}
	}
	return res, nil
}

func makeSmallPNG(w, h int) []byte {
	im := image.NewNRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			im.SetNRGBA(x, y, color.NRGBA{R: 250, G: 250, B: 250, A: 255})
		}
	}
	var buf bytes.Buffer
	_ = png.Encode(&buf, im)
	return buf.Bytes()
}

func TestEndToEndRouterTranslateRerenderAndPSDExport(t *testing.T) {
	samplePNG := makeSmallPNG(80, 100)
	sampleB64 := base64.StdEncoding.EncodeToString(samplePNG)
	roiPNG := makeSmallPNG(24, 24)
	roiB64 := base64.StdEncoding.EncodeToString(roiPNG)

	// Local stub engine server matching Python FastAPI wire schema
	engSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/health":
			_ = json.NewEncoder(w).Encode(map[string]string{"status": "ok", "version": "0.1.0", "device": "cpu"})
		case "/v1/check_seam":
			_ = json.NewEncoder(w).Encode(map[string]bool{"needs_stitch": false})
		case "/v1/analyze":
			analysis := engine.AnalyzeResponse{
				CleanPreviewPNGB64: sampleB64,
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         80,
					Height:        100,
					FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{
							ID:            "node_001",
							BBox:          []int{20, 20, 24, 24},
							BubbleKind:    "speech_oval",
							FusionMode:    "clean_interior",
							SourceText:    "こんにちは",
							CharBudgetMin: 2,
							CharBudgetMax: 12,
							Patches: dom.PatchLayers{
								ROI:               []int{20, 20, 24, 24},
								CleanZ0PNGB64:     roiB64,
								StrokeAlphaPNGB64: roiB64,
							},
						},
					},
					Metrics: dom.PageMetrics{BitExactUnmaskedRatio: 1.0, TotalNodes: 1},
				},
			}
			if r.URL.Query().Get("stage") == "layout" {
				json.NewEncoder(w).Encode(engine.DetectLayoutResponse{LayoutToken: "test", DOM: analysis.DOM})
			} else {
				json.NewEncoder(w).Encode(analysis)
			}
		case "/v1/render":
			var rReq engine.RenderRequest
			_ = json.NewDecoder(r.Body).Decode(&rReq)
			for i := range rReq.DOM.Nodes {
				rReq.DOM.Nodes[i].Patches.RenderedZ1PNGB64 = roiB64
			}
			_ = json.NewEncoder(w).Encode(engine.RenderResponse{
				DOM:             rReq.DOM,
				CompositePNGB64: sampleB64,
			})
		}
	}))
	defer engSrv.Close()

	cfg := config.Default()
	cfg.EngineURL = engSrv.URL
	cfg.AdminToken = "secret-test-token-123456"
	cfg.DBPath = filepath.Join(t.TempDir(), "router_test.db")

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	engClient := engine.NewClient(cfg.EngineURL)
	comp := narrative.NewCompilerWithBackend(cfg, testTranslationBackend{})
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	// 1. Unauthorized POST must be rejected (401)
	unauthResp, err := http.Post(ts.URL+"/api/v1/translate", "application/json", nil)
	if err != nil {
		t.Fatal(err)
	}
	unauthResp.Body.Close()
	if unauthResp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("expected 401 unauthorized, got %d", unauthResp.StatusCode)
	}

	// 2. Upload page via multipart POST /api/v1/translate with token
	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	_ = mw.WriteField("work_title", "Prism Test Manga")
	_ = mw.WriteField("chapter_title", "Ch.01")
	part, _ := mw.CreateFormFile("files", "001.png")
	_, _ = part.Write(samplePNG)
	_ = mw.Close()

	req, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/translate", &body)
	req.Header.Set("Content-Type", mw.FormDataContentType())
	req.Header.Set("X-Prism-Token", cfg.AdminToken)
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		rawErr, _ := io.ReadAll(resp.Body)
		t.Fatalf("translate returned %d: %s", resp.StatusCode, string(rawErr))
	}

	// 3. Fetch PageDOM, mutate TargetText, trigger live /rerender, and export multi-layer .psd!
	domResp, err := http.Get(ts.URL + "/api/v1/pages/1/dom")
	if err != nil {
		t.Fatal(err)
	}
	var domPayload struct {
		DOM      dom.PageDOM `json:"dom"`
		Revision string      `json:"revision"`
	}
	_ = json.NewDecoder(domResp.Body).Decode(&domPayload)
	domResp.Body.Close()
	if len(domPayload.DOM.Nodes) != 1 || domPayload.DOM.Nodes[0].TargetText != "你好棱镜！" {
		t.Fatalf("unexpected translated DOM: %+v", domPayload.DOM)
	}

	domPayload.DOM.Nodes[0].TargetText = "精修台词！"
	rerenderBody, _ := json.Marshal(map[string]any{
		"dom":           domPayload.DOM,
		"base_revision": domPayload.Revision,
		"target_lang":   "zh-CN",
		"mark_reviewed": true,
	})
	reReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/pages/1/rerender", bytes.NewReader(rerenderBody))
	reReq.Header.Set("Content-Type", "application/json")
	reReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	reResp, err := http.DefaultClient.Do(reReq)
	if err != nil {
		t.Fatal(err)
	}
	reResp.Body.Close()
	if reResp.StatusCode != http.StatusOK {
		t.Fatalf("rerender status %d", reResp.StatusCode)
	}

	psdResp, err := http.Get(ts.URL + "/api/v1/pages/1/export/psd")
	if err != nil {
		t.Fatal(err)
	}
	psdBytes, _ := io.ReadAll(psdResp.Body)
	psdResp.Body.Close()
	if psdResp.StatusCode != http.StatusOK || len(psdBytes) < 64 || string(psdBytes[:4]) != "8BPS" {
		t.Fatalf("expected valid 8BPS PSD binary, got status=%d len=%d", psdResp.StatusCode, len(psdBytes))
	}
}

func TestSettingsAuthAndTestLLM(t *testing.T) {
	engSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		if r.URL.Path == "/health" {
			_ = json.NewEncoder(w).Encode(map[string]any{
				"status": "ok",
				"device": "auto",
				"hardware": map[string]any{
					"configured_device": "auto",
					"active_device":     "cuda",
					"cuda_available":    true,
					"gpu_name":          "RTX Test",
					"vram_total_mb":     6141,
					"cpu_threads":       16,
					"inference_threads": 8,
				},
			})
		}
	}))
	defer engSrv.Close()

	var llmCalls atomic.Int32
	llmSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		llmCalls.Add(1)
		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = io.WriteString(w, "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"{\\\"ok\\\":true}\"},\"finish_reason\":\"stop\"}]}\n\n")
		_, _ = io.WriteString(w, "data: [DONE]\n\n")
	}))
	defer llmSrv.Close()

	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.DBPath = filepath.Join(cfg.DataDir, "test.db")
	cfg.EngineURL = engSrv.URL
	cfg.AdminToken = "local-token-abcdef123456"

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	engClient := engine.NewClient(cfg.EngineURL)
	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	rootResp, err := http.Get(ts.URL + "/")
	if err != nil {
		t.Fatal(err)
	}
	rootRaw, _ := io.ReadAll(rootResp.Body)
	rootResp.Body.Close()
	if rootResp.StatusCode != http.StatusOK || !strings.HasPrefix(rootResp.Header.Get("Content-Type"), "application/json") {
		t.Fatalf("expected 200 application/json on GET /, got status=%d ct=%q body=%s", rootResp.StatusCode, rootResp.Header.Get("Content-Type"), string(rootRaw))
	}
	var rootInfo map[string]string
	if err := json.Unmarshal(rootRaw, &rootInfo); err != nil {
		t.Fatalf("expected valid JSON on GET /, got err=%v body=%s", err, string(rootRaw))
	}
	if rootInfo["service"] != "Prism-T Control Plane" || rootInfo["api"] != "/api/v1/health" {
		t.Fatalf("unexpected service info on GET /: %+v", rootInfo)
	}
	if strings.Contains(strings.ToLower(string(rootRaw)), "<html") {
		t.Fatalf("GET / must not serve HTML, got: %s", string(rootRaw))
	}

	notFoundResp, err := http.Get(ts.URL + "/nonexistent")
	if err != nil {
		t.Fatal(err)
	}
	notFoundResp.Body.Close()
	if notFoundResp.StatusCode != http.StatusNotFound {
		t.Fatalf("expected 404 on GET /nonexistent, got %d", notFoundResp.StatusCode)
	}

	unauthSettings, err := http.Get(ts.URL + "/api/v1/settings")
	if err != nil {
		t.Fatal(err)
	}
	unauthSettings.Body.Close()
	if unauthSettings.StatusCode != http.StatusUnauthorized {
		t.Fatalf("expected 401 for GET /api/v1/settings without token, got %d", unauthSettings.StatusCode)
	}

	authReq, _ := http.NewRequest(http.MethodGet, ts.URL+"/api/v1/admin/auth", nil)
	authReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	authResp, err := http.DefaultClient.Do(authReq)
	if err != nil {
		t.Fatal(err)
	}
	var authOut map[string]any
	_ = json.NewDecoder(authResp.Body).Decode(&authOut)
	authResp.Body.Close()
	if authResp.StatusCode != http.StatusOK || authOut["authorized"] != true {
		t.Fatalf("expected authorized=true on GET /api/v1/admin/auth, got status=%d body=%+v", authResp.StatusCode, authOut)
	}

	getSettingsReq, _ := http.NewRequest(http.MethodGet, ts.URL+"/api/v1/settings", nil)
	getSettingsReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	getSettingsResp, err := http.DefaultClient.Do(getSettingsReq)
	if err != nil {
		t.Fatal(err)
	}
	var initialSettings map[string]any
	_ = json.NewDecoder(getSettingsResp.Body).Decode(&initialSettings)
	getSettingsResp.Body.Close()
	if getSettingsResp.StatusCode != http.StatusOK || initialSettings["llm_api_key_set"] != false {
		t.Fatalf("expected 200 and llm_api_key_set=false initially, got status=%d body=%+v", getSettingsResp.StatusCode, initialSettings)
	}

	testPayload, _ := json.Marshal(map[string]any{
		"device":               "cpu",
		"max_concurrency":      2,
		"target_lang":          "zh-CN",
		"llm_base_url":         llmSrv.URL + "/v1",
		"llm_api_key":          "sk-demo-key-9876",
		"llm_model":            "mock-vision",
		"llm_reasoning_effort": "none",
		"llm_timeout_seconds":  60,
		"llm_vision":           true,
		"llm_batch_size":       16,
	})

	probeReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/settings/test-llm", bytes.NewReader(testPayload))
	probeReq.Header.Set("Content-Type", "application/json")
	probeReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	probeResp, err := http.DefaultClient.Do(probeReq)
	if err != nil {
		t.Fatal(err)
	}
	var probeOut map[string]any
	_ = json.NewDecoder(probeResp.Body).Decode(&probeOut)
	probeResp.Body.Close()
	if probeResp.StatusCode != http.StatusOK || probeOut["ok"] != true || llmCalls.Load() != 1 {
		t.Fatalf("expected probe ok, got status=%d body=%+v calls=%d", probeResp.StatusCode, probeOut, llmCalls.Load())
	}

	saveReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/settings", bytes.NewReader(testPayload))
	saveReq.Header.Set("Content-Type", "application/json")
	saveReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	saveResp, err := http.DefaultClient.Do(saveReq)
	if err != nil {
		t.Fatal(err)
	}
	var saveOut map[string]any
	_ = json.NewDecoder(saveResp.Body).Decode(&saveOut)
	saveResp.Body.Close()
	if saveResp.StatusCode != http.StatusOK || saveOut["llm_configured"] != true || saveOut["llm_api_key_masked"] != "****9876" {
		t.Fatalf("unexpected save settings response: status=%d body=%+v", saveResp.StatusCode, saveOut)
	}
	if !comp.HasBackend() || orch.Config().MaxConcurrency != 2 {
		t.Fatalf("compiler/orchestrator did not update live")
	}

	readBackReq, _ := http.NewRequest(http.MethodGet, ts.URL+"/api/v1/settings", nil)
	readBackReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	readBackResp, err := http.DefaultClient.Do(readBackReq)
	if err != nil {
		t.Fatal(err)
	}
	var readBackOut map[string]any
	_ = json.NewDecoder(readBackResp.Body).Decode(&readBackOut)
	readBackResp.Body.Close()
	if readBackResp.StatusCode != http.StatusOK || readBackOut["llm_api_key_set"] != true || readBackOut["llm_api_key_masked"] != "****9876" {
		t.Fatalf("expected persisted masked secret on GET /api/v1/settings, got status=%d body=%+v", readBackResp.StatusCode, readBackOut)
	}

	loaded, exists, err := config.LoadSettingsFile(config.SettingsPath(cfg.DataDir))
	if err != nil || !exists || loaded.LLMModel != "mock-vision" || loaded.LLMAPIKey != "sk-demo-key-9876" {
		t.Fatalf("settings.json not persisted properly: exists=%v err=%v loaded=%+v", exists, err, loaded)
	}
}

func TestAsyncJobTranslateDownloadAndRetranslate(t *testing.T) {
	samplePNG := makeSmallPNG(80, 100)
	sampleB64 := base64.StdEncoding.EncodeToString(samplePNG)
	roiPNG := makeSmallPNG(24, 24)
	roiB64 := base64.StdEncoding.EncodeToString(roiPNG)

	var analyzeCalls, renderCalls atomic.Int32
	engSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/health":
			_ = json.NewEncoder(w).Encode(map[string]string{"status": "ok"})
		case "/v1/check_seam":
			_ = json.NewEncoder(w).Encode(map[string]bool{"needs_stitch": false})
		case "/v1/analyze":
			if r.URL.Query().Get("stage") != "restore" {
				analyzeCalls.Add(1)
			}
			analysis := engine.AnalyzeResponse{
				CleanPreviewPNGB64: sampleB64,
				DOM: dom.PageDOM{
					SchemaVersion: 1, Width: 80, Height: 100, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{{
						ID: "node_001", BBox: []int{20, 20, 24, 24}, SourceText: "こんにちは",
						Patches: dom.PatchLayers{ROI: []int{20, 20, 24, 24}, CleanZ0PNGB64: roiB64, StrokeAlphaPNGB64: roiB64},
					}},
					Metrics: dom.PageMetrics{BitExactUnmaskedRatio: 1.0, TotalNodes: 1},
				},
			}
			if r.URL.Query().Get("stage") == "layout" {
				json.NewEncoder(w).Encode(engine.DetectLayoutResponse{LayoutToken: "test", DOM: analysis.DOM})
			} else {
				json.NewEncoder(w).Encode(analysis)
			}
		case "/v1/render":
			renderCalls.Add(1)
			var rReq engine.RenderRequest
			_ = json.NewDecoder(r.Body).Decode(&rReq)
			_ = json.NewEncoder(w).Encode(engine.RenderResponse{DOM: rReq.DOM, CompositePNGB64: sampleB64})
		}
	}))
	defer engSrv.Close()

	cfg := config.Default()
	cfg.EngineURL = engSrv.URL
	cfg.AdminToken = "job-secret-123456"
	cfg.DBPath = filepath.Join(t.TempDir(), "jobs_test.db")

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	engClient := engine.NewClient(cfg.EngineURL)
	comp := narrative.NewCompilerWithBackend(cfg, testTranslationBackend{})
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	_ = mw.WriteField("work_title", "Async Work")
	_ = mw.WriteField("chapter_title", "Ch.01")
	part, _ := mw.CreateFormFile("files", "page01.png")
	_, _ = part.Write(samplePNG)
	_ = mw.Close()

	req, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/jobs/translate", &body)
	req.Header.Set("Content-Type", mw.FormDataContentType())
	req.Header.Set("X-Prism-Token", cfg.AdminToken)
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	if resp.StatusCode != http.StatusAccepted {
		raw, _ := io.ReadAll(resp.Body)
		resp.Body.Close()
		t.Fatalf("expected 202 Accepted, got %d: %s", resp.StatusCode, string(raw))
	}
	var startOut struct {
		Job JobSnapshot `json:"job"`
	}
	_ = json.NewDecoder(resp.Body).Decode(&startOut)
	resp.Body.Close()

	deadline := time.Now().Add(5 * time.Second)
	var finalJob JobSnapshot
	for time.Now().Before(deadline) {
		jResp, jErr := http.Get(ts.URL + "/api/v1/jobs/" + startOut.Job.ID)
		if jErr != nil {
			t.Fatal(jErr)
		}
		var jWrap struct {
			Job JobSnapshot `json:"job"`
		}
		_ = json.NewDecoder(jResp.Body).Decode(&jWrap)
		jResp.Body.Close()
		finalJob = jWrap.Job
		if finalJob.Status == "completed" || finalJob.Status == "failed" {
			break
		}
		time.Sleep(25 * time.Millisecond)
	}
	if finalJob.Status != "completed" || !reflect.DeepEqual(finalJob.PageIDs, []int64{1}) {
		t.Fatalf("expected completed job with page_ids=[1], got %+v", finalJob)
	}

	dlResp, err := http.Get(ts.URL + "/api/v1/pages/1/composite?download=1")
	if err != nil {
		t.Fatal(err)
	}
	dlResp.Body.Close()
	if !strings.Contains(dlResp.Header.Get("Content-Disposition"), "page01_translated.png") {
		t.Fatalf("expected attachment filename page01_translated.png, got %q", dlResp.Header.Get("Content-Disposition"))
	}

	// Re-translate existing page without repeating /v1/analyze
	reReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/pages/1/translate", strings.NewReader(`{"target_lang":"zh-CN"}`))
	reReq.Header.Set("Content-Type", "application/json")
	reReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	reResp, err := http.DefaultClient.Do(reReq)
	if err != nil {
		t.Fatal(err)
	}
	reResp.Body.Close()
	if reResp.StatusCode != http.StatusOK {
		t.Fatalf("expected 200 from retranslate, got %d", reResp.StatusCode)
	}
	if analyzeCalls.Load() != 1 || renderCalls.Load() != 2 {
		t.Fatalf("expected analyze=1 and render=2 after retranslate, got analyze=%d render=%d", analyzeCalls.Load(), renderCalls.Load())
	}
}

func TestEventsSSEAndCompositeRawFallback(t *testing.T) {
	cfg := config.Default()
	cfg.DBPath = filepath.Join(t.TempDir(), "sse_test.db")
	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	samplePNG := makeSmallPNG(32, 32)
	w, err := st.EnsureWork(context.Background(), "InFlightWork", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	pageID, err := st.SavePage(context.Background(), w.ID, "Ch1", 0, "001.png", "hash1", dom.PageDOM{
		SchemaVersion: 1, Width: 32, Height: 32, FormatProfile: "manga_rtl",
	}, samplePNG, []byte{}, "layout_detected")
	if err != nil {
		t.Fatal(err)
	}

	engClient := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompilerWithBackend(cfg, testTranslationBackend{})
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	// 1. In-flight page with empty CompositePNG must serve RawPNG fallback instead of 0-byte broken PNG
	compResp, err := http.Get(ts.URL + "/api/v1/pages/" + "1" + "/composite")
	if err != nil {
		t.Fatal(err)
	}
	compBytes, _ := io.ReadAll(compResp.Body)
	compResp.Body.Close()
	if compResp.StatusCode != http.StatusOK || !bytes.Equal(compBytes, samplePNG) || compResp.Header.Get("X-Prism-Image-State") != "raw-fallback" {
		t.Fatalf("expected raw-fallback PNG for page %d, got status=%d len=%d hdr=%q", pageID, compResp.StatusCode, len(compBytes), compResp.Header.Get("X-Prism-Image-State"))
	}

	// 2. SSE /api/v1/events must push initial snapshot and live per-unit updates immediately
	sseCtx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	req, _ := http.NewRequestWithContext(sseCtx, http.MethodGet, ts.URL+"/api/v1/events", nil)
	sseResp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	defer sseResp.Body.Close()
	if !strings.HasPrefix(sseResp.Header.Get("Content-Type"), "text/event-stream") {
		t.Fatalf("expected text/event-stream, got %q", sseResp.Header.Get("Content-Type"))
	}

	reader := bufio.NewReader(sseResp.Body)
	readEventData := func() string {
		for {
			line, rErr := reader.ReadString('\n')
			if rErr != nil {
				t.Fatalf("read SSE: %v", rErr)
			}
			if strings.HasPrefix(line, "data: ") {
				return strings.TrimSpace(strings.TrimPrefix(line, "data: "))
			}
		}
	}

	// Initial empty snapshot arrives immediately
	firstData := readEventData()
	if !strings.Contains(firstData, `"jobs":[]`) {
		t.Fatalf("unexpected initial SSE payload: %s", firstData)
	}

	// Trigger live job start + unit seed + progress update
	snap := srv.jobs.Start("SSE Test", "Ch1", 2, nil)
	srv.jobs.SeedUnits(snap.ID, []string{"001.jpg", "002.jpg"})
	srv.jobs.Update(snap.ID, engine.TranslateProgressEvent{
		Stage:          "translating",
		WorkID:         w.ID,
		UnitIndex:      0,
		Filename:       "001.jpg",
		CompletedUnits: 0,
		Message:        "正在翻译 001.jpg",
	})

	var latestPayload string
	for i := 0; i < 6; i++ {
		latestPayload = readEventData()
		if strings.Contains(latestPayload, `"stage":"translating"`) && strings.Contains(latestPayload, `"002.jpg"`) {
			break
		}
	}
	if !strings.Contains(latestPayload, `"stage":"translating"`) || !strings.Contains(latestPayload, `"002.jpg"`) {
		t.Fatalf("SSE stream did not push per-unit progress update, last=%s", latestPayload)
	}
}

func TestReviewPageEndpointSkipsEngineRenderAndClearsNeedsReview(t *testing.T) {
	var renderCalls atomic.Int32
	engSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/v1/render" {
			renderCalls.Add(1)
		}
		http.Error(w, "engine must not be called for /review", http.StatusInternalServerError)
	}))
	defer engSrv.Close()

	cfg := config.Default()
	cfg.EngineURL = engSrv.URL
	cfg.AdminToken = "review-secret-token"
	cfg.DBPath = filepath.Join(t.TempDir(), "review_test.db")

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	samplePNG := makeSmallPNG(64, 64)
	compPNG := makeSmallPNG(64, 64)
	w, err := st.EnsureWork(context.Background(), "ReviewWork", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	initialDOM := dom.PageDOM{
		SchemaVersion: 1,
		Width:         64,
		Height:        64,
		FormatProfile: "manga_rtl",
		TargetLang:    "zh-CN",
		Nodes: []dom.TextNode{
			{
				ID:          "node_001",
				SourceText:  "本当に？",
				TargetText:  "真的吗？",
				Uncertainty: dom.UncertaintySpec{NeedsReview: true, Score: 0.8, Reasons: []string{"budget_overflow"}},
			},
			{
				ID:          "node_002",
				SourceText:  "はい",
				TargetText:  "是的",
				Uncertainty: dom.UncertaintySpec{NeedsReview: true, Score: 0.7, Reasons: []string{"low_confidence"}},
			},
		},
		Metrics: dom.PageMetrics{TotalNodes: 2, NeedsReviewNodes: 2, BitExactUnmaskedRatio: 1.0},
	}
	pageID, err := st.SavePage(context.Background(), w.ID, "Ch1", 0, "001.png", "hash-review", initialDOM, samplePNG, compPNG, "translated")
	if err != nil {
		t.Fatal(err)
	}

	engClient := engine.NewClient(cfg.EngineURL)
	comp := narrative.NewCompilerWithBackend(cfg, testTranslationBackend{})
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	// 1. Unauthorized POST returns 401.
	unauthResp, err := http.Post(ts.URL+"/api/v1/pages/1/review", "application/json", nil)
	if err != nil {
		t.Fatal(err)
	}
	unauthResp.Body.Close()
	if unauthResp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("expected 401 unauthorized, got %d", unauthResp.StatusCode)
	}

	// 2. Invalid page ID returns 400.
	badReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/pages/invalid/review", nil)
	badReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	badResp, err := http.DefaultClient.Do(badReq)
	if err != nil {
		t.Fatal(err)
	}
	badResp.Body.Close()
	if badResp.StatusCode != http.StatusBadRequest {
		t.Fatalf("expected 400 for invalid page id, got %d", badResp.StatusCode)
	}

	// 3. Unknown page ID returns 404.
	missingReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/pages/99999/review", nil)
	missingReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	missingResp, err := http.DefaultClient.Do(missingReq)
	if err != nil {
		t.Fatal(err)
	}
	missingResp.Body.Close()
	if missingResp.StatusCode != http.StatusNotFound {
		t.Fatalf("expected 404 for missing page, got %d", missingResp.StatusCode)
	}

	// 4. Valid POST /api/v1/pages/{id}/review succeeds without calling engine /v1/render.
	revReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/pages/1/review", nil)
	revReq.Header.Set("X-Prism-Token", cfg.AdminToken)
	revResp, err := http.DefaultClient.Do(revReq)
	if err != nil {
		t.Fatal(err)
	}
	var payload struct {
		Summary store.PageSummary `json:"summary"`
		DOM     dom.PageDOM       `json:"dom"`
	}
	if err := json.NewDecoder(revResp.Body).Decode(&payload); err != nil {
		revResp.Body.Close()
		t.Fatalf("decode review response: %v", err)
	}
	revResp.Body.Close()

	if revResp.StatusCode != http.StatusOK {
		t.Fatalf("expected 200 OK, got %d", revResp.StatusCode)
	}
	if renderCalls.Load() != 0 {
		t.Fatalf("expected 0 engine /v1/render calls during /review, got %d", renderCalls.Load())
	}
	if payload.Summary.Status != "reviewed" || payload.Summary.NeedsReview {
		t.Fatalf("expected summary status=reviewed and needs_review=false, got %+v", payload.Summary)
	}
	if payload.DOM.Metrics.NeedsReviewNodes != 0 {
		t.Fatalf("expected Metrics.NeedsReviewNodes=0, got %d", payload.DOM.Metrics.NeedsReviewNodes)
	}
	for _, n := range payload.DOM.Nodes {
		if n.Uncertainty.NeedsReview {
			t.Fatalf("expected node %q NeedsReview=false, got true", n.ID)
		}
	}

	// Verify SQLite persistence and untouched CompositePNG.
	stored, err := st.GetPage(context.Background(), pageID)
	if err != nil {
		t.Fatal(err)
	}
	if stored.Summary.Status != "reviewed" || stored.Summary.NeedsReview || !bytes.Equal(stored.CompositePNG, compPNG) {
		t.Fatalf("stored page mismatch after review: status=%q needs_review=%v compLen=%d",
			stored.Summary.Status, stored.Summary.NeedsReview, len(stored.CompositePNG))
	}
}

func TestReviewCannotPromoteAnUnfinishedPreview(t *testing.T) {
	ctx := context.Background()
	cfg := config.Default()
	cfg.AdminToken = "review-test"
	st, err := store.Open(filepath.Join(t.TempDir(), "review.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	work, err := st.EnsureWork(ctx, "review", "ja", "en", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	eng := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompiler(cfg)
	handler := New(cfg, st, eng, engine.NewOrchestrator(cfg, st, eng, comp), comp).Handler()
	for i, tc := range []struct {
		status                   string
		translation              *dom.TranslationProgress
		recognition              *dom.RecognitionProgress
		target                   string
		reviewable, downloadable bool
	}{
		{"translation_pending", nil, nil, "", false, false},
		{"render_pending", nil, nil, "translated", false, false},
		{"reviewed", &dom.TranslationProgress{}, nil, "", false, false},
		{"reviewed", nil, nil, "", false, false},
		{"reviewed", nil, &dom.RecognitionProgress{}, "", false, false},
		{"analyzed", nil, nil, "", false, true},
		{"translated", nil, &dom.RecognitionProgress{}, "translated", true, true},
	} {
		t.Run(fmt.Sprintf("%s-%d", tc.status, i), func(t *testing.T) {
			page := dom.PageDOM{Nodes: []dom.TextNode{{ID: "n", SourceText: "原文", TargetText: tc.target}},
				RecognitionProgress: tc.recognition, TranslationProgress: tc.translation}
			id, err := st.SavePage(ctx, work.ID, "c", i, fmt.Sprintf("%d.png", i), "hash", page, []byte("raw"), []byte("preview"), tc.status)
			if err != nil {
				t.Fatal(err)
			}
			path := fmt.Sprintf("/api/v1/pages/%d", id)
			request := func(method, suffix string) *httptest.ResponseRecorder {
				req := httptest.NewRequest(method, path+suffix, nil)
				req.Header.Set("X-Prism-Token", cfg.AdminToken)
				resp := httptest.NewRecorder()
				handler.ServeHTTP(resp, req)
				return resp
			}
			if got := request("GET", "/composite"); got.Code != http.StatusOK || got.Body.String() != "preview" {
				t.Fatalf("preview: %d %q", got.Code, got.Body.String())
			}
			want := http.StatusConflict
			if tc.reviewable {
				want = http.StatusOK
			}
			if got := request("POST", "/review"); got.Code != want {
				t.Errorf("review: got %d, want %d", got.Code, want)
			}
			want = http.StatusConflict
			if tc.downloadable {
				want = http.StatusOK
			}
			if got := request("GET", "/composite?download=1"); got.Code != want {
				t.Errorf("download after review: got %d, want %d", got.Code, want)
			}
			stored, err := st.GetPage(ctx, id)
			if err != nil || (!tc.reviewable && stored.Summary.Status != tc.status) {
				t.Fatalf("status changed: %+v, %v", stored.Summary, err)
			}
		})
	}
}
func TestRequestCancelKeepsJobRunningUntilWorkerReturns(t *testing.T) {
	jobs := newJobManager()
	calls := 0
	job := jobs.Start("book", "chapter", 2, func() { calls++ })
	first, ok := jobs.Cancel(job.ID)
	if !ok || !first.CancelRequested || first.Status != "running" {
		t.Fatalf("unexpected cancellation acknowledgement: %+v", first)
	}
	second, _ := jobs.Cancel(job.ID)
	if calls != 1 || second.Version != first.Version || len(second.Logs) != len(first.Logs) {
		t.Fatalf("duplicate cancel changed the job: calls=%d version=%d", calls, second.Version)
	}
	jobs.Finish(job.ID, 23, []int64{101}, context.Canceled)
	terminal, _ := jobs.Get(job.ID)
	if terminal.Status != "canceled" || len(terminal.PageIDs) != 1 || terminal.PageIDs[0] != 101 {
		t.Fatalf("lost terminal state or saved page: %+v", terminal)
	}
}

func TestUploadReadsMultipartArchiveAndBMPInReadingOrder(t *testing.T) {
	var bitmap bytes.Buffer
	if err := bmp.Encode(&bitmap, image.NewNRGBA(image.Rect(0, 0, 3, 2))); err != nil {
		t.Fatal(err)
	}
	for _, memory := range []int64{0, 1 << 20} {
		var body bytes.Buffer
		form := multipart.NewWriter(&body)
		part, err := form.CreateFormFile("files", "volume.cbz")
		if err != nil {
			t.Fatal(err)
		}
		z := zip.NewWriter(part)
		for _, filename := range []string{"chapter/10.bmp", "chapter/2.bmp"} {
			entry, err := z.Create(filename)
			if err != nil {
				t.Fatal(err)
			}
			if _, err := entry.Write(bitmap.Bytes()); err != nil {
				t.Fatal(err)
			}
		}
		if err := z.Close(); err != nil {
			t.Fatal(err)
		}
		empty, err := form.CreateFormFile("files", "empty.cbz")
		if err != nil {
			t.Fatal(err)
		}
		if err := zip.NewWriter(empty).Close(); err != nil {
			t.Fatal(err)
		}
		if err := form.Close(); err != nil {
			t.Fatal(err)
		}
		req := httptest.NewRequest(http.MethodPost, "/", &body)
		req.Header.Set("Content-Type", form.FormDataContentType())
		if err := req.ParseMultipartForm(memory); err != nil {
			t.Fatal(err)
		}
		files := req.MultipartForm.File["files"]
		pages, err := extractUploadedPages(req.Context(), files[:1])
		if err != nil || len(pages) != 2 || pages[0].Filename != "2.bmp" || pages[1].Filename != "10.bmp" || pages[0].Width != 3 || pages[0].Height != 2 {
			t.Fatalf("unexpected BMP archive pages (%d bytes in memory): %v, %v", memory, pages, err)
		}
		if _, err := extractUploadedPages(req.Context(), files); err == nil || !strings.Contains(err.Error(), "empty.cbz") {
			t.Fatalf("missing diagnostic for empty selected archive: %v", err)
		}
		if err := req.MultipartForm.RemoveAll(); err != nil {
			t.Fatal(err)
		}
	}
}
