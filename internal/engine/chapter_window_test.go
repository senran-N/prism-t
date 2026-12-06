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
	"sync"
	"testing"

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
	scriptInputs  []narrative.ScriptLocalizationInput
}

func (*chapterWindowMockBackend) TranscribeNodes(_ context.Context, _ []narrative.SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return nil, nil
}

func (*chapterWindowMockBackend) OrderSourceLines(_ context.Context, r narrative.SourceNodeRequest, _ []string) (narrative.SourceLineOrder, error) {
	return narrative.SourceLineOrder{ID: r.ID}, nil
}

func (*chapterWindowMockBackend) TranslateNodes(_ context.Context, _ string, _ []store.DialogueTurn, _ []store.GlossaryTerm, _ []narrative.NodeTranslationRequest) ([]narrative.NodeTranslationResult, error) {
	return nil, nil
}

func (b *chapterWindowMockBackend) PerceivePage(_ context.Context, _ string, nodes []narrative.NodeTranslationRequest) (narrative.PagePerception, error) {
	b.mu.Lock()
	b.perceiveCalls++
	call := b.perceiveCalls
	b.mu.Unlock()
	if call == 1 {
		return narrative.PagePerception{
			Nodes: []narrative.PerceivedNode{
				{ID: nodes[0].ID, IsText: true, Role: "dialogue", SourceText: "エドセル・フォードは", Speaker: "主持人", SceneCue: "介绍队长"},
			},
			ReadingOrder: []string{nodes[0].ID},
		}, nil
	}
	return narrative.PagePerception{
		Nodes: []narrative.PerceivedNode{
			{ID: nodes[0].ID, IsText: true, Role: "dialogue", SourceText: "2位のリーダーだ！", Speaker: "主持人", SceneCue: "公布名次"},
		},
		ReadingOrder: []string{nodes[0].ID},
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
	b.scriptInputs = append(b.scriptInputs, input)
	b.mu.Unlock()
	out := make([]narrative.ScriptTurnResult, len(input.Nodes))
	for i, n := range input.Nodes {
		txt := "埃德塞尔·福特正是"
		if n.SourceText == "2位のリーダーだ！" {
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
	pngBytes := makeWindowTestPNG(t, 120, 160)
	pngB64 := base64.StdEncoding.EncodeToString(pngBytes)

	makeDOM := func(withPatch bool) dom.PageDOM {
		p := dom.PatchLayers{ROI: []int{10, 10, 40, 60}}
		if withPatch {
			p.CleanZ0PNGB64 = pngB64
		}
		return dom.PageDOM{
			Width: 120, Height: 160, FormatProfile: "manga_rtl",
			Nodes: []dom.TextNode{{
				ID: "node_001", ReadingOrder: 0, Track: "primary",
				BBox: []int{10, 10, 40, 60}, BubbleKind: "speech_oval",
				RecognitionPending: true, CharBudgetMax: 24,
				Style:   dom.StyleSpec{Orientation: "vertical", SourceFontSizePx: 20},
				Patches: p,
			}},
		}
	}

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/detect_layout":
			_ = json.NewEncoder(w).Encode(DetectLayoutResponse{LayoutToken: "tok", DOM: makeDOM(false)})
		case "/v1/restore_page":
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{DOM: makeDOM(true), CleanPreviewPNGB64: pngB64})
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

	cfg := config.Config{LLMVision: true, TargetLang: "zh-CN", MaxConcurrency: 2}
	backend := &chapterWindowMockBackend{}
	orch := NewOrchestrator(cfg, st, NewClient(srv.URL), narrative.NewCompilerWithBackend(cfg, backend))

	pages := []archive.InputPage{
		{Filename: "001.png", PNGBytes: pngBytes, Width: 120, Height: 160},
		{Filename: "002.png", PNGBytes: pngBytes, Width: 120, Height: 160},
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
	if backend.perceiveCalls != 2 || backend.planCalls != 1 || backend.planPageCount != 2 {
		t.Fatalf("expected 2 Stage-1 perceptions + 1 shared Stage-2 plan over 2 pages; got perceive=%d plan=%d planPages=%d",
			backend.perceiveCalls, backend.planCalls, backend.planPageCount)
	}
	if len(backend.scriptInputs) != 2 {
		t.Fatalf("expected 2 Stage-3 script calls, got %d", len(backend.scriptInputs))
	}
	if len(backend.scriptInputs[0].NextPagePreview) != 1 || backend.scriptInputs[0].NextPagePreview[0].SourceText != "2位のリーダーだ！" {
		t.Fatalf("page 0 did not receive page 1 lookahead preview: %+v", backend.scriptInputs[0].NextPagePreview)
	}
	if results[0].DOM.Nodes[0].SpeakerCue != "主持人" || results[0].DOM.Nodes[0].VisualRole != "dialogue" {
		t.Fatalf("merged restored DOM lost Stage-1 visual metadata: %+v", results[0].DOM.Nodes[0])
	}
}
