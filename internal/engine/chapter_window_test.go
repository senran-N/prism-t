package engine

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"image"
	"image/color"
	"image/png"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"slices"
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

type chapterWindowMockBackend struct {
	mu            sync.Mutex
	perceiveCalls int
	planCalls     int
	planPageCount int
	scriptByID    map[string]narrative.ScriptLocalizationInput
}

func (*chapterWindowMockBackend) TranscribeNodes(_ context.Context, _ []narrative.SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return nil, nil
}

func (*chapterWindowMockBackend) OrderSourceLines(_ context.Context, r narrative.SourceNodeRequest, _ []string) (narrative.SourceLineOrder, error) {
	return narrative.SourceLineOrder{ID: r.ID}, nil
}

func (b *chapterWindowMockBackend) PerceivePage(_ context.Context, _ string, nodes []narrative.NodeTranslationRequest) (narrative.PagePerception, error) {
	b.mu.Lock()
	b.perceiveCalls++
	b.mu.Unlock()
	if nodes[0].ID == "node_p0" {
		return narrative.PagePerception{
			Nodes: []narrative.PerceivedNode{
				{ID: "node_p0", IsText: true, Role: "dialogue", SourceText: "エドセル・フォードは", Speaker: "主持人", SceneCue: "介绍队长"},
				{ID: "node_fp", IsText: false, Role: "non_text", SourceText: "", Reason: "hair lines"},
			},
			ReadingOrder: []string{"node_p0", "node_fp"},
		}, nil
	}
	return narrative.PagePerception{
		Nodes: []narrative.PerceivedNode{
			{ID: "node_p1", IsText: true, Role: "dialogue", SourceText: "2位のリーダーだ！", Speaker: "主持人", SceneCue: "公布名次"},
		},
		ReadingOrder: []string{"node_p1"},
	}, nil
}

func (b *chapterWindowMockBackend) PlanChapter(_ context.Context, _ string, input narrative.ChapterPlanInput) (narrative.ChapterPlan, error) {
	b.mu.Lock()
	b.planCalls++
	b.planPageCount = len(input.Pages)
	b.mu.Unlock()
	return narrative.ChapterPlan{
		Characters: []narrative.CharacterProfileBrief{
			{NameRaw: "エドセル・フォード", NameTarget: "埃德塞尔·福特", SpeechStyle: "高傲自信"},
		},
		Glossary: []narrative.GlossaryBrief{
			{Source: "エドセル・フォード", Target: "埃德塞尔·福特", Kind: "person"},
		},
		ChapterSummary: "主持人介绍第二名队长埃德塞尔·福特。",
	}, nil
}

func (b *chapterWindowMockBackend) LocalizeScript(_ context.Context, _ string, input narrative.ScriptLocalizationInput) ([]narrative.ScriptTurnResult, error) {
	b.mu.Lock()
	if b.scriptByID == nil {
		b.scriptByID = make(map[string]narrative.ScriptLocalizationInput)
	}
	b.scriptByID[input.Nodes[0].ID] = input
	b.mu.Unlock()
	out := make([]narrative.ScriptTurnResult, len(input.Nodes))
	for i, n := range input.Nodes {
		txt := "埃德塞尔·福特正是"
		if n.ID == "node_p1" {
			txt = "第二名的队长！"
		}
		out[i] = narrative.ScriptTurnResult{
			ID:             n.ID,
			Intent:         "颁奖宣布",
			TargetSegments: []string{txt},
		}
	}
	return out, nil
}

func makeWindowTestPNG(t *testing.T, w, h int) []byte {
	t.Helper()
	img := image.NewRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			img.SetRGBA(x, y, color.RGBA{255, 255, 255, 255})
		}
	}
	var buf bytes.Buffer
	if err := png.Encode(&buf, img); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

