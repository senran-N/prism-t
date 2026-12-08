package engine

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"image"
	"image/color"
	"image/png"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"reflect"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prism-t/internal/archive"
	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

func makeEngineTestPNG(w, h int) []byte {
	img := image.NewNRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			img.SetNRGBA(x, y, color.NRGBA{R: 245, G: 245, B: 245, A: 255})
		}
	}
	var buf bytes.Buffer
	_ = png.Encode(&buf, img)
	return buf.Bytes()
}

type overlappedBackend struct {
	onTranslateStart func()
	waitForRestore   <-chan struct{}
}

func (*overlappedBackend) TranscribeNodes(_ context.Context, requests []narrative.SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return nil, nil
}

func (*overlappedBackend) OrderSourceLines(_ context.Context, request narrative.SourceNodeRequest, lines []string) (narrative.SourceLineOrder, error) {
	order := make([]int, len(lines))
	for i := range order {
		order[i] = i
	}
	return narrative.SourceLineOrder{ID: request.ID, LineOrder: order}, nil
}

func (b *overlappedBackend) PerceivePage(_ context.Context, _ string, nodes []narrative.NodeTranslationRequest) (narrative.PagePerception, error) {
	out := make([]narrative.PerceivedNode, len(nodes))
	order := make([]string, len(nodes))
	for i, n := range nodes {
		order[i] = n.ID
		if n.ID == "node_002" {
			out[i] = narrative.PerceivedNode{ID: n.ID, IsText: false, Role: "non_text", Reason: "uniform collar fold"}
			continue
		}
		out[i] = narrative.PerceivedNode{ID: n.ID, IsText: true, Role: "dialogue", SourceText: "本当に？"}
	}
	return narrative.PagePerception{Nodes: out, ReadingOrder: order}, nil
}

func (*overlappedBackend) PlanChapter(_ context.Context, _ string, _ narrative.ChapterPlanInput) (narrative.ChapterPlan, error) {
	return narrative.ChapterPlan{}, nil
}

func (b *overlappedBackend) LocalizeScript(_ context.Context, _ string, input narrative.ScriptLocalizationInput) ([]narrative.ScriptTurnResult, error) {
	if b.onTranslateStart != nil {
		b.onTranslateStart()
	}
	if b.waitForRestore != nil {
		select {
		case <-b.waitForRestore:
		case <-time.After(3 * time.Second):
		}
	}
	out := make([]narrative.ScriptTurnResult, len(input.Nodes))
	for i, n := range input.Nodes {
		out[i] = narrative.ScriptTurnResult{
			ID:             n.ID,
			Intent:         "question",
			TargetSegments: []string{"这是", "超长", "测试", "译文"},
		}
	}
	return out, nil
}

func TestDetectLayoutRestorePageOverlappedMerge(t *testing.T) {
	rawPNG := makeEngineTestPNG(120, 160)
	rawB64 := base64.StdEncoding.EncodeToString(rawPNG)
	roiB64 := base64.StdEncoding.EncodeToString(makeEngineTestPNG(24, 24))

	restoreStarted := make(chan struct{})
	translateStarted := make(chan struct{})
	var overlapped atomic.Bool
	var renderSeenNodes int

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/check_seam":
			_ = json.NewEncoder(w).Encode(map[string]bool{"needs_stitch": false})
		case "/v1/detect_layout":
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: "tok-123",
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         120,
					Height:        160,
					FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{
							ID:                 "node_001",
							ReadingOrder:       0,
							Track:              "primary",
							BBox:               []int{10, 10, 40, 40},
							BubbleKind:         "speech_oval",
							RecognitionPending: true,
							CharBudgetMin:      1,
							CharBudgetMax:      4,
							Style: dom.StyleSpec{
								Orientation:    "vertical",
								FgColorRGBA:    []int{0, 0, 0, 255},
								OutlineWidthPx: 0,
								BlendAlpha:     1.0,
							},
						},
						{
							ID:                 "node_002",
							ReadingOrder:       1,
							Track:              "aside",
							BBox:               []int{60, 60, 20, 20},
							BubbleKind:         "floating_sfx",
							RecognitionPending: true,
							CharBudgetMin:      1,
							CharBudgetMax:      4,
						},
					},
					Metrics: dom.PageMetrics{TotalNodes: 2},
				},
			})
		case "/v1/restore_page":
			var req RestoreRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Errorf("decode restore_page: %v", err)
			}
			if req.LayoutToken != "tok-123" {
				t.Errorf("unexpected layout token: %q", req.LayoutToken)
			}
			close(restoreStarted)
			select {
			case <-translateStarted:
				overlapped.Store(true)
			case <-time.After(2 * time.Second):
			}
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				CleanPreviewPNGB64: rawB64,
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         120,
					Height:        160,
					FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{
							ID:              "node_001",
							ReadingOrder:    0,
							Track:           "primary",
							BBox:            []int{10, 10, 40, 40},
							BubbleKind:      "speech_oval",
							RestorationPath: "lama_masked",
							CharBudgetMin:   1,
							CharBudgetMax:   4,
							Style: dom.StyleSpec{
								Orientation:      "vertical",
								FontCategory:     "mincho",
								FgColorRGBA:      []int{25, 25, 28, 255},
								OutlineColorRGBA: []int{255, 255, 255, 255},
								OutlineWidthPx:   2.5,
								BlendAlpha:       0.88,
								SourceFontSizePx: 26.0,
							},
							Patches: dom.PatchLayers{
								ROI:                     []int{10, 10, 40, 40},
								CleanZ0PNGB64:           roiB64,
								StrokeAlphaPNGB64:       roiB64,
								Z2OccluderMaskB64:       roiB64,
								ShadingMapPNGB64:        roiB64,
								SourceObservedInkPNGB64: "debug-ink-1",
							},
							Uncertainty: dom.UncertaintySpec{
								RestorationResidual:   0.04,
								AutomaticRepairPixels: 12,
							},
						},
						{
							ID:           "node_002",
							ReadingOrder: 1,
							Track:        "aside",
							BBox:         []int{60, 60, 20, 20},
							BubbleKind:   "floating_sfx",
							Patches:      dom.PatchLayers{CleanZ0PNGB64: roiB64},
						},
					},
					Metrics: dom.PageMetrics{TotalNodes: 2, DeepFusionNodes: 1},
				},
			})
		case "/v1/render":
			var req RenderRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Errorf("decode render: %v", err)
			}
			renderSeenNodes = len(req.DOM.Nodes)
			if renderSeenNodes != 1 || req.DOM.Nodes[0].ID != "node_001" {
				t.Errorf("expected rejected node_002 dropped before render, got %+v", req.DOM.Nodes)
			}
			if req.DOM.Nodes[0].Patches.SourceObservedInkPNGB64 != "" {
				t.Errorf("expected debug layer stripped before render")
			}
			req.DOM.Nodes[0].Patches.RenderedZ1PNGB64 = roiB64
			_ = json.NewEncoder(w).Encode(RenderResponse{
				DOM:             req.DOM,
				CompositePNGB64: rawB64,
			})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "overlap.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Default()
	cfg.LLMVision = true
	cfg.MaxConcurrency = 1
	backend := &overlappedBackend{
		onTranslateStart: func() { close(translateStarted) },
		waitForRestore:   restoreStarted,
	}
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, backend))
	_, results, err := orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "001.png", PNGBytes: rawPNG, Width: 120, Height: 160},
	}, TranslateBatchOptions{WorkTitle: "Overlap", ChapterTitle: "Ch1"})
	if err != nil {
		t.Fatalf("TranslatePages: %v", err)
	}
	if !overlapped.Load() {
		t.Fatal("RestorePage and CompilePageTranslations did not run in parallel")
	}
	if len(results) != 1 {
		t.Fatalf("expected 1 result, got %d", len(results))
	}
	got := results[0].DOM
	if len(got.Nodes) != 1 || got.Nodes[0].ID != "node_001" {
		t.Fatalf("expected 1 merged node, got %+v", got.Nodes)
	}
	if len(got.RejectedRegions) != 1 || got.RejectedRegions[0].ID != "node_002" {
		t.Fatalf("expected node_002 in RejectedRegions, got %+v", got.RejectedRegions)
	}
	n := got.Nodes[0]
	if n.TargetText != "这是超长测试译文" || n.SourceText != "本当に？" || n.RecognitionPending {
		t.Fatalf("translation fields not merged: %+v", n)
	}
	if n.Style.FontCategory != "mincho" || len(n.Style.FgColorRGBA) != 4 || n.Style.FgColorRGBA[0] != 25 ||
		n.Style.OutlineWidthPx != 2.5 || n.Style.BlendAlpha != 0.88 || n.Style.SourceFontSizePx != 26.0 {
		t.Fatalf("restored typography/stroke Style was overwritten during merge: %+v", n.Style)
	}
	if n.Patches.CleanZ0PNGB64 != roiB64 || n.Patches.SourceObservedInkPNGB64 != "debug-ink-1" || n.Patches.RenderedZ1PNGB64 != roiB64 {
		t.Fatalf("restored/debug/rendered patches lost: %+v", n.Patches)
	}
	if !n.Uncertainty.NeedsReview || n.Uncertainty.AutomaticRepairPixels != 12 || got.Metrics.TotalNodes != 1 || got.Metrics.NeedsReviewNodes != 1 {
		t.Fatalf("merged uncertainty/metrics mismatch: uncertainty=%+v metrics=%+v", n.Uncertainty, got.Metrics)
	}
	rec, err := st.GetPage(context.Background(), results[0].PageID)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(rec.RawPNG, rawPNG) || rec.Summary.Status != "translated" {
		t.Fatalf("stored page raw_png/status mismatch: status=%q len(raw)=%d", rec.Summary.Status, len(rec.RawPNG))
	}
}

