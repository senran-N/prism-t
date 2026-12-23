package narrative

import (
	"context"
	"strings"
	"sync/atomic"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
)

type stubTextBackend struct {
	textCalls     atomic.Int32
	altCalls      atomic.Int32
	localizeCalls atomic.Int32
	lastInput     resolvedTextTranslationInput
	translateFn   func(ctx context.Context, req resolvedTextTranslationInput) ([]string, error)
	altFn         func(ctx context.Context, req resolvedAlternativesInput) ([]TranslationAlternative, error)
	localizeFn    func(ctx context.Context, targetLang string, input ScriptLocalizationInput) ([]ScriptTurnResult, error)
}

func (s *stubTextBackend) TranscribeNodes(context.Context, []SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return nil, nil
}
func (s *stubTextBackend) OrderSourceLines(context.Context, SourceNodeRequest, []string) (SourceLineOrder, error) {
	return SourceLineOrder{}, nil
}
func (s *stubTextBackend) PerceivePage(context.Context, string, []NodeTranslationRequest) (PagePerception, error) {
	return PagePerception{}, nil
}
func (s *stubTextBackend) PlanChapter(context.Context, string, ChapterPlanInput) (ChapterPlan, error) {
	return ChapterPlan{}, nil
}
func (s *stubTextBackend) LocalizeScript(ctx context.Context, targetLang string, input ScriptLocalizationInput) ([]ScriptTurnResult, error) {
	s.localizeCalls.Add(1)
	if s.localizeFn != nil {
		return s.localizeFn(ctx, targetLang, input)
	}
	out := make([]ScriptTurnResult, len(input.Nodes))
	for i, n := range input.Nodes {
		out[i] = ScriptTurnResult{ID: n.ID, TargetSegments: []string{"精修：" + n.SourceText}}
	}
	return out, nil
}
func (s *stubTextBackend) TranslateTextSegments(ctx context.Context, req resolvedTextTranslationInput) ([]string, error) {
	s.textCalls.Add(1)
	s.lastInput = req
	if s.translateFn != nil {
		return s.translateFn(ctx, req)
	}
	out := make([]string, len(req.Segments))
	for i, seg := range req.Segments {
		out[i] = "译:" + seg
	}
	return out, nil
}
func (s *stubTextBackend) GenerateAlternatives(ctx context.Context, req resolvedAlternativesInput) ([]TranslationAlternative, error) {
	s.altCalls.Add(1)
	if s.altFn != nil {
		return s.altFn(ctx, req)
	}
	return []TranslationAlternative{
		{Text: "备选一", Tone: "natural", Rationale: "自然"},
		{Text: "备选二", Tone: "concise", Rationale: "精炼"},
	}, nil
}