func TestTranslatePagesRunsWindowedChapterPlannerWithNextPageLookahead(t *testing.T) {
	pngBytes0 := makeWindowTestPNG(t, 120, 160)
	pngBytes1 := makeWindowTestPNG(t, 124, 160)
	pngB640 := base64.StdEncoding.EncodeToString(pngBytes0)
	pngB64 := pngB640

	makeNode := func(id string, order int, withPatch bool) dom.TextNode {
		p := dom.PatchLayers{ROI: []int{10, 10, 40, 60}}
		if withPatch {
			p.CleanZ0PNGB64 = pngB64
		}
		return dom.TextNode{
			ID: id, ReadingOrder: order, Track: "primary",
			BBox: []int{10, 10, 40, 60}, BubbleKind: "speech_oval",
			RecognitionPending: true, CharBudgetMax: 24,
			Style:   dom.StyleSpec{Orientation: "vertical", SourceFontSizePx: 20},
			Patches: p,
		}
	}

	var mu sync.Mutex
	skipOCRSeen := 0
	restoreCalls := 0
	restoreExcludes := make(map[string][]string)

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/detect_layout":
			var req AnalyzeRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			mu.Lock()
			if req.SkipSourceOCR {
				skipOCRSeen++
			}
			mu.Unlock()
			if req.ImagePNGB64 == pngB640 {
				_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
					LayoutToken: "tok_p0",
					DOM: dom.PageDOM{
						Width: 120, Height: 160, FormatProfile: "manga_rtl",
						Nodes: []dom.TextNode{makeNode("node_p0", 0, false), makeNode("node_fp", 1, false)},
					},
				})
				return
			}
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: "tok_p1",
				DOM: dom.PageDOM{
					Width: 120, Height: 160, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{makeNode("node_p1", 0, false)},
				},
			})
		case "/v1/restore_page":
			var req RestoreRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			mu.Lock()
			restoreCalls++
			restoreExcludes[req.LayoutToken] = append([]string(nil), req.ExcludeNodeIDs...)
			mu.Unlock()
			var nodes []dom.TextNode
			if req.LayoutToken == "tok_p0" {
				nodes = append(nodes, makeNode("node_p0", 0, true))
				if !slices.Contains(req.ExcludeNodeIDs, "node_fp") {
					nodes = append(nodes, makeNode("node_fp", 1, true))
				}
			} else {
				nodes = append(nodes, makeNode("node_p1", 0, true))
			}
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				DOM:                dom.PageDOM{Width: 120, Height: 160, FormatProfile: "manga_rtl", Nodes: nodes},
				CleanPreviewPNGB64: pngB64,
			})
		case "/v1/render":
			var req struct {
				DOM dom.PageDOM `json:"dom"`
			}
			_ = json.NewDecoder(r.Body).Decode(&req)
			for i := range req.DOM.Nodes {
				req.DOM.Nodes[i].Layout.FontSize = 20
			}
			_ = json.NewEncoder(w).Encode(RenderResponse{CompositePNGB64: pngB64, DOM: req.DOM})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "window.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Config{LLMVision: true, TargetLang: "zh-CN", MaxConcurrency: 1}
	backend := &chapterWindowMockBackend{}
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, backend))

	pages := []archive.InputPage{
		{Filename: "001.png", PNGBytes: pngBytes0, Width: 120, Height: 160},
		{Filename: "002.png", PNGBytes: pngBytes1, Width: 124, Height: 160},
	}
	_, results, err := orch.TranslatePages(context.Background(), pages, TranslateBatchOptions{
		WorkTitle: "WindowTest", ChapterTitle: "Ch1", FormatProfile: "manga_rtl", TargetLang: "zh-CN",
	})
	if err != nil {
		t.Fatalf("TranslatePages: %v", err)
	}
	if len(results) != 2 {
		t.Fatalf("expected 2 results, got %d", len(results))
	}
	if skipOCRSeen != 2 {
		t.Fatalf("expected skip_source_ocr=true on both DetectLayout calls, got %d", skipOCRSeen)
	}
	if restoreCalls != 2 || !slices.Equal(restoreExcludes["tok_p0"], []string{"node_fp"}) {
		t.Fatalf("expected exactly 1 RestorePage per page with Stage-1 exclusions [node_fp], got calls=%d excludes=%v", restoreCalls, restoreExcludes)
	}
	if backend.perceiveCalls != 2 || backend.planCalls != 1 || backend.planPageCount != 2 {
		t.Fatalf("expected 2 Stage-1 perceptions + 1 shared Stage-2 plan over 2 pages; got perceive=%d plan=%d planPages=%d",
			backend.perceiveCalls, backend.planCalls, backend.planPageCount)
	}
	p0In := backend.scriptByID["node_p0"]
	p1In := backend.scriptByID["node_p1"]
	if len(p0In.NextPagePreview) != 1 || p0In.NextPagePreview[0].SourceText != "2位のリーダーだ！" {
		t.Fatalf("page 0 did not receive page 1 lookahead preview: %+v", p0In.NextPagePreview)
	}
	if len(p1In.PrecedingDialogue) != 1 || p1In.PrecedingDialogue[0].SourceText != "エドセル・フォードは" {
		t.Fatalf("page 1 did not receive page 0 Stage-1 preceding dialogue: %+v", p1In.PrecedingDialogue)
	}
	if results[0].DOM.Nodes[0].SpeakerCue != "主持人" || results[0].DOM.Nodes[0].VisualRole != "dialogue" {
		t.Fatalf("merged restored DOM lost Stage-1 visual metadata: %+v", results[0].DOM.Nodes[0])
	}
}