func TestDetectLayout404FallbackToAnalyze(t *testing.T) {
	rawPNG := makeEngineTestPNG(80, 80)
	rawB64 := base64.StdEncoding.EncodeToString(rawPNG)
	z0B64 := base64.StdEncoding.EncodeToString(makeEngineTestPNG(20, 20))
	var detectCalls, analyzeCalls, renderCalls atomic.Int32

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v1/check_seam":
			_ = json.NewEncoder(w).Encode(map[string]bool{"needs_stitch": false})
		case "/v1/detect_layout":
			detectCalls.Add(1)
			http.NotFound(w, r)
		case "/v1/analyze":
			analyzeCalls.Add(1)
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				CleanPreviewPNGB64: rawB64,
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         80,
					Height:        80,
					FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{{
						ID:            "n1",
						BBox:          []int{10, 10, 20, 20},
						SourceText:    "おい",
						CharBudgetMax: 10,
						Patches:       dom.PatchLayers{ROI: []int{10, 10, 20, 20}, CleanZ0PNGB64: z0B64},
					}},
					Metrics: dom.PageMetrics{TotalNodes: 1},
				},
			})
		case "/v1/render":
			renderCalls.Add(1)
			var req RenderRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			_ = json.NewEncoder(w).Encode(RenderResponse{DOM: req.DOM, CompositePNGB64: rawB64})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "fallback.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Default()
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, &overlappedBackend{}))
	_, results, err := orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "001.png", PNGBytes: rawPNG, Width: 80, Height: 80},
	}, TranslateBatchOptions{WorkTitle: "Fallback", ChapterTitle: "Ch1"})
	if err != nil {
		t.Fatalf("TranslatePages fallback failed: %v", err)
	}
	if detectCalls.Load() != 1 || analyzeCalls.Load() != 1 || renderCalls.Load() != 1 {
		t.Fatalf("unexpected call counts: detect=%d analyze=%d render=%d", detectCalls.Load(), analyzeCalls.Load(), renderCalls.Load())
	}
	if len(results) != 1 || results[0].DOM.Nodes[0].TargetText != "这是超长测试译文" {
		t.Fatalf("unexpected fallback result: %+v", results)
	}
}

