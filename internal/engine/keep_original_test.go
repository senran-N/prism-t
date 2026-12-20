package engine

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"image/color"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"testing"

	"prism-t/internal/archive"
	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

type keepOriginalPipelineBackend struct {
	mu           sync.Mutex
	perceivedIDs []string
	plannedIDs   []string
	localizedIDs []string
	stage1KeepID string
}

func (*keepOriginalPipelineBackend) TranscribeNodes(_ context.Context, _ []narrative.SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return nil, nil
}

func (*keepOriginalPipelineBackend) OrderSourceLines(_ context.Context, r narrative.SourceNodeRequest, _ []string) (narrative.SourceLineOrder, error) {
	return narrative.SourceLineOrder{ID: r.ID}, nil
}

func (b *keepOriginalPipelineBackend) PerceivePage(_ context.Context, _ string, nodes []narrative.NodeTranslationRequest) (narrative.PagePerception, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	out := make([]narrative.PerceivedNode, len(nodes))
	order := make([]string, len(nodes))
	for i, n := range nodes {
		b.perceivedIDs = append(b.perceivedIDs, n.ID)
		order[i] = n.ID
		if n.ID == b.stage1KeepID {
			out[i] = narrative.PerceivedNode{
				ID:           n.ID,
				IsText:       true,
				KeepOriginal: true,
				Role:         "sign",
				SourceText:   "第13話",
				Reason:       "readable hanzi chapter header",
			}
			continue
		}
		out[i] = narrative.PerceivedNode{
			ID:         n.ID,
			IsText:     true,
			Role:       "dialogue",
			SourceText: "おはよう",
			Speaker:    "主角",
		}
	}
	return narrative.PagePerception{Nodes: out, ReadingOrder: order}, nil
}

func (b *keepOriginalPipelineBackend) PlanChapter(_ context.Context, _ string, input narrative.ChapterPlanInput) (narrative.ChapterPlan, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	for _, pg := range input.Pages {
		for _, l := range pg.Lines {
			b.plannedIDs = append(b.plannedIDs, l.ID)
		}
	}
	return narrative.ChapterPlan{ChapterSummary: "主角问候。"}, nil
}

func (b *keepOriginalPipelineBackend) LocalizeScript(_ context.Context, _ string, input narrative.ScriptLocalizationInput) ([]narrative.ScriptTurnResult, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	out := make([]narrative.ScriptTurnResult, len(input.Nodes))
	for i, n := range input.Nodes {
		b.localizedIDs = append(b.localizedIDs, n.ID)
		out[i] = narrative.ScriptTurnResult{
			ID:             n.ID,
			TargetSegments: []string{"早上好"},
		}
	}
	return out, nil
}