type singlePageConcurrentBackend struct {
	planStarted     chan struct{}
	localizeStarted chan struct{}
	planOverlapped  atomic.Bool
	stage3Overlap   atomic.Bool
}

func (*singlePageConcurrentBackend) TranscribeNodes(_ context.Context, _ []narrative.SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return nil, nil
}

func (*singlePageConcurrentBackend) OrderSourceLines(_ context.Context, r narrative.SourceNodeRequest, _ []string) (narrative.SourceLineOrder, error) {
	return narrative.SourceLineOrder{ID: r.ID}, nil
}

func (*singlePageConcurrentBackend) PerceivePage(_ context.Context, _ string, _ []narrative.NodeTranslationRequest) (narrative.PagePerception, error) {
	return narrative.PagePerception{
		Nodes: []narrative.PerceivedNode{
			{ID: "node_p0", IsText: true, Role: "dialogue", SourceText: "エドセル・フォードは強い！", Speaker: "主持人", SceneCue: "解说战况"},
			{ID: "node_wm", IsText: false, Role: "non_text", SourceText: "", Reason: "overlapping watermark"},
		},
		ReadingOrder: []string{"node_p0", "node_wm"},
	}, nil
}

func (b *singlePageConcurrentBackend) PlanChapter(_ context.Context, _ string, _ narrative.ChapterPlanInput) (narrative.ChapterPlan, error) {
	close(b.planStarted)
	select {
	case <-b.localizeStarted:
		b.planOverlapped.Store(true)
	case <-time.After(2 * time.Second):
	}
	return narrative.ChapterPlan{
		Characters: []narrative.CharacterProfileBrief{
			{NameRaw: "エドセル・フォード", NameTarget: "埃德塞尔·福特", FirstPerson: "我", SpeechStyle: "高傲自信"},
		},
		Glossary: []narrative.GlossaryBrief{
			{Source: "エドセル・フォード", Target: "埃德塞尔·福特", Kind: "person"},
		},
		ChapterSummary: "主持人解说埃德塞尔·福特的实力。",
	}, nil
}

func (b *singlePageConcurrentBackend) LocalizeScript(_ context.Context, _ string, input narrative.ScriptLocalizationInput) ([]narrative.ScriptTurnResult, error) {
	close(b.localizeStarted)
	select {
	case <-b.planStarted:
		b.stage3Overlap.Store(true)
	case <-time.After(2 * time.Second):
	}
	out := make([]narrative.ScriptTurnResult, len(input.Nodes))
	for i, n := range input.Nodes {
		out[i] = narrative.ScriptTurnResult{
			ID:             n.ID,
			Intent:         "解说战况",
			TargetSegments: []string{"埃德塞尔·福特很强！"},
		}
	}
	return out, nil
}