func TestRenderStripsAndRestoresDebugPatchLayers(t *testing.T) {
	rawPNG := makeEngineTestPNG(64, 64)
	rawB64 := base64.StdEncoding.EncodeToString(rawPNG)

	var seenPatches dom.PatchLayers
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req RenderRequest
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Fatal(err)
		}
		seenPatches = req.DOM.Nodes[0].Patches
		req.DOM.Nodes[0].Patches.RenderedZ1PNGB64 = "rendered-z1"
		_ = json.NewEncoder(w).Encode(RenderResponse{
			DOM:             req.DOM,
			CompositePNGB64: rawB64,
		})
	}))
	defer srv.Close()

	inputDOM := dom.PageDOM{
		SchemaVersion: 1,
		Width:         64,
		Height:        64,
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{{
			ID: "n1",
			Patches: dom.PatchLayers{
				ROI:                      []int{0, 0, 16, 16},
				CleanZ0PNGB64:            "keep-z0",
				StrokeAlphaPNGB64:        "keep-alpha",
				Z2OccluderMaskB64:        "keep-z2",
				ShadingMapPNGB64:         "keep-shading",
				SourceObservedInkPNGB64:  "strip-1",
				SourceDomainPNGB64:       "strip-2",
				RefinedStrokePNGB64:      "strip-3",
				InpaintUnknownPNGB64:     "strip-4",
				InferredBackgroundPNGB64: "strip-5",
				BoundaryOpacityPNGB64:    "strip-6",
			},
		}},
	}

	resp, err := NewClient(srv.URL).Render(context.Background(), rawPNG, inputDOM, "zh-CN")
	if err != nil {
		t.Fatal(err)
	}
	if seenPatches.SourceObservedInkPNGB64 != "" || seenPatches.SourceDomainPNGB64 != "" ||
		seenPatches.RefinedStrokePNGB64 != "" || seenPatches.InpaintUnknownPNGB64 != "" ||
		seenPatches.InferredBackgroundPNGB64 != "" || seenPatches.BoundaryOpacityPNGB64 != "" {
		t.Fatalf("expected all 6 ledger-only debug layers stripped on wire, got %+v", seenPatches)
	}
	if seenPatches.CleanZ0PNGB64 != "keep-z0" || seenPatches.StrokeAlphaPNGB64 != "keep-alpha" ||
		seenPatches.Z2OccluderMaskB64 != "keep-z2" || seenPatches.ShadingMapPNGB64 != "keep-shading" {
		t.Fatalf("expected core render layers preserved on wire, got %+v", seenPatches)
	}
	outPatches := resp.DOM.Nodes[0].Patches
	if outPatches.SourceObservedInkPNGB64 != "strip-1" || outPatches.SourceDomainPNGB64 != "strip-2" ||
		outPatches.RefinedStrokePNGB64 != "strip-3" || outPatches.InpaintUnknownPNGB64 != "strip-4" ||
		outPatches.InferredBackgroundPNGB64 != "strip-5" || outPatches.BoundaryOpacityPNGB64 != "strip-6" ||
		outPatches.RenderedZ1PNGB64 != "rendered-z1" {
		t.Fatalf("expected all 6 debug layers restored onto RenderResponse DOM, got %+v", outPatches)
	}
	if inputDOM.Nodes[0].Patches.SourceObservedInkPNGB64 != "strip-1" {
		t.Fatal("input PageDOM was mutated by Render")
	}
	inputDOM.Nodes[0].BBox = []int{32, 32, 16, 16}
	if _, err := NewClient(srv.URL).Render(context.Background(), rawPNG, inputDOM, "zh-CN"); err != nil {
		t.Fatal(err)
	}
	if seenPatches.SourceObservedInkPNGB64 != "strip-1" {
		t.Fatal("missing source mask for render that expands its ROI")
	}
}

func makeColorTestPNG(w, h int, c color.NRGBA) []byte {
	img := image.NewNRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			img.SetNRGBA(x, y, c)
		}
	}
	var buf bytes.Buffer
	_ = png.Encode(&buf, img)
	return buf.Bytes()
}

func TestRestorePageOmitsImageAndRetriesOn410(t *testing.T) {
	rawPNG := makeEngineTestPNG(64, 64)
	wantB64 := base64.StdEncoding.EncodeToString(rawPNG)
	var seenImg []string
	var calls atomic.Int32

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/v1/restore_page" {
			http.NotFound(w, r)
			return
		}
		var req RestoreRequest
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Fatal(err)
		}
		seenImg = append(seenImg, req.ImagePNGB64)
		if calls.Add(1) == 1 {
			http.Error(w, `{"detail":"layout token evicted"}`, http.StatusGone)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(AnalyzeResponse{
			CleanPreviewPNGB64: wantB64,
			DOM:                dom.PageDOM{SchemaVersion: 1, Width: 64, Height: 64, FormatProfile: "manga_rtl"},
		})
	}))
	defer srv.Close()

	resp, err := NewClient(srv.URL).RestorePage(context.Background(), "tok-evicted", rawPNG, nil, "manga_rtl", nil, false, nil)
	if err != nil {
		t.Fatalf("RestorePage retry on 410 failed: %v", err)
	}
	if calls.Load() != 2 || len(seenImg) != 2 {
		t.Fatalf("expected 2 attempts on 410, got %d", calls.Load())
	}
	if seenImg[0] != "" {
		t.Fatalf("expected initial fast-path request to omit ImagePNGB64, got len=%d", len(seenImg[0]))
	}
	if seenImg[1] != wantB64 {
		t.Fatalf("expected retry request to include raw ImagePNGB64")
	}
	if resp.CleanPreviewPNGB64 != wantB64 {
		t.Fatalf("unexpected clean preview response")
	}
}