func TestOrchestratorStage1KeepOriginalExcludesFromRestorePage(t *testing.T) {
	rawPNG := makeWindowTestPNG(t, 120, 160)
	rawB64 := base64.StdEncoding.EncodeToString(rawPNG)

	var mu sync.Mutex
	var restoreExcludes [][]string

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.RequestURI() {
		case "/v1/analyze?stage=layout":
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: "tok_stage1_keep",
				DOM: dom.PageDOM{
					Width: 120, Height: 160, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{ID: "node_title", ReadingOrder: 0, Track: "aside", BBox: []int{5, 5, 40, 20}, BubbleKind: "floating_sfx", RecognitionPending: true},
						{ID: "node_dlg", ReadingOrder: 1, Track: "primary", BBox: []int{50, 40, 50, 60}, BubbleKind: "speech_oval", RecognitionPending: true, CharBudgetMax: 16},
					},
				},
			})
		case "/v1/analyze?stage=restore":
			var req RestoreRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Error(err)
				return
			}
			mu.Lock()
			restoreExcludes = append(restoreExcludes, append([]string(nil), req.ExcludeNodeIDs...))
			mu.Unlock()
			nodes := []dom.TextNode{
				{
					ID: "node_dlg", ReadingOrder: 1, Track: "primary",
					BBox: []int{50, 40, 50, 60}, BubbleKind: "speech_oval", CharBudgetMax: 16,
					Patches: dom.PatchLayers{ROI: []int{50, 40, 50, 60}, CleanZ0PNGB64: rawB64},
				},
			}
			if !slices.Contains(req.ExcludeNodeIDs, "node_title") {
				nodes = append(nodes, dom.TextNode{
					ID: "node_title", ReadingOrder: 0, Track: "aside",
					BBox: []int{5, 5, 40, 20}, BubbleKind: "floating_sfx",
					Patches: dom.PatchLayers{ROI: []int{5, 5, 40, 20}, CleanZ0PNGB64: rawB64},
				})
			}
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				DOM:                dom.PageDOM{Width: 120, Height: 160, FormatProfile: "manga_rtl", Nodes: nodes},
				CleanPreviewPNGB64: rawB64,
			})
		case "/v1/render":
			var req RenderRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			_ = json.NewEncoder(w).Encode(RenderResponse{CompositePNGB64: rawB64, DOM: req.DOM})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "orch_stage1_keep.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Config{LLMVision: true, TargetLang: "zh-CN", MaxConcurrency: 1}
	backend := &keepOriginalPipelineBackend{stage1KeepID: "node_title"}
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, backend))

	_, results, err := orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "001.png", PNGBytes: rawPNG, Width: 120, Height: 160},
	}, TranslateBatchOptions{WorkTitle: "Stage1Keep", ChapterTitle: "Ch13", FormatProfile: "manga_rtl", TargetLang: "zh-CN"})
	if err != nil {
		t.Fatalf("TranslatePages: %v", err)
	}
	if len(restoreExcludes) != 1 || !slices.Equal(restoreExcludes[0], []string{"node_title"}) {
		t.Fatalf("expected single RestorePage excluding [node_title], got %v", restoreExcludes)
	}
	if slices.Contains(backend.localizedIDs, "node_title") {
		t.Fatalf("Stage-3 unexpectedly localized keep_original node: %v", backend.localizedIDs)
	}
	gotDOM := results[0].DOM
	if len(gotDOM.Nodes) != 1 || gotDOM.Nodes[0].ID != "node_dlg" {
		t.Fatalf("expected only node_dlg in final DOM, got %+v", gotDOM.Nodes)
	}
	if len(gotDOM.RejectedRegions) != 1 || gotDOM.RejectedRegions[0].ID != "node_title" || !strings.HasPrefix(gotDOM.RejectedRegions[0].Reason, "keep_original:") {
		t.Fatalf("expected node_title in RejectedRegions with keep_original reason, got %+v", gotDOM.RejectedRegions)
	}
}