func TestTranslateTextFormatPreservationAndCaching(t *testing.T) {
	stub := &stubTextBackend{
		translateFn: func(ctx context.Context, req resolvedTextTranslationInput) ([]string, error) {
			out := make([]string, len(req.Segments))
			for i, seg := range req.Segments {
				// Simulate translating surrounding prose while keeping sentinel tokens intact.
				out[i] = strings.ReplaceAll(seg, "Use", "使用")
			}
			return out, nil
		},
	}
	cfg := config.Config{TargetLang: "zh-CN", TranslationCacheSize: 32, LLMModel: "test-model"}
	comp := NewCompilerWithBackend(cfg, stub)

	src := "Use `prismtd translate` with {name}.\n\n```bash\necho hello\n```"
	res, err := comp.TranslateText(context.Background(), TextTranslationRequest{
		Text:           src,
		TargetLang:     "zh-CN",
		Style:          "technical",
		Context:        "CLI docs",
		PreserveFormat: true,
		Glossary:       []GlossaryBrief{{Source: "prismtd", Target: "prismtd"}, {Source: "unused", Target: "未使用"}},
	})
	if err != nil {
		t.Fatalf("TranslateText failed: %v", err)
	}
	if res.Cached {
		t.Fatal("first call must not be cached")
	}
	if res.DetectedSourceLang.Code != "en" {
		t.Fatalf("expected detected en, got %+v", res.DetectedSourceLang)
	}
	if len(res.AlignedSegments) != 2 {
		t.Fatalf("expected 2 aligned paragraphs, got %d", len(res.AlignedSegments))
	}
	if !strings.Contains(res.TranslatedText, "`prismtd translate`") || !strings.Contains(res.TranslatedText, "```bash\necho hello\n```") {
		t.Fatalf("code spans/blocks were not restored verbatim: %q", res.TranslatedText)
	}
	if len(stub.lastInput.Glossary) != 1 || stub.lastInput.Glossary[0].Source != "prismtd" {
		t.Fatalf("expected filtered glossary of 1 matching term, got %+v", stub.lastInput.Glossary)
	}

	// Second identical call should hit the cache.
	res2, err := comp.TranslateText(context.Background(), TextTranslationRequest{
		Text:           src,
		TargetLang:     "zh-CN",
		Style:          "technical",
		Context:        "CLI docs",
		PreserveFormat: true,
		Glossary:       []GlossaryBrief{{Source: "prismtd", Target: "prismtd"}, {Source: "unused", Target: "未使用"}},
	})
	if err != nil {
		t.Fatalf("second TranslateText failed: %v", err)
	}
	if !res2.Cached || stub.textCalls.Load() != 1 {
		t.Fatalf("expected cache hit with 1 backend call, cached=%v calls=%d", res2.Cached, stub.textCalls.Load())
	}

	// SkipCache bypasses cache.
	res3, err := comp.TranslateText(context.Background(), TextTranslationRequest{
		Text:           src,
		TargetLang:     "zh-CN",
		Style:          "technical",
		Context:        "CLI docs",
		PreserveFormat: true,
		SkipCache:      true,
	})
	if err != nil || res3.Cached || stub.textCalls.Load() != 2 {
		t.Fatalf("expected SkipCache to call backend, cached=%v calls=%d err=%v", res3.Cached, stub.textCalls.Load(), err)
	}
}

func TestTranslateTextRejectsDroppedPlaceholder(t *testing.T) {
	stub := &stubTextBackend{
		translateFn: func(ctx context.Context, req resolvedTextTranslationInput) ([]string, error) {
			return []string{"欢迎回来！"}, nil // dropped {user}
		},
	}
	comp := NewCompilerWithBackend(config.Config{TargetLang: "zh-CN", TranslationCacheSize: 8}, stub)
	if _, err := comp.TranslateText(context.Background(), TextTranslationRequest{
		Text:       "Welcome back, {user}!",
		TargetLang: "zh-CN",
	}); err == nil || !strings.Contains(err.Error(), "{user}") {
		t.Fatalf("expected placeholder fidelity error, got %v", err)
	}
}

func TestRefineNodePassesInstructionAndStyle(t *testing.T) {
	var captured ScriptLocalizationInput
	stub := &stubTextBackend{
		localizeFn: func(ctx context.Context, targetLang string, input ScriptLocalizationInput) ([]ScriptTurnResult, error) {
			captured = input
			return []ScriptTurnResult{{ID: "n1", TargetSegments: []string{"别挡路！"}}}, nil
		},
	}
	comp := NewCompilerWithBackend(config.Config{TargetLang: "zh-CN", TranslationCacheSize: 8}, stub)
	pageDOM := &dom.PageDOM{
		FormatProfile: "manga_rtl",
		TargetLang:    "zh-CN",
		Nodes: []dom.TextNode{
			{ID: "n1", ReadingOrder: 0, BubbleKind: "speech_oval", SourceText: "邪魔だ！", TargetText: "你挡路了！"},
		},
	}
	res, err := comp.RefineNode(context.Background(), nil, 0, "Ch1", 0, pageDOM, NodeRefineRequest{
		NodeID:      "n1",
		Style:       "concise",
		Instruction: "更简短有力",
	})
	if err != nil {
		t.Fatalf("RefineNode failed: %v", err)
	}
	if res.TargetText != "别挡路！" || res.PreviousTargetText != "你挡路了！" || res.DetectedSourceLang.Code != "ja" {
		t.Fatalf("unexpected RefineNode result: %+v", res)
	}
	if captured.TranslationStyle != "concise" || len(captured.Nodes) != 1 || !strings.Contains(captured.Nodes[0].Correction, "更简短有力") {
		t.Fatalf("unexpected captured localization input: %+v", captured)
	}
}