func TestTranslatePagesDecontaminatesOverlappingRejectedRegion(t *testing.T) {
	rawPNG := makeEngineTestPNG(120, 120)
	rawB64 := base64.StdEncoding.EncodeToString(rawPNG)
	contaminatedB64 := base64.StdEncoding.EncodeToString(makeColorTestPNG(20, 20, color.NRGBA{R: 120, G: 0, B: 0, A: 255}))
	cleanB64 := base64.StdEncoding.EncodeToString(makeColorTestPNG(20, 20, color.NRGBA{R: 250, G: 250, B: 250, A: 255}))

	var restoreReqs []RestoreRequest
	var renderSeenZ0 string
	var failExclusion atomic.Bool
	var renderCalls atomic.Int32
	var mu sync.Mutex

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/check_seam":
			_ = json.NewEncoder(w).Encode(map[string]bool{"needs_stitch": false})
		case "/v1/detect_layout":
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: "tok-decontam",
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         120,
					Height:        120,
					FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{ID: "node_001", Track: "primary", BBox: []int{10, 10, 40, 40}, RecognitionPending: true, CharBudgetMax: 16},
						{ID: "node_002", Track: "aside", BBox: []int{42, 12, 24, 24}, RecognitionPending: true, CharBudgetMax: 16},
					},
				},
			})
		case "/v1/restore_page":
			var req RestoreRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Fatal(err)
			}
			mu.Lock()
			restoreReqs = append(restoreReqs, req)
			mu.Unlock()
			z0 := contaminatedB64
			nodes := []dom.TextNode{
				{
					ID:      "node_001",
					Track:   "primary",
					BBox:    []int{10, 10, 40, 40},
					Patches: dom.PatchLayers{ROI: []int{10, 10, 40, 40}, CleanZ0PNGB64: z0},
				},
			}
			excludedNode2 := len(req.ExcludeNodeIDs) == 1 && req.ExcludeNodeIDs[0] == "node_002"
			if excludedNode2 {
				if failExclusion.Load() {
					http.Error(w, "restoration failed", http.StatusInternalServerError)
					return
				}
				nodes[0].Patches.CleanZ0PNGB64 = cleanB64
			} else {
				nodes = append(nodes, dom.TextNode{
					ID:      "node_002",
					Track:   "aside",
					BBox:    []int{42, 12, 24, 24},
					Patches: dom.PatchLayers{ROI: []int{42, 12, 24, 24}, CleanZ0PNGB64: contaminatedB64},
				})
			}
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				CleanPreviewPNGB64: rawB64,
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         120,
					Height:        120,
					FormatProfile: "manga_rtl",
					Nodes:         nodes,
				},
			})
		case "/v1/render":
			renderCalls.Add(1)
			var req RenderRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Fatal(err)
			}
			renderSeenZ0 = req.DOM.Nodes[0].Patches.CleanZ0PNGB64
			_ = json.NewEncoder(w).Encode(RenderResponse{DOM: req.DOM, CompositePNGB64: rawB64})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "decontam.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Default()
	cfg.LLMVision = true
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, &overlappedBackend{}))
	_, results, err := orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "001.png", PNGBytes: rawPNG, Width: 120, Height: 120},
	}, TranslateBatchOptions{WorkTitle: "Decontam", ChapterTitle: "Ch1"})
	if err != nil {
		t.Fatalf("TranslatePages failed: %v", err)
	}
	if len(restoreReqs) != 1 {
		t.Fatalf("expected single-pass RestorePage with Stage-1 exclusions, got %d calls", len(restoreReqs))
	}
	if !reflect.DeepEqual(restoreReqs[0].ExcludeNodeIDs, []string{"node_002"}) {
		t.Fatalf("expected initial single-pass restore ExcludeNodeIDs=[node_002], got %v", restoreReqs[0].ExcludeNodeIDs)
	}
	if renderSeenZ0 != cleanB64 {
		t.Fatalf("expected /v1/render to receive decontaminated clean Z0")
	}
	if len(results) != 1 || len(results[0].DOM.Nodes) != 1 {
		t.Fatalf("unexpected final DOM nodes: %+v", results)
	}
	failExclusion.Store(true)
	_, _, err = orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "001.png", PNGBytes: rawPNG, Width: 120, Height: 120},
	}, TranslateBatchOptions{WorkTitle: "Decontam Failure", ChapterTitle: "Ch1"})
	if err == nil || renderCalls.Load() != 1 {
		t.Fatalf("failed excluded restoration reached render: calls=%d err=%v", renderCalls.Load(), err)
	}

	// Also verify finishRestoration still re-runs RestorePage when a node is rejected AFTER
	// restoration (e.g., unchanged surface text or streaming/retranslate fallback).
	failExclusion.Store(false)
	restoredBoth := dom.PageDOM{
		SchemaVersion: 1, Width: 120, Height: 120, FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{ID: "node_001", Track: "primary", BBox: []int{10, 10, 40, 40}, Patches: dom.PatchLayers{ROI: []int{10, 10, 40, 40}, CleanZ0PNGB64: contaminatedB64}},
			{ID: "node_002", Track: "aside", BBox: []int{42, 12, 24, 24}, Patches: dom.PatchLayers{ROI: []int{42, 12, 24, 24}, CleanZ0PNGB64: contaminatedB64}},
		},
	}
	translatedPostReject := dom.PageDOM{
		SchemaVersion: 1, Width: 120, Height: 120, FormatProfile: "manga_rtl",
		Nodes:           []dom.TextNode{{ID: "node_001", Track: "primary", BBox: []int{10, 10, 40, 40}, TargetText: "译文"}},
		RejectedRegions: []dom.RejectedRegion{{ID: "node_002", BBox: []int{42, 12, 24, 24}, Reason: "unchanged_surface_text"}},
	}
	unit := archive.VirtualUnit{Name: "001.png", PNGBytes: rawPNG}
	finished, fErr := orch.finishRestoration(context.Background(), unit, nil, TranslateBatchOptions{FormatProfile: "manga_rtl", TargetLang: "zh-CN"}, "tok-decontam", false, restoredBoth, translatedPostReject)
	if fErr != nil {
		t.Fatalf("finishRestoration post-restore decontamination failed: %v", fErr)
	}
	if len(finished.Nodes) != 1 || finished.Nodes[0].Patches.CleanZ0PNGB64 != cleanB64 {
		t.Fatalf("expected finishRestoration to decontaminate overlapping post-restore rejection, got %+v", finished.Nodes)
	}
	failExclusion.Store(true)
	_, fErr = orch.finishRestoration(context.Background(), unit, nil, TranslateBatchOptions{FormatProfile: "manga_rtl", TargetLang: "zh-CN"}, "tok-decontam", false, restoredBoth, translatedPostReject)
	if fErr == nil || !strings.Contains(fErr.Error(), "excluding rejected regions") {
		t.Fatalf("expected finishRestoration exclusion failure to propagate, got %v", fErr)
	}
}

func TestMergeTranslatedLayoutRequiresAllTranslatedGeometry(t *testing.T) {
	translated := dom.PageDOM{Width: 40, Height: 40, Nodes: []dom.TextNode{
		{ID: "a", BBox: []int{1, 1, 10, 10}, SourceLines: [][]int{{2, 2, 9, 7}}, TargetText: "译文"},
	}}
	for name, nodes := range map[string][]dom.TextNode{
		"missing node": nil,
		"changed crop": {{ID: "a", BBox: []int{1, 1, 10, 10}, SourceLines: [][]int{{3, 2, 9, 7}}}},
	} {
		t.Run(name, func(t *testing.T) {
			restored := dom.PageDOM{Width: 40, Height: 40, Nodes: nodes}
			if err := mergeTranslatedLayout(&restored, translated, "zh-CN"); err == nil {
				t.Fatal("mismatched restored geometry became a renderable translation")
			}
		})
	}
}

type feedbackCompressionBackend struct {
	mu    sync.Mutex
	calls [][]narrative.ScriptNodeInput
}

func (*feedbackCompressionBackend) ReviewCompression(_ context.Context, _ string, candidates []narrative.CompressionCandidate) (map[string]bool, error) {
	reviewed := make(map[string]bool)
	for _, c := range candidates {
		reviewed[c.ID] = true
	}
	return reviewed, nil
}

func (*feedbackCompressionBackend) TranscribeNodes(_ context.Context, _ []narrative.SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return nil, nil
}