func TestOrchestratorPresetKeepOriginalExcludesFromRestoreMergesAndFinishes(t *testing.T) {
	rawPNG := makeWindowTestPNG(t, 120, 160)
	rawB64 := base64.StdEncoding.EncodeToString(rawPNG)
	contaminatedB64 := base64.StdEncoding.EncodeToString(makeColorTestPNG(20, 20, color.NRGBA{R: 150, G: 0, B: 0, A: 255}))
	cleanB64 := base64.StdEncoding.EncodeToString(makeColorTestPNG(20, 20, color.NRGBA{R: 252, G: 252, B: 252, A: 255}))

	var mu sync.Mutex
	var restoreExcludes [][]string

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.RequestURI() {
		case "/v1/analyze?stage=layout":
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: "tok_preset_keep",
				DOM: dom.PageDOM{
					Width: 120, Height: 160, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{ID: "node_keep", ReadingOrder: 0, Track: "aside", BBox: []int{40, 42, 30, 20}, BubbleKind: "floating_sfx", SourceText: "第13話", KeepOriginal: true},
						{ID: "node_dlg", ReadingOrder: 1, Track: "primary", BBox: []int{50, 40, 50, 60}, BubbleKind: "speech_oval", RecognitionPending: true, CharBudgetMax: 16},
					},
				},
			})
		case "/v1/analyze?stage=restore":
			var req RestoreRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Error(err)
				return
			}
			mu.Lock()
			restoreExcludes = append(restoreExcludes, append([]string(nil), req.ExcludeNodeIDs...))
			mu.Unlock()
			z0 := contaminatedB64
			if slices.Contains(req.ExcludeNodeIDs, "node_keep") {
				z0 = cleanB64
			}
			nodes := []dom.TextNode{
				{
					ID: "node_dlg", ReadingOrder: 1, Track: "primary",
					BBox: []int{50, 40, 50, 60}, BubbleKind: "speech_oval", CharBudgetMax: 16,
					Patches: dom.PatchLayers{ROI: []int{50, 40, 50, 60}, CleanZ0PNGB64: z0},
				},
			}
			if !slices.Contains(req.ExcludeNodeIDs, "node_keep") {
				nodes = append(nodes, dom.TextNode{
					ID: "node_keep", ReadingOrder: 0, Track: "aside",
					BBox: []int{40, 42, 30, 20}, BubbleKind: "floating_sfx",
					Patches: dom.PatchLayers{ROI: []int{40, 42, 30, 20}, CleanZ0PNGB64: contaminatedB64},
				})
			}
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				DOM:                dom.PageDOM{Width: 120, Height: 160, FormatProfile: "manga_rtl", Nodes: nodes},
				CleanPreviewPNGB64: rawB64,
			})
		case "/v1/render":
			var req RenderRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			_ = json.NewEncoder(w).Encode(RenderResponse{CompositePNGB64: rawB64, DOM: req.DOM})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "orch_preset_keep.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Config{LLMVision: true, TargetLang: "zh-CN", MaxConcurrency: 1}
	backend := &keepOriginalPipelineBackend{}
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, backend))

	_, results, err := orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "001.png", PNGBytes: rawPNG, Width: 120, Height: 160},
	}, TranslateBatchOptions{WorkTitle: "PresetKeep", ChapterTitle: "Ch13", FormatProfile: "manga_rtl", TargetLang: "zh-CN"})
	if err != nil {
		t.Fatalf("TranslatePages with pre-set KeepOriginal: %v", err)
	}
	if len(restoreExcludes) != 1 || !slices.Equal(restoreExcludes[0], []string{"node_keep"}) {
		t.Fatalf("expected RestorePage excluding [node_keep], got %v", restoreExcludes)
	}
	if slices.Contains(backend.perceivedIDs, "node_keep") || slices.Contains(backend.plannedIDs, "node_keep") || slices.Contains(backend.localizedIDs, "node_keep") {
		t.Fatalf("LLM stages must never receive pre-set KeepOriginal node: perceived=%v planned=%v localized=%v",
			backend.perceivedIDs, backend.plannedIDs, backend.localizedIDs)
	}
	gotDOM := results[0].DOM
	if len(gotDOM.Nodes) != 2 {
		t.Fatalf("expected both node_keep and node_dlg in final DOM, got %+v", gotDOM.Nodes)
	}
	if gotDOM.Nodes[0].ID != "node_keep" || !gotDOM.Nodes[0].KeepOriginal || gotDOM.Nodes[0].TargetText != "" || gotDOM.Nodes[0].Patches.CleanZ0PNGB64 != "" {
		t.Fatalf("pre-set KeepOriginal node was corrupted: %+v", gotDOM.Nodes[0])
	}
	if gotDOM.Nodes[1].ID != "node_dlg" || gotDOM.Nodes[1].TargetText != "早上好" || gotDOM.Nodes[1].Patches.CleanZ0PNGB64 != cleanB64 {
		t.Fatalf("translated node missing expected clean Z0 or text: %+v", gotDOM.Nodes[1])
	}

	// Verify finishRestoration also decontaminates when an already-restored node overlaps a KeepOriginal node.
	restoredBoth := dom.PageDOM{
		Width: 120, Height: 160, FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{ID: "node_keep", BBox: []int{40, 42, 30, 20}, Patches: dom.PatchLayers{ROI: []int{40, 42, 30, 20}, CleanZ0PNGB64: contaminatedB64}},
			{ID: "node_dlg", BBox: []int{50, 40, 50, 60}, Patches: dom.PatchLayers{ROI: []int{50, 40, 50, 60}, CleanZ0PNGB64: contaminatedB64}},
		},
	}
	translatedWithKeep := dom.PageDOM{
		Width: 120, Height: 160, FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{ID: "node_keep", ReadingOrder: 0, BBox: []int{40, 42, 30, 20}, SourceText: "第13話", KeepOriginal: true},
			{ID: "node_dlg", ReadingOrder: 1, BBox: []int{50, 40, 50, 60}, TargetText: "早上好"},
		},
	}
	finished, err := orch.finishRestoration(
		context.Background(),
		archive.VirtualUnit{Name: "001.png", PNGBytes: rawPNG},
		nil,
		TranslateBatchOptions{FormatProfile: "manga_rtl", TargetLang: "zh-CN"},
		"tok_preset_keep",
		false,
		restoredBoth,
		translatedWithKeep,
	)
	if err != nil {
		t.Fatalf("finishRestoration overlapping KeepOriginal: %v", err)
	}
	if len(finished.Nodes) != 2 || !finished.Nodes[0].KeepOriginal || finished.Nodes[1].Patches.CleanZ0PNGB64 != cleanB64 {
		t.Fatalf("finishRestoration failed to preserve KeepOriginal and decontaminate overlapping node: %+v", finished.Nodes)
	}
	if pageNeedsVisualRestoration("translated", finished) {
		t.Fatalf("pageNeedsVisualRestoration must not flag KeepOriginal node with empty CleanZ0")
	}
}