func TestSinglePageTranslatePagesRunsSinglePassRestoreAndConcurrentStage2Stage3(t *testing.T) {
	rawPNG := makeWindowTestPNG(t, 120, 160)
	rawB64 := base64.StdEncoding.EncodeToString(rawPNG)

	var mu sync.Mutex
	var restoreExcludes [][]string
	var skipOCRSeen atomic.Bool

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/detect_layout":
			var req AnalyzeRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			skipOCRSeen.Store(req.SkipSourceOCR)
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{
				LayoutToken: "tok_single",
				DOM: dom.PageDOM{
					Width: 120, Height: 160, FormatProfile: "manga_rtl",
					Nodes: []dom.TextNode{
						{
							ID: "node_p0", ReadingOrder: 0, Track: "primary",
							BBox: []int{10, 10, 50, 60}, BubbleKind: "speech_oval",
							RecognitionPending: true, CharBudgetMax: 24,
							Style: dom.StyleSpec{Orientation: "vertical", SourceFontSizePx: 20},
						},
						{
							ID: "node_wm", ReadingOrder: 1, Track: "aside",
							// Deliberately overlaps node_p0's ROI!
							BBox: []int{40, 20, 30, 30}, BubbleKind: "floating_sfx",
							RecognitionPending: true, CharBudgetMax: 12,
						},
					},
				},
			})
		case "/v1/restore_page":
			var req RestoreRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			mu.Lock()
			restoreExcludes = append(restoreExcludes, append([]string(nil), req.ExcludeNodeIDs...))
			mu.Unlock()
			nodes := []dom.TextNode{
				{
					ID: "node_p0", ReadingOrder: 0, Track: "primary",
					BBox: []int{10, 10, 50, 60}, BubbleKind: "speech_oval",
					CharBudgetMax: 24,
					Style:         dom.StyleSpec{Orientation: "vertical", SourceFontSizePx: 20},
					Patches:       dom.PatchLayers{ROI: []int{10, 10, 50, 60}, CleanZ0PNGB64: rawB64},
				},
			}
			if !slices.Contains(req.ExcludeNodeIDs, "node_wm") {
				nodes = append(nodes, dom.TextNode{
					ID: "node_wm", ReadingOrder: 1, Track: "aside",
					BBox: []int{40, 20, 30, 30}, BubbleKind: "floating_sfx",
					Patches: dom.PatchLayers{ROI: []int{40, 20, 30, 30}, CleanZ0PNGB64: rawB64},
				})
			}
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				DOM:                dom.PageDOM{Width: 120, Height: 160, FormatProfile: "manga_rtl", Nodes: nodes},
				CleanPreviewPNGB64: rawB64,
			})
		case "/v1/render":
			var req RenderRequest
			_ = json.NewDecoder(r.Body).Decode(&req)
			for i := range req.DOM.Nodes {
				req.DOM.Nodes[i].Layout.FontSize = 20
			}
			_ = json.NewEncoder(w).Encode(RenderResponse{CompositePNGB64: rawB64, DOM: req.DOM})
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "single_fast.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Config{LLMVision: true, TargetLang: "zh-CN", MaxConcurrency: 1}
	backend := &singlePageConcurrentBackend{
		planStarted:     make(chan struct{}),
		localizeStarted: make(chan struct{}),
	}
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, backend))

	work, results, err := orch.TranslatePages(context.Background(), []archive.InputPage{
		{Filename: "656.png", PNGBytes: rawPNG, Width: 120, Height: 160},
	}, TranslateBatchOptions{WorkTitle: "SingleFast", ChapterTitle: "Ch1", FormatProfile: "manga_rtl", TargetLang: "zh-CN"})
	if err != nil {
		t.Fatalf("TranslatePages: %v", err)
	}
	if len(results) != 1 {
		t.Fatalf("expected 1 result, got %d", len(results))
	}
	if !skipOCRSeen.Load() {
		t.Fatal("expected skip_source_ocr=true on single-page DetectLayout")
	}
	if len(restoreExcludes) != 1 || !slices.Equal(restoreExcludes[0], []string{"node_wm"}) {
		t.Fatalf("expected exactly 1 RestorePage call excluding [node_wm], got %v", restoreExcludes)
	}
	if !backend.planOverlapped.Load() || !backend.stage3Overlap.Load() {
		t.Fatalf("expected Stage 2 PlanChapter and Stage 3 LocalizeScript to execute concurrently (planOverlap=%v stage3Overlap=%v)",
			backend.planOverlapped.Load(), backend.stage3Overlap.Load())
	}

	// Verify Stage-2 SQLite persistence completed before TranslatePages returned.
	chars, err := st.ListCharacters(context.Background(), work.ID)
	if err != nil || len(chars) == 0 || chars[0].NameTarget != "埃德塞尔·福特" {
		t.Fatalf("expected Stage-2 character persisted before return, got chars=%+v err=%v", chars, err)
	}
	gloss, err := st.ListGlossary(context.Background(), work.ID)
	if err != nil || len(gloss) == 0 {
		t.Fatalf("expected Stage-2 glossary persisted before return, got gloss=%+v err=%v", gloss, err)
	}
	summary, err := st.GetChapterSummary(context.Background(), work.ID, "Ch1")
	if err != nil || summary == "" {
		t.Fatalf("expected Stage-2 chapter summary persisted before return, got %q err=%v", summary, err)
	}
}