func (*feedbackCompressionBackend) OrderSourceLines(_ context.Context, r narrative.SourceNodeRequest, lines []string) (narrative.SourceLineOrder, error) {
	return narrative.SourceLineOrder{ID: r.ID}, nil
}

func (*feedbackCompressionBackend) PerceivePage(_ context.Context, _ string, nodes []narrative.NodeTranslationRequest) (narrative.PagePerception, error) {
	out := make([]narrative.PerceivedNode, len(nodes))
	order := make([]string, len(nodes))
	for i, n := range nodes {
		order[i] = n.ID
		src := "はい"
		if n.ID == "n1" {
			src = "本当に？"
		}
		out[i] = narrative.PerceivedNode{ID: n.ID, IsText: true, Role: "dialogue", SourceText: src}
	}
	return narrative.PagePerception{Nodes: out, ReadingOrder: order}, nil
}

func (*feedbackCompressionBackend) PlanChapter(_ context.Context, _ string, _ narrative.ChapterPlanInput) (narrative.ChapterPlan, error) {
	return narrative.ChapterPlan{}, nil
}

func (b *feedbackCompressionBackend) LocalizeScript(_ context.Context, _ string, input narrative.ScriptLocalizationInput) ([]narrative.ScriptTurnResult, error) {
	b.mu.Lock()
	b.calls = append(b.calls, input.Nodes)
	callNum := len(b.calls)
	b.mu.Unlock()

	out := make([]narrative.ScriptTurnResult, 0, len(input.Nodes))
	for _, n := range input.Nodes {
		if callNum >= 2 && n.ID == "n1" {
			out = append(out, narrative.ScriptTurnResult{
				ID:             n.ID,
				Intent:         "short",
				TargetSegments: []string{"短译"},
			})
			continue
		}
		if n.ID == "n1" {
			out = append(out, narrative.ScriptTurnResult{
				ID:             n.ID,
				Intent:         "long",
				TargetSegments: []string{"这是一段超出预算长度很多很多的译文"},
			})
		} else {
			out = append(out, narrative.ScriptTurnResult{
				ID:             n.ID,
				Intent:         "yes",
				TargetSegments: []string{"是的"},
			})
		}
	}
	return out, nil
}

func TestTranslatePagesFeedbackCompressionAndSelectiveRerender(t *testing.T) {
	t.Run("larger type", func(t *testing.T) { checkCompressionRender(t, 23) })
	t.Run("same size keeps full draft", func(t *testing.T) { checkCompressionRender(t, 12) })
}

func checkCompressionRender(t *testing.T, trialSize float64) {
	t.Helper()
	rawPNG := makeEngineTestPNG(120, 120)
	rawB64 := base64.StdEncoding.EncodeToString(rawPNG)
	z0B64 := base64.StdEncoding.EncodeToString(makeEngineTestPNG(20, 20))
	var renderReqs []RenderRequest
	var mu sync.Mutex

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/check_seam":
			_ = json.NewEncoder(w).Encode(map[string]bool{"needs_stitch": false})
		case "/v1/detect_layout":
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: "tok-compress",
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         120,
					Height:        120,
					FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{ID: "n1", Track: "primary", BBox: []int{10, 10, 40, 40}, SourceText: "本当に？", CharBudgetMax: 4, Style: dom.StyleSpec{SourceFontSizePx: 25.0}},
						{ID: "n2", Track: "primary", BBox: []int{60, 10, 40, 40}, SourceText: "はい", CharBudgetMax: 10, Style: dom.StyleSpec{SourceFontSizePx: 25.0}},
					},
				},
			})
		case "/v1/restore_page":
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				CleanPreviewPNGB64: rawB64,
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         120,
					Height:        120,
					FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{ID: "n1", Track: "primary", BBox: []int{10, 10, 40, 40}, CharBudgetMax: 4, Style: dom.StyleSpec{SourceFontSizePx: 25.0}, Patches: dom.PatchLayers{ROI: []int{10, 10, 40, 40}, CleanZ0PNGB64: z0B64}},
						{ID: "n2", Track: "primary", BBox: []int{60, 10, 40, 40}, CharBudgetMax: 10, Style: dom.StyleSpec{SourceFontSizePx: 25.0}, Patches: dom.PatchLayers{ROI: []int{60, 10, 40, 40}, CleanZ0PNGB64: z0B64}},
					},
				},
			})
		case "/v1/render":
			var req RenderRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Fatal(err)
			}
			mu.Lock()
			renderReqs = append(renderReqs, req)
			callNum := len(renderReqs)
			mu.Unlock()
			outDOM := req.DOM
			outDOM.Nodes = append([]dom.TextNode(nil), req.DOM.Nodes...)
			if callNum == 1 {
				outDOM.Nodes[0].Layout = dom.TypesetLayout{FontSize: 12.0}
				outDOM.Nodes[0].Patches.RenderedZ1PNGB64 = "z1-n1-initial"
				outDOM.Nodes[0].Patches.RenderFingerprint = "fp-n1-initial"
				outDOM.Nodes[1].Layout = dom.TypesetLayout{FontSize: 24.0}
				outDOM.Nodes[1].Patches.RenderedZ1PNGB64 = "z1-n2-cached"
				outDOM.Nodes[1].Patches.RenderFingerprint = "fp-n2-cached"
			} else {
				outDOM.Nodes[0].Layout = dom.TypesetLayout{FontSize: trialSize}
				outDOM.Nodes[0].Patches.RenderedZ1PNGB64 = "z1-n1-compressed"
				outDOM.Nodes[0].Patches.RenderFingerprint = "fp-n1-compressed"
			}
			_ = json.NewEncoder(w).Encode(RenderResponse{DOM: outDOM, CompositePNGB64: rawB64})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "compress.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Default()
	cfg.LLMVision = false
	backend := &feedbackCompressionBackend{}
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, backend))
	_, results, err := orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "001.png", PNGBytes: rawPNG, Width: 120, Height: 120},
	}, TranslateBatchOptions{WorkTitle: "Compress", ChapterTitle: "Ch1"})
	if err != nil {
		t.Fatalf("TranslatePages failed: %v", err)
	}
	if len(backend.calls) != 2 {
		t.Fatalf("expected 2 TranslateNodes calls (initial + shrunk feedback), got %d", len(backend.calls))
	}
	if len(backend.calls[1]) != 1 || backend.calls[1][0].ID != "n1" || !strings.Contains(backend.calls[1][0].Correction, "LAYOUT-SHRUNK") {
		t.Fatalf("unexpected feedback compression request: %+v", backend.calls[1])
	}
	if len(renderReqs) != 2 {
		t.Fatalf("expected 2 Render calls, got %d", len(renderReqs))
	}
	if renderReqs[1].DOM.Nodes[0].Patches.RenderedZ1PNGB64 != "" || renderReqs[1].DOM.Nodes[0].Patches.RenderFingerprint != "" {
		t.Fatalf("expected shrunk node n1 render cache cleared before selective rerender")
	}
	if renderReqs[1].DOM.Nodes[1].Patches.RenderedZ1PNGB64 != "z1-n2-cached" || renderReqs[1].DOM.Nodes[1].Patches.RenderFingerprint != "fp-n2-cached" {
		t.Fatalf("expected untouched node n2 render cache preserved, got %+v", renderReqs[1].DOM.Nodes[1].Patches)
	}
	if trialSize == 12 {
		n := results[0].DOM.Nodes[0]
		if n.TargetText != renderReqs[0].DOM.Nodes[0].TargetText || n.Patches.RenderFingerprint != "fp-n1-initial" {
			t.Fatalf("shortening without a size gain replaced the original: %+v", n)
		}
		return
	}
	if results[0].DOM.Nodes[0].TargetText != "短译" || results[0].DOM.Nodes[0].Layout.FontSize != trialSize {
		t.Fatalf("expected compressed final result on n1, got %+v", results[0].DOM.Nodes[0])
	}
	if results[0].DOM.Nodes[0].Uncertainty.NeedsReview {
		t.Fatalf("expected budget_overflow NeedsReview cleared after successful compression, got %+v", results[0].DOM.Nodes[0].Uncertainty)
	}
}