func TestOrchestratorWindowedKeepOriginalExcludesFromRestorePage(t *testing.T) {
	rawPNG0 := makeWindowTestPNG(t, 120, 160)
	rawPNG1 := makeWindowTestPNG(t, 124, 160)
	rawB640 := base64.StdEncoding.EncodeToString(rawPNG0)
	rawB641 := base64.StdEncoding.EncodeToString(rawPNG1)

	var mu sync.Mutex
	restoreExcludes := make(map[string][]string)

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.RequestURI() {
		case "/v1/analyze?stage=layout":
			var req AnalyzeRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			if req.ImagePNGB64 == rawB640 {
				_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
					LayoutToken: "tok_w0",
					DOM: dom.PageDOM{
						Width: 120, Height: 160, FormatProfile: "manga_rtl",
						Nodes: []dom.TextNode{
							{ID: "p0_title", ReadingOrder: 0, BBox: []int{5, 5, 40, 20}, BubbleKind: "floating_sfx", RecognitionPending: true},
							{ID: "p0_dlg", ReadingOrder: 1, BBox: []int{50, 40, 50, 60}, BubbleKind: "speech_oval", RecognitionPending: true, CharBudgetMax: 16},
						},
					},
				})
				return
			}
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: "tok_w1",
				DOM: dom.PageDOM{
					Width: 124, Height: 160, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{ID: "p1_keep", ReadingOrder: 0, BBox: []int{5, 5, 40, 20}, BubbleKind: "floating_sfx", SourceText: "最終回", KeepOriginal: true},
						{ID: "p1_dlg", ReadingOrder: 1, BBox: []int{50, 40, 50, 60}, BubbleKind: "speech_oval", RecognitionPending: true, CharBudgetMax: 16},
					},
				},
			})
		case "/v1/analyze?stage=restore":
			var req RestoreRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			mu.Lock()
			restoreExcludes[req.LayoutToken] = append([]string(nil), req.ExcludeNodeIDs...)
			mu.Unlock()
			if req.LayoutToken == "tok_w0" {
				_ = json.NewEncoder(w).Encode(AnalyzeResponse{
					DOM: dom.PageDOM{
						Width: 120, Height: 160, FormatProfile: "manga_rtl",
						Nodes: []dom.TextNode{{
							ID: "p0_dlg", ReadingOrder: 1, BBox: []int{50, 40, 50, 60}, BubbleKind: "speech_oval", CharBudgetMax: 16,
							Patches: dom.PatchLayers{ROI: []int{50, 40, 50, 60}, CleanZ0PNGB64: rawB640},
						}},
					},
					CleanPreviewPNGB64: rawB640,
				})
				return
			}
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				DOM: dom.PageDOM{
					Width: 124, Height: 160, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{{
						ID: "p1_dlg", ReadingOrder: 1, BBox: []int{50, 40, 50, 60}, BubbleKind: "speech_oval", CharBudgetMax: 16,
						Patches: dom.PatchLayers{ROI: []int{50, 40, 50, 60}, CleanZ0PNGB64: rawB641},
					}},
				},
				CleanPreviewPNGB64: rawB641,
			})
		case "/v1/render":
			var req RenderRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			b64 := rawB640
			if req.DOM.Width == 124 {
				b64 = rawB641
			}
			_ = json.NewEncoder(w).Encode(RenderResponse{CompositePNGB64: b64, DOM: req.DOM})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "orch_win_keep.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Config{LLMVision: true, TargetLang: "zh-CN", MaxConcurrency: 1}
	backend := &keepOriginalPipelineBackend{stage1KeepID: "p0_title"}
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, backend))

	_, results, err := orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "001.png", PNGBytes: rawPNG0, Width: 120, Height: 160},
		{Filename: "002.png", PNGBytes: rawPNG1, Width: 124, Height: 160},
	}, TranslateBatchOptions{WorkTitle: "WindowKeep", ChapterTitle: "Ch13", FormatProfile: "manga_rtl", TargetLang: "zh-CN"})
	if err != nil {
		t.Fatalf("TranslatePages windowed: %v", err)
	}
	if len(results) != 2 {
		t.Fatalf("expected 2 results, got %d", len(results))
	}
	if !slices.Equal(restoreExcludes["tok_w0"], []string{"p0_title"}) {
		t.Fatalf("page 0 RestorePage excludes = %v, want [p0_title]", restoreExcludes["tok_w0"])
	}
	if !slices.Equal(restoreExcludes["tok_w1"], []string{"p1_keep"}) {
		t.Fatalf("page 1 RestorePage excludes = %v, want [p1_keep]", restoreExcludes["tok_w1"])
	}
	if len(results[1].DOM.Nodes) != 2 || !results[1].DOM.Nodes[0].KeepOriginal || results[1].DOM.Nodes[1].TargetText != "早上好" {
		t.Fatalf("page 1 windowed result lost KeepOriginal or translation: %+v", results[1].DOM.Nodes)
	}
}