type causalStreamBackend struct {
	mu           sync.Mutex
	seenTurnsLen []int
	seenTurns    [][]store.DialogueTurn
}

func (*causalStreamBackend) TranscribeNodes(_ context.Context, _ []narrative.SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return nil, nil
}

func (*causalStreamBackend) OrderSourceLines(_ context.Context, r narrative.SourceNodeRequest, _ []string) (narrative.SourceLineOrder, error) {
	return narrative.SourceLineOrder{ID: r.ID}, nil
}

func (*causalStreamBackend) PerceivePage(_ context.Context, _ string, nodes []narrative.NodeTranslationRequest) (narrative.PagePerception, error) {
	out := make([]narrative.PerceivedNode, len(nodes))
	order := make([]string, len(nodes))
	for i, n := range nodes {
		order[i] = n.ID
		out[i] = narrative.PerceivedNode{ID: n.ID, IsText: true, Role: "dialogue", SourceText: n.SourceText}
	}
	return narrative.PagePerception{Nodes: out, ReadingOrder: order}, nil
}

func (*causalStreamBackend) PlanChapter(_ context.Context, _ string, _ narrative.ChapterPlanInput) (narrative.ChapterPlan, error) {
	return narrative.ChapterPlan{}, nil
}

func (b *causalStreamBackend) LocalizeScript(_ context.Context, _ string, input narrative.ScriptLocalizationInput) ([]narrative.ScriptTurnResult, error) {
	b.mu.Lock()
	copied := append([]store.DialogueTurn(nil), input.PrecedingDialogue...)
	b.seenTurnsLen = append(b.seenTurnsLen, len(copied))
	b.seenTurns = append(b.seenTurns, copied)
	b.mu.Unlock()

	out := make([]narrative.ScriptTurnResult, 0, len(input.Nodes))
	for _, n := range input.Nodes {
		tgt := "第一段台词"
		if n.ID == "u1_n1" {
			tgt = "第二段接续台词"
		}
		out = append(out, narrative.ScriptTurnResult{
			ID:             n.ID,
			Intent:         "line",
			TargetSegments: []string{tgt},
		})
	}
	return out, nil
}

func TestTranslatePageStreamSeamStitchAndCausalOrder(t *testing.T) {
	slice0 := makeColorTestPNG(60, 80, color.NRGBA{R: 240, G: 240, B: 240, A: 255})
	slice1 := makeColorTestPNG(60, 80, color.NRGBA{R: 220, G: 220, B: 220, A: 255})
	page2 := makeColorTestPNG(60, 80, color.NRGBA{R: 200, G: 200, B: 200, A: 255})

	var seamCalls atomic.Int32
	var detectNames []string
	var mu sync.Mutex

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/check_seam":
			n := seamCalls.Add(1)
			_ = json.NewEncoder(w).Encode(map[string]bool{"needs_stitch": n%2 == 1})
		case "/v1/detect_layout":
			var req AnalyzeRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Fatal(err)
			}
			isStitched := len(req.SeamSlices) == 2
			unitTag := "u1"
			h := 80
			nodeID := "u1_n1"
			if isStitched {
				unitTag = "u0"
				h = 160
				nodeID = "u0_n1"
				// Delay stitched unit slightly so worker pool would overtake if causal ordering wasn't enforced!
				time.Sleep(15 * time.Millisecond)
			}
			mu.Lock()
			detectNames = append(detectNames, unitTag)
			mu.Unlock()
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: "tok-" + unitTag,
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         60,
					Height:        h,
					FormatProfile: "webtoon_ltr",
					SeamSlices:    req.SeamSlices,
					Nodes: []dom.TextNode{{
						ID:            nodeID,
						Track:         "primary",
						BBox:          []int{5, 5, 30, 30},
						SourceText:    "おはようございます",
						CharBudgetMax: 16,
					}},
				},
			})
		case "/v1/restore_page":
			var req RestoreRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Fatal(err)
			}
			nodeID := "u1_n1"
			h := 80
			if req.LayoutToken == "tok-u0" {
				nodeID = "u0_n1"
				h = 160
			}
			rawB64 := base64.StdEncoding.EncodeToString(page2)
			z0B64 := base64.StdEncoding.EncodeToString(makeEngineTestPNG(20, 20))
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				CleanPreviewPNGB64: rawB64,
				DOM: dom.PageDOM{
					SchemaVersion: 1,
					Width:         60,
					Height:        h,
					FormatProfile: "webtoon_ltr",
					SeamSlices:    req.SeamSlices,
					Nodes: []dom.TextNode{{
						ID:      nodeID,
						Track:   "primary",
						BBox:    []int{5, 5, 30, 30},
						Patches: dom.PatchLayers{ROI: []int{5, 5, 20, 20}, CleanZ0PNGB64: z0B64},
					}},
				},
			})
		case "/v1/render":
			var req RenderRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Fatal(err)
			}
			var slices []string
			for range req.DOM.SeamSlices {
				slices = append(slices, base64.StdEncoding.EncodeToString(slice0))
			}
			req.DOM.Metrics.RenderMs = 1
			_ = json.NewEncoder(w).Encode(RenderResponse{
				DOM:             req.DOM,
				CompositePNGB64: req.RawImagePNGB64,
				SlicePNGsB64:    slices,
			})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "stream_causal.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Default()
	cfg.LLMVision = false
	cfg.MaxConcurrency = 4
	backend := &causalStreamBackend{}
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, backend))

	newStream := func() chan StreamPageItem {
		stream := make(chan StreamPageItem, 3)
		stream <- StreamPageItem{Index: 0, Total: 3, Page: archive.InputPage{Filename: "001.png", PNGBytes: slice0, Width: 60, Height: 80}}
		stream <- StreamPageItem{Index: 1, Total: 3, Page: archive.InputPage{Filename: "002.png", PNGBytes: slice1, Width: 60, Height: 80}}
		stream <- StreamPageItem{Index: 2, Total: 3, Page: archive.InputPage{Filename: "003.png", PNGBytes: page2, Width: 60, Height: 80, Blake3Hash: "page2"}}
		close(stream)
		return stream
	}

	_, results, err := orch.TranslatePageStream(context.Background(), 3, newStream(), TranslateBatchOptions{
		WorkTitle:    "CausalStream",
		ChapterTitle: "Ch1",
	})
	if err != nil {
		t.Fatalf("TranslatePageStream failed: %v", err)
	}
	if len(results) != 2 {
		t.Fatalf("expected 2 virtual units (stitched 001__002 + 003), got %d", len(results))
	}
	if results[0].Filename != "001__002.png" || len(results[0].SliceEntries) != 2 {
		t.Fatalf("expected first unit stitched with 2 slices, got name=%q slices=%d", results[0].Filename, len(results[0].SliceEntries))
	}
	if len(detectNames) != 2 {
		t.Fatalf("expected 2 DetectLayout calls, got %v", detectNames)
	}
	if len(backend.seenTurnsLen) != 2 || backend.seenTurnsLen[0] != 0 || backend.seenTurnsLen[1] != 1 {
		t.Fatalf("expected causal dialogue turns [0, 1] across units, got %v", backend.seenTurnsLen)
	}
	if backend.seenTurns[1][0].TargetText != "第一段台词" {
		t.Fatalf("expected unit 0 translation in unit 1 priorTurns, got %+v", backend.seenTurns[1])
	}
	_, resumed, err := orch.TranslatePageStream(context.Background(), 3, newStream(), TranslateBatchOptions{
		WorkTitle: "CausalStream", ChapterTitle: "Ch1", Resume: true,
	})
	if err != nil || len(resumed) != 2 || len(resumed[0].SliceEntries) != 2 || resumed[0].PageID != results[0].PageID {
		t.Fatalf("stitched unit was not resumed and sliced: %+v, %v", resumed, err)
	}
	if len(detectNames) != 2 || len(backend.seenTurnsLen) != 2 {
		t.Fatalf("resume repeated detection or model calls: %v, %v", detectNames, backend.seenTurnsLen)
	}
}

func makeColoredEngineTestPNG(w, h int, c color.NRGBA) []byte {
	img := image.NewNRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			img.SetNRGBA(x, y, c)
		}
	}
	var buf bytes.Buffer
	_ = png.Encode(&buf, img)
	return buf.Bytes()
}

func TestTranslatePagesDispatchesStrictlyInPageOrderWithSingleConcurrency(t *testing.T) {
	p0 := makeColoredEngineTestPNG(60, 80, color.NRGBA{R: 10, G: 20, B: 30, A: 255})
	p1 := makeColoredEngineTestPNG(60, 80, color.NRGBA{R: 40, G: 50, B: 60, A: 255})
	p2 := makeColoredEngineTestPNG(60, 80, color.NRGBA{R: 70, G: 80, B: 90, A: 255})
	p3 := makeColoredEngineTestPNG(60, 80, color.NRGBA{R: 100, G: 110, B: 120, A: 255})
	b64ByIdx := []string{
		base64.StdEncoding.EncodeToString(p0),
		base64.StdEncoding.EncodeToString(p1),
		base64.StdEncoding.EncodeToString(p2),
		base64.StdEncoding.EncodeToString(p3),
	}
	z0B64 := base64.StdEncoding.EncodeToString(makeColoredEngineTestPNG(20, 20, color.NRGBA{R: 255, G: 255, B: 255, A: 255}))

	var mu sync.Mutex
	var detectSeen = make(map[int]bool)
	var activeRestore, maxActiveRestore atomic.Int32

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/check_seam":
			_ = json.NewEncoder(w).Encode(map[string]bool{"needs_stitch": false})
		case "/v1/detect_layout":
			var req AnalyzeRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			found := -1
			for idx, b := range b64ByIdx {
				if req.ImagePNGB64 == b {
					found = idx
					break
				}
			}
			mu.Lock()
			detectSeen[found] = true
			mu.Unlock()
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: fmt.Sprintf("tok-%d", found),
				DOM: dom.PageDOM{
					SchemaVersion: 1, Width: 60, Height: 80, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{{
						ID: "n1", BBox: []int{5, 5, 20, 20}, SourceText: "こんにちは",
						Patches: dom.PatchLayers{ROI: []int{5, 5, 20, 20}},
					}},
				},
			})
		case "/v1/restore_page":
			cur := activeRestore.Add(1)
			for {
				prev := maxActiveRestore.Load()
				if cur <= prev || maxActiveRestore.CompareAndSwap(prev, cur) {
					break
				}
			}
			time.Sleep(10 * time.Millisecond)
			activeRestore.Add(-1)
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				CleanPreviewPNGB64: b64ByIdx[0],
				DOM: dom.PageDOM{
					SchemaVersion: 1, Width: 60, Height: 80, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{{
						ID: "n1", BBox: []int{5, 5, 20, 20}, SourceText: "こんにちは",
						Patches: dom.PatchLayers{ROI: []int{5, 5, 20, 20}, CleanZ0PNGB64: z0B64},
					}},
				},
			})
		case "/v1/render":
			var req RenderRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			_ = json.NewEncoder(w).Encode(RenderResponse{DOM: req.DOM, CompositePNGB64: b64ByIdx[0]})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "order.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Default()
	cfg.LLMVision = false
	cfg.MaxConcurrency = 1
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, &causalStreamBackend{}))

	_, results, err := orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "001.png", PNGBytes: p0, Width: 60, Height: 80},
		{Filename: "002.png", PNGBytes: p1, Width: 60, Height: 80},
		{Filename: "003.png", PNGBytes: p2, Width: 60, Height: 80},
		{Filename: "004.png", PNGBytes: p3, Width: 60, Height: 80},
	}, TranslateBatchOptions{WorkTitle: "Ordered", ChapterTitle: "Ch1"})
	if err != nil {
		t.Fatalf("TranslatePages failed: %v", err)
	}
	if len(results) != 4 {
		t.Fatalf("expected 4 results, got %d", len(results))
	}
	wantFiles := []string{"001.png", "002.png", "003.png", "004.png"}
	for i, wf := range wantFiles {
		if results[i].Filename != wf {
			t.Fatalf("expected strict result order %v, got idx %d=%q", wantFiles, i, results[i].Filename)
		}
		if !detectSeen[i] {
			t.Fatalf("missing DetectLayout for page %d", i)
		}
	}
	if maxActiveRestore.Load() > 1 {
		t.Fatalf("expected GPU RestorePage concurrency <= 1 with MaxConcurrency=1, got %d", maxActiveRestore.Load())
	}
}

func TestRetranslateAndRerenderRescueUnrestoredLayoutDetectedPage(t *testing.T) {
	rawPNG := makeColoredEngineTestPNG(80, 100, color.NRGBA{R: 15, G: 15, B: 15, A: 255})
	rawB64 := base64.StdEncoding.EncodeToString(rawPNG)
	z0B64 := base64.StdEncoding.EncodeToString(makeColoredEngineTestPNG(24, 24, color.NRGBA{R: 15, G: 15, B: 15, A: 255}))

	var analyzeCalls atomic.Int32
	var renderSawCleanZ0 atomic.Bool
	var renderSawWhiteInk atomic.Bool

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/analyze":
			analyzeCalls.Add(1)
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				CleanPreviewPNGB64: rawB64,
				DOM: dom.PageDOM{
					SchemaVersion: 1, Width: 80, Height: 100, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{{
						ID: "n1", BBox: []int{10, 10, 24, 24}, SourceText: "違う…",
						Style:   dom.StyleSpec{Orientation: "vertical", FgColorRGBA: []int{252, 252, 252, 255}},
						Patches: dom.PatchLayers{ROI: []int{10, 10, 24, 24}, CleanZ0PNGB64: z0B64, StrokeAlphaPNGB64: z0B64},
					}},
				},
			})
		case "/v1/render":
			var req RenderRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			if len(req.DOM.Nodes) == 1 {
				renderSawCleanZ0.Store(req.DOM.Nodes[0].Patches.CleanZ0PNGB64 != "")
				fg := req.DOM.Nodes[0].Style.FgColorRGBA
				renderSawWhiteInk.Store(len(fg) >= 3 && fg[0] > 200)
			}
			_ = json.NewEncoder(w).Encode(RenderResponse{DOM: req.DOM, CompositePNGB64: rawB64})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "rescue.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	work, err := st.EnsureWork(context.Background(), "RescueWork", "auto", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	// Simulate an interrupted job page stuck at layout_detected with empty clean_z0 & default black ink
	unrestoredDOM := dom.PageDOM{
		SchemaVersion: 1, Width: 80, Height: 100, FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{{
			ID: "n1", BBox: []int{10, 10, 24, 24}, SourceText: "違う…",
			Style:   dom.StyleSpec{Orientation: "vertical", FgColorRGBA: []int{12, 12, 14, 255}},
			Patches: dom.PatchLayers{ROI: []int{10, 10, 24, 24}},
		}},
	}
	pageID, err := st.SavePage(context.Background(), work.ID, "Ch1", 0, "019.png", "h19", unrestoredDOM, rawPNG, []byte{}, "layout_detected")
	if err != nil {
		t.Fatal(err)
	}

	cfg := config.Default()
	cfg.LLMVision = false
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, &causalStreamBackend{}))

	rec, err := orch.RetranslateStoredPage(context.Background(), pageID, "zh-CN", "")
	if err != nil {
		t.Fatalf("RetranslateStoredPage failed: %v", err)
	}
	if analyzeCalls.Load() != 1 {
		t.Fatalf("expected /v1/analyze called once to restore layout_detected page, got %d", analyzeCalls.Load())
	}
	if !renderSawCleanZ0.Load() || !renderSawWhiteInk.Load() {
		t.Fatalf("expected /v1/render to receive restored clean_z0 and white ink style, got cleanZ0=%v whiteInk=%v", renderSawCleanZ0.Load(), renderSawWhiteInk.Load())
	}
	if len(rec.CompositePNG) == 0 || rec.DOM.Nodes[0].Patches.CleanZ0PNGB64 == "" {
		t.Fatalf("expected persisted composite PNG and clean_z0 after rescue")
	}

	// Second retranslate on the now-restored page must NOT re-run /v1/analyze
	if _, err := orch.RetranslateStoredPage(context.Background(), pageID, "zh-CN", ""); err != nil {
		t.Fatalf("second RetranslateStoredPage failed: %v", err)
	}
	if analyzeCalls.Load() != 1 {
		t.Fatalf("expected cached restored page not to re-run /v1/analyze, got %d calls", analyzeCalls.Load())
	}

	// Also verify RerenderStoredPage rescues an unrestored layout_detected page
	pageID2, err := st.SavePage(context.Background(), work.ID, "Ch1", 1, "020.png", "h20", unrestoredDOM, rawPNG, []byte{}, "layout_detected")
	if err != nil {
		t.Fatal(err)
	}
	editedDOM := unrestoredDOM
	editedDOM.Nodes = append([]dom.TextNode(nil), unrestoredDOM.Nodes...)
	editedDOM.Nodes[0].TargetText = "不对…"
	rec2, err := orch.RerenderStoredPage(context.Background(), pageID2, editedDOM, "zh-CN", false, "")
	if err != nil {
		t.Fatalf("RerenderStoredPage rescue failed: %v", err)
	}
	if analyzeCalls.Load() != 2 {
		t.Fatalf("expected RerenderStoredPage to trigger /v1/analyze on unrestored page, got %d calls", analyzeCalls.Load())
	}
	if rec2.DOM.Nodes[0].TargetText != "不对…" || rec2.DOM.Nodes[0].Patches.CleanZ0PNGB64 == "" {
		t.Fatalf("expected rescued RerenderStoredPage to preserve patch text and restored clean_z0, got %+v", rec2.DOM.Nodes[0])
	}
}
