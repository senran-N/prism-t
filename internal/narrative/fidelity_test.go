package narrative

import (
	"context"
	"path/filepath"
	"strings"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

type fidelityBackend struct {
	fixtureSourceOrdering
	calls             [][]ScriptNodeInput
	results           [][]NodeTranslationResult
	turns             [][]store.DialogueTurn
	rejectCompression bool
}

func (b *fidelityBackend) ReviewCompression(_ context.Context, _ string, candidates []CompressionCandidate) (map[string]bool, error) {
	approved := make(map[string]bool)
	for _, c := range candidates {
		approved[c.ID] = !b.rejectCompression
	}
	return approved, nil
}

func TestFullDialogueSurvivesReadableReflowAndRejectedCondensation(t *testing.T) {
	node := dom.TextNode{ID: "a", SourceText: "Could I ask you something?", TargetText: "我能问你件事吗？", CharBudgetMax: 4,
		Style: dom.StyleSpec{SourceFontSizePx: 42}, Layout: dom.TypesetLayout{ReferenceFontSizePx: 30, FontSize: 25}}
	backend := &fidelityBackend{rejectCompression: true, results: [][]NodeTranslationResult{{{
		ID: "a", SourceText: node.SourceText, TargetText: "问你。", TargetSegments: []string{"问你。"},
	}}}}
	c := NewCompilerWithBackend(config.Config{}, backend)
	page := dom.PageDOM{Nodes: []dom.TextNode{node}}
	for _, size := range []float64{25, 12} {
		page.Nodes[0].Layout.FontSize = size
		got, err := c.CompressShrunkNodes(context.Background(), nil, 0, "", 0, "zh-CN", &page, nil)
		if err != nil || len(got) != 0 || (size == 25 && len(backend.calls) != 0) {
			t.Fatalf("size %v: changes=%v calls=%d err=%v", size, got, len(backend.calls), err)
		}
	}
	if len(backend.calls) != 1 {
		t.Fatalf("expected exactly one condensation attempt, got %d", len(backend.calls))
	}
}

func (*fidelityBackend) TranscribeNodes(_ context.Context, requests []SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return fixtureSources(requests, nil), nil
}

func (*fidelityBackend) PerceivePage(_ context.Context, _ string, nodes []NodeTranslationRequest) (PagePerception, error) {
	p := PagePerception{Nodes: make([]PerceivedNode, len(nodes)), ReadingOrder: make([]string, len(nodes))}
	for i, n := range nodes {
		p.Nodes[i] = PerceivedNode{ID: n.ID, IsText: true, Role: "dialogue", SourceText: n.SourceText}
		p.ReadingOrder[i] = n.ID
	}
	return p, nil
}

func (*fidelityBackend) PlanChapter(_ context.Context, _ string, _ ChapterPlanInput) (ChapterPlan, error) {
	return ChapterPlan{}, nil
}

func (b *fidelityBackend) LocalizeScript(_ context.Context, _ string, input ScriptLocalizationInput) ([]ScriptTurnResult, error) {
	b.calls = append(b.calls, input.Nodes)
	b.turns = append(b.turns, input.PrecedingDialogue)
	raw := b.results[len(b.calls)-1]
	turns := make([]ScriptTurnResult, len(raw))
	for i, r := range raw {
		segs := r.TargetSegments
		if len(segs) == 0 && r.TargetText != "" {
			segs = []string{r.TargetText}
		}
		turns[i] = ScriptTurnResult{
			ID:             r.ID,
			Intent:         r.Reason,
			TargetSegments: segs,
			Rubies:         r.Rubies,
		}
	}
	return turns, nil
}

func runFidelityLocalize(c *Compiler, targetLang string, requests []NodeTranslationRequest) ([]NodeTranslationResult, error) {
	for i := range requests {
		if requests[i].Phonology == (PhonologicalFeatures{}) && requests[i].SourceText != "" {
			requests[i].Phonology = ExtractPhonologicalFeatures(requests[i].SourceText)
		}
	}
	scriptNodes := buildScriptNodeInputs(requests, map[string]dom.TextNode{})
	baseInput := ScriptLocalizationInput{
		TargetLanguage: targetLang,
		PageScript:     scriptNodes,
	}
	resMap, err := c.localizeScriptComplete(context.Background(), c.backend, targetLang, baseInput, requests, scriptNodes, nil)
	if err != nil {
		return nil, err
	}
	out := make([]NodeTranslationResult, 0, len(requests))
	for _, r := range requests {
		if got, ok := resMap[r.ID]; ok {
			out = append(out, got)
		}
	}
	return out, nil
}

func TestVisualFidelityKeepsRepeatedSoundPulsesSeparateFromPunctuation(t *testing.T) {
	source := "ザザザ…"
	bad := NodeTranslationResult{ID: "effect", SourceText: source, TargetText: "沙……", TargetSegments: []string{"沙……"}}
	good := NodeTranslationResult{ID: "effect", SourceText: source, TargetText: "沙沙沙……", TargetSegments: []string{"沙沙沙……"}}
	backend := &fidelityBackend{results: [][]NodeTranslationResult{{bad}, {good}}}
	compiler := &Compiler{backend: backend}
	compiler.cfg.LLMVision = true
	results, err := runFidelityLocalize(compiler, "zh-CN",
		[]NodeTranslationRequest{{ID: "effect", SourceText: source, BubbleSemantics: "floating_sfx"}})
	if err != nil || len(results) != 1 || results[0].TargetText != good.TargetText || len(backend.calls) != 2 {
		t.Fatalf("failed to restore repeated sound: %+v / %v", results, err)
	}
	retry := backend.calls[1][0]
	if retry.Phonology.RepeatedPulses != 3 || !strings.Contains(retry.Correction, "separate sound pulses") {
		t.Fatalf("retry lacks independently countable sound morphology: %+v", retry)
	}
}

func TestVisualFidelityRepairsOmittedMeasuredEllipsis(t *testing.T) {
	withoutMark := NodeTranslationResult{ID: "effect", SourceText: "ザザザ", TargetText: "沙沙沙", TargetSegments: []string{"沙沙沙"}}
	sourceOnly := NodeTranslationResult{ID: "effect", SourceText: "ザザザ…", TargetText: "沙沙沙", TargetSegments: []string{"沙沙沙"}}
	repaired := NodeTranslationResult{ID: "effect", SourceText: "ザザザ…", TargetText: "沙沙沙……", TargetSegments: []string{"沙沙沙", "……"}}
	duplicatedMark := repaired
	duplicatedMark.SourceText = "ザザザ……"
	req := NodeTranslationRequest{ID: "effect", BubbleSemantics: "floating_sfx", SourceTrailingMarkCount: 3}
	for _, draft := range []NodeTranslationResult{withoutMark, sourceOnly, duplicatedMark} {
		if issue := translationFidelityIssue(req, draft, true); !strings.Contains(issue, "trailing ellipsis") {
			t.Fatalf("source mark not required for %+v: %s", draft, issue)
		}
	}
	req.SourceText = "ザザザ…"
	backend := &fidelityBackend{results: [][]NodeTranslationResult{{sourceOnly}, {repaired}}}
	compiler := &Compiler{backend: backend}
	compiler.cfg.LLMVision = true
	actual, err := runFidelityLocalize(compiler, "zh-CN", []NodeTranslationRequest{req})
	if err != nil || len(actual) != 1 || actual[0].TargetText != repaired.TargetText || len(backend.calls) != 2 {
		t.Fatalf("visual fidelity did not recover source and target punctuation: %+v / %v", actual, err)
	}
	req.SourceText = ""
	req.SourceTrailingMarkCount = 0
	if issue := translationFidelityIssue(req, withoutMark, true); issue != "" {
		t.Fatalf("unmeasured ellipsis required: %s", issue)
	}
}

func TestFidelityRepairsDroppedChapterNumberAndKeepsSibling(t *testing.T) {
	backend := &fidelityBackend{results: [][]NodeTranslationResult{
		{{ID: "caption", TargetText: "我想这就是原因。", TargetSegments: []string{"我想", "这就是", "原因。"}}, {ID: "other", TargetText: "你好！", TargetSegments: []string{"你好！"}}},
		{{ID: "caption", TargetText: "7 — 我想这就是原因。", TargetSegments: []string{"7 — ", "我想", "这就是", "原因。"}}},
	}}
	compiler := &Compiler{backend: backend}
	result, err := runFidelityLocalize(compiler, "zh-CN", []NodeTranslationRequest{{ID: "caption", SourceText: "7 - I suppose that explains it."}, {ID: "other", SourceText: "Hello!"}})
	if err != nil {
		t.Fatal(err)
	}
	if len(backend.calls) != 2 || len(backend.calls[1]) != 1 || backend.calls[1][0].Correction == "" || len(result) != 2 || result[0].TargetSegments[0] != "7 — " {
		t.Fatalf("Automatic fidelity repair lost context or a sibling: %+v / %+v", backend.calls, result)
	}
}

func TestFidelityRejectsRepeatedFailedRepair(t *testing.T) {
	bad := NodeTranslationResult{ID: "n", TargetText: "只有2个", TargetSegments: []string{"只有", "2个"}}
	backend := &fidelityBackend{results: [][]NodeTranslationResult{{bad}, {bad}, {bad}}}
	_, err := runFidelityLocalize(&Compiler{backend: backend}, "zh-CN", []NodeTranslationRequest{{ID: "n", SourceText: "2 and 2"}})
	if err == nil || !strings.Contains(err.Error(), "fidelity repair failed") || len(backend.calls) != 3 {
		t.Fatalf("Unrepaired omission was accepted: %v (calls=%d)", err, len(backend.calls))
	}
}

func TestOutlinedContinuationRejectsDuplicatedNeighborPunctuation(t *testing.T) {
	req := NodeTranslationRequest{ID: "caption", SourceText: "続くー", ReviewOutlinedContinuation: true}
	result := NodeTranslationResult{ID: req.ID, TargetText: "接着——！！！", TargetSegments: []string{"接着——", "！！！"}}
	if issue := translationFidelityIssue(req, result, false); !strings.Contains(issue, "adjacent indexed punctuation") {
		t.Fatalf("expected a duplicated emphasis repair, got %q", issue)
	}
	req.SourceText = "続くー‼!"
	if issue := translationFidelityIssue(req, result, false); issue != "" {
		t.Fatalf("visually owned punctuation should survive localization, got %q", issue)
	}
	req.NeighborExclamationCount = 3
	if issue := translationFidelityIssue(req, result, false); !strings.Contains(issue, "separate indexed node") {
		t.Fatalf("agreement between source and target cannot claim the neighboring group: %q", issue)
	}
}

func TestOutlinedExclamationEvidenceRepairsVisualRejection(t *testing.T) {
	no, yes := false, true
	request := NodeTranslationRequest{ID: "mark", SourceText: "!!!", SourceExclamationCount: 3}
	bad := NodeTranslationResult{ID: "mark", IsText: &no, Reason: "decoration"}
	if issue := translationFidelityIssue(request, bad, true); !strings.Contains(issue, "separate aligned dot") {
		t.Fatalf("measured punctuation rejection was accepted: %q", issue)
	}
	transcription := sourceNodeRequests([]NodeTranslationRequest{request})[0]
	wrong := dom.SourceTranscription{ID: "mark", IsText: &yes, LineTexts: []string{"!!"}, LineOrder: []int{0}}
	if issue := sourceResultIssue(transcription, wrong); !strings.Contains(issue, "3 independently measured") {
		t.Fatalf("source-only pass accepted missing punctuation: %q", issue)
	}
}

func TestLayoutCompressionKeepsMatchedSoundAcrossCapsules(t *testing.T) {
	base := dom.TextNode{
		ID: "foreground", BubbleKind: "speech_oval", SourceText: "カターン", TargetText: "咔——",
		CharBudgetMax: 2, Style: dom.StyleSpec{SourceFontSizePx: 22}, Layout: dom.TypesetLayout{FontSize: 13},
	}
	peer := base
	peer.ID = "background"
	peer.Layout.FontSize = 19
	backend := &fidelityBackend{results: [][]NodeTranslationResult{{
		{ID: base.ID, SourceText: base.SourceText, TargetText: "咔—", TargetSegments: []string{"咔—"}},
	}}}
	c := &Compiler{backend: backend}
	result, err := c.CompressShrunkNodes(context.Background(), nil, 0, "chapter", 0, "zh-CN", &dom.PageDOM{Nodes: []dom.TextNode{base, peer}}, nil)
	if err != nil || len(result) != 0 || len(backend.calls) != 0 {
		t.Fatalf("a layout rewrite would break the matched sound: %+v, %v", result, err)
	}
	result, err = c.CompressShrunkNodes(context.Background(), nil, 0, "chapter", 0, "zh-CN", &dom.PageDOM{Nodes: []dom.TextNode{base}}, nil)
	if err != nil || len(result) != 1 || len(backend.calls) != 1 {
		t.Fatalf("an isolated sound should retain the existing fitting behavior: %+v, %v", result, err)
	}
}

func TestLayoutCompressionKeepsExistingPrintedPause(t *testing.T) {
	node := dom.TextNode{
		ID: "effect", BubbleKind: "speech_oval", SourceText: "あ…", TargetText: "啊……",
		CharBudgetMax: 1, Style: dom.StyleSpec{SourceFontSizePx: 30}, Layout: dom.TypesetLayout{FontSize: 14},
	}
	backend := &fidelityBackend{results: [][]NodeTranslationResult{{
		{ID: node.ID, SourceText: node.SourceText, TargetText: "啊", TargetSegments: []string{"啊"}},
	}}}
	c := &Compiler{backend: backend}
	result, err := c.CompressShrunkNodes(context.Background(), nil, 0, "chapter", 0, "zh-CN", &dom.PageDOM{Nodes: []dom.TextNode{node}}, nil)
	if err != nil || len(result) != 0 || len(backend.calls) != 0 {
		t.Fatalf("impossible pause-preserving compression was attempted: %+v, %v", result, err)
	}
	node.CharBudgetMax = 3
	node.TargetText = "啊呀啊……"
	result, err = c.CompressShrunkNodes(context.Background(), nil, 0, "chapter", 0, "zh-CN", &dom.PageDOM{Nodes: []dom.TextNode{node}}, nil)
	if err != nil || len(result) != 0 || len(backend.calls) != 1 {
		t.Fatalf("compression dropped the printed pause: %+v, %v", result, err)
	}
}

func TestLayoutCompressionRecallsNamesFromAnEarlierChapter(t *testing.T) {
	ctx := context.Background()
	st, err := store.Open(filepath.Join(t.TempDir(), "pages.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	work, err := st.EnsureWork(ctx, "Test comic", "en", "zh-CN", "comic_ltr")
	if err != nil {
		t.Fatal(err)
	}
	prior := dom.TextNode{ID: "title", Track: "primary", SourceText: "Beyond Asterhaven", TargetText: "星港之外"}
	if _, err := st.SavePage(ctx, work.ID, "Chapter 1", 0, "001.png", "hash",
		dom.PageDOM{Nodes: []dom.TextNode{prior}}, []byte("raw"), []byte("composite"), "translated"); err != nil {
		t.Fatal(err)
	}
	node := dom.TextNode{
		ID: "caption", Track: "primary", SourceText: "Back to Asterhaven", TargetText: "我们这就返回星港",
		CharBudgetMax: 5, Style: dom.StyleSpec{SourceFontSizePx: 24}, Layout: dom.TypesetLayout{FontSize: 12},
	}
	backend := &fidelityBackend{results: [][]NodeTranslationResult{{
		{ID: node.ID, SourceText: node.SourceText, TargetText: "回星港", TargetSegments: []string{"回", "星港"}},
	}}}
	c := &Compiler{backend: backend}
	result, err := c.CompressShrunkNodes(ctx, st, work.ID, "Chapter 2", 0, "zh-CN", &dom.PageDOM{Nodes: []dom.TextNode{node}}, nil)
	if err != nil || len(result) != 1 || len(backend.turns) != 1 || len(backend.turns[0]) != 1 || backend.turns[0][0].TargetText != prior.TargetText {
		t.Fatalf("previous naming evidence did not reach compression: turns=%+v result=%+v err=%v", backend.turns, result, err)
	}
}

func TestNumberedCaptionReviewLinksTextAcrossDialogueAndCredit(t *testing.T) {
	caption := func(id string, order, x, y int, source string) NodeTranslationRequest {
		return NodeTranslationRequest{ID: id, ReadingOrder: order, BBox: []int{x, y, 110, 25},
			Track: "primary", BubbleSemantics: "floating_sfx", SourceText: source,
			SourceLines: [][]int{{x, y, 100, 10}, {x, y + 12, 95, 10}}}
	}
	requests := []NodeTranslationRequest{
		caption("first", 0, 100, 20, "7 THE PATH INTO"),
		{ID: "dialogue", Track: "primary", ReadingOrder: 1, SourceText: "Who are you?", BBox: []int{40, 60, 80, 60}},
		caption("second", 2, 220, 85, "8 THE FOREST DIS-"),
		caption("third", 3, 0, 170, "9 APPEARED AT"),
		caption("fourth", 4, 115, 169, "(COPYRIGHT, 1912)\nONCE."),
		caption("unrelated", 5, 235, 215, "MANY YEARS LATER."),
	}
	got := linkedCaptionRequests(requests)
	if len(got) != 4 || got[1].ID != "second" || !strings.Contains(got[1].Correction, `DIS- APPEARED AT`) ||
		!strings.Contains(got[2].Correction, `AT ONCE.`) || !got[3].SourceTextLocked || got[3].SourceText != requests[4].SourceText {
		t.Fatalf("failed to preserve the numbered cross-panel sentence and owned source: %+v", got)
	}
	if got := linkedCaptionRequests(requests[:3]); len(got) != 0 {
		t.Fatalf("two numbers alone don't establish a printed sequence: %+v", got)
	}
	for _, index := range []int{0, 2, 3} {
		entry := &requests[index]
		entry.CaptionOrdinal, entry.SourceText, _ = strings.Cut(entry.SourceText, " ")
		entry.ProtectedCaptionOrdinal = true
	}
	got = linkedCaptionRequests(requests)
	if len(got) != 4 || got[1].CaptionOrdinal != "8" || got[1].SourceText != "THE FOREST DIS-" ||
		!strings.Contains(got[1].Correction, `DIS- APPEARED AT`) {
		t.Fatalf("original ordinals failed to link owned caption bodies across panels: %+v", got)
	}
	for _, index := range []int{0, 2, 3} {
		requests[index].ProtectedCaptionOrdinal = false
		requests[index].CaptionOrdinal = ""
	}
	// Scanned folios may omit their numbers from both OCR readings. The
	// separate credit and same-row continuation still anchor these strips.
	requests[2].SourceText = "THE FOREST DIS"
	requests[3].SourceText = "APPEARED AT"
	requests[4].SourceText = "(COPYRIGHT, 1912) ONCE."
	got = linkedCaptionRequests(requests[2:])
	if len(got) != 3 || !strings.Contains(got[0].Correction, "DIS APPEARED") || !strings.Contains(got[2].Correction, "AT ONCE.") {
		t.Fatalf("missing numbers hid the text continuation around the credit: %+v", got)
	}
	requests[2].SourceText = "THE FOREST DIS-"
	requests[3].SourceText = "[RE]APPEARED AT"
	requests[3].SourceReadings = []dom.SourceReading{{Text: "APPEARED", LineIndex: 0}}
	got = linkedCaptionRequests(requests[2:])
	if len(got) != 3 || !strings.Contains(got[0].Correction, `"DISAPPEARED"`) ||
		!strings.Contains(got[1].Correction, "bracketed prefix") || got[1].SourceText != requests[3].SourceText {
		t.Fatalf("an annotated prefix replaced independently observed glyphs: %+v", got)
	}
}

func TestCaptionReviewLinksAnObservedPanelSplitWithoutPrintedNumbers(t *testing.T) {
	requests := []NodeTranslationRequest{
		{ID: "left", ReadingOrder: 1, Track: "primary", BubbleSemantics: "floating_sfx",
			CaptionGroup: "100:45", BBox: []int{100, 45, 190, 30}, SourceLines: [][]int{{100, 45, 180, 12}, {100, 59, 180, 12}},
			SourceText: "They finally made their way through"},
		{ID: "separate", ReadingOrder: 2, Track: "primary", BubbleSemantics: "floating_sfx",
			BBox: []int{100, 5, 190, 30}, SourceLines: [][]int{{100, 5, 180, 12}, {100, 19, 180, 12}},
			SourceText: "Printed at the shop."},
		{ID: "right", ReadingOrder: 3, Track: "primary", BubbleSemantics: "floating_sfx",
			CaptionGroup: "100:45", BBox: []int{295, 45, 200, 12}, SourceLines: [][]int{{295, 45, 170, 12}},
			SourceText: "the tall grass and saw the road."},
	}
	got := linkedCaptionRequests(requests)
	if len(got) != 2 || !strings.Contains(got[0].Correction, "through the tall grass") {
		t.Fatalf("the continuation across a measured panel split was omitted: %+v", got)
	}
	requests[2].CaptionGroup = "295:45"
	if got := linkedCaptionRequests(requests); len(got) != 0 {
		t.Fatalf("unrelated neighboring paragraphs were joined: %+v", got)
	}
}

func TestProtectedCaptionOrdinalRemovesOnlyAnExtraCopy(t *testing.T) {
	request := NodeTranslationRequest{ProtectedCaptionOrdinal: true, SourceReadings: []dom.SourceReading{{LineIndex: 0, Text: "THROUGH ALARGE FOREST"}}}
	draft := NodeTranslationResult{
		SourceText: "4 THROUGH A LARGE FOREST\nAFTER 4 DAYS", TargetText: "4 穿过大森林，过了4天", TargetSegments: []string{"4", " 穿过", "大森林，", "过了4天"},
	}
	clean := removeProtectedCaptionOrdinal(request, draft)
	if clean.CaptionOrdinal != "4" || clean.SourceText != "THROUGH A LARGE FOREST\nAFTER 4 DAYS" ||
		clean.TargetText != "穿过大森林，过了4天" || strings.Join(clean.TargetSegments, "") != clean.TargetText || draft.TargetSegments[1] != " 穿过" {
		t.Fatalf("decorative ordinal leaked or inline quantity changed: %+v", clean)
	}
	if issue := translationFidelityIssue(request, clean, true); issue != "" {
		t.Fatalf("cleaned output failed fidelity: %s", issue)
	}
	request.SourceReadings = []dom.SourceReading{{LineIndex: 0, Text: "DAYS PASSED"}, {LineIndex: 0, Text: "4 DAYS PASSED"}}
	draft = NodeTranslationResult{CaptionOrdinal: "4", SourceText: "4 DAYS PASSED", TargetText: "4天过去了", TargetSegments: []string{"4天", "过去了"}}
	kept := removeProtectedCaptionOrdinal(request, draft)
	if kept.SourceText != draft.SourceText || kept.TargetText != draft.TargetText {
		t.Fatalf("owned opening quantity changed: %+v", kept)
	}
	request.SourceText, request.SourceTextLocked, request.CaptionOrdinal = "DAYS PASSED", true, "4"
	draft.SourceText, draft.TargetText, draft.TargetSegments = "DAYS PASSED", "4 几天过去了", []string{"4 几天", "过去了"}
	clean = removeProtectedCaptionOrdinal(request, draft)
	if clean.SourceText != request.SourceText || clean.TargetText != "几天过去了" || strings.Join(clean.TargetSegments, "") != clean.TargetText {
		t.Fatalf("locked caption reintroduced decorative digit: %+v", clean)
	}
}

func TestCaptionReviewRejoinsPrintedWordAcrossRowWithSeparateCredit(t *testing.T) {
	requests := []NodeTranslationRequest{
		{ID: "prev", ReadingOrder: 1, Track: "primary", BubbleSemantics: "floating_sfx",
			BBox: []int{600, 12, 250, 30}, SourceLines: [][]int{{600, 12, 240, 12}, {600, 27, 240, 12}},
			SourceText: "The landscape dis-"},
		{ID: "credit", ReadingOrder: 2, Track: "primary", BubbleSemantics: "floating_sfx",
			BBox: []int{300, 56, 100, 24}, SourceLines: [][]int{{300, 56, 90, 11}, {300, 68, 90, 11}},
			SourceText: "(Printed by the publisher.)"},
		{ID: "next", ReadingOrder: 3, Track: "primary", BubbleSemantics: "floating_sfx",
			CaptionGroup: "0:86", BBox: []int{20, 86, 180, 28}, SourceLines: [][]int{{20, 86, 170, 12}, {20, 100, 170, 12}},
			SourceText: "appeared in the mist."},
	}
	got := captionContinuations(requests)
	if len(got) != 2 || !strings.Contains(got["prev"], "disappeared") || !strings.Contains(got["next"], "disappeared") {
		t.Fatalf("the first caption of the next row lost its preceding word fragment: %+v", got)
	}
}

func TestVisualFidelityCanRestartDraftAfterNumberWasNormalizedTwice(t *testing.T) {
	source := "1日平均作業時間8時間"
	bad := NodeTranslationResult{ID: "n", SourceText: source, TargetText: "日均作业8小时", TargetSegments: []string{"日均作业", "8小时"}}
	good := NodeTranslationResult{ID: "n", SourceText: source, TargetText: "每1天平均作业8小时", TargetSegments: []string{"每1天", "平均作业", "8小时"}}
	backend := &fidelityBackend{results: [][]NodeTranslationResult{{bad}, {bad}, {good}}}
	compiler := &Compiler{backend: backend}
	compiler.cfg.LLMVision = true
	results, err := runFidelityLocalize(compiler, "zh-CN", []NodeTranslationRequest{{ID: "n", SourceText: source}})
	if err != nil || len(results) != 1 || results[0].TargetText != good.TargetText {
		t.Fatalf("fresh repair did not recover explicit quantity: %+v, %v", results, err)
	}
	if len(backend.calls) != 3 || backend.calls[2][0].DraftTranslation != "" || backend.calls[2][0].SourceText != source ||
		!strings.Contains(backend.calls[2][0].Correction, `["1"]`) {
		t.Fatalf("fresh repair must clear failed draft and preserve source: %+v", backend.calls[2][0])
	}
}

func TestFidelityChecksExactSegmentationAndNumericRuns(t *testing.T) {
	cases := []struct {
		source, target string
		segments       []string
		valid          bool
	}{
		{"16:45 on 16/4", "16/4的16:45", []string{"16/4的", "16:45"}, true},
		{"12", "112", []string{"112"}, false},
		{"no digits", "新增3", []string{"新增", "3"}, false},
		{"１２", "１２", []string{"１２"}, true},
		{"a b", "甲 乙", []string{"甲", "乙"}, false},
		{"a b", "甲 乙", []string{"甲 ", "乙"}, true},
		{"source", "完整译文", nil, false},
	}
	for _, c := range cases {
		issue := translationFidelityIssue(NodeTranslationRequest{SourceText: c.source}, NodeTranslationResult{TargetText: c.target, TargetSegments: c.segments}, false)
		if (issue == "") != c.valid {
			t.Fatalf("%q => %q issue=%q", c.source, c.target, issue)
		}
	}
}

func TestAnonymousSourceSymbolsSurviveTranslationAndAutomaticRepair(t *testing.T) {
	for _, c := range []struct {
		source, target string
		valid          bool
	}{
		{"×××君、○○さん", "×××同学、○○先生", true},
		{"×××君", "某同学", false},
		{"×××君", "××同学", false},
		{"×××君と×××君", "×××同学", false},
		{"〇〇、●●", "●●和〇〇", true},
		{"○○", "〇〇", false},
		{"plain source", "新增×××", false},
		{"2×3", "2乘3", true},
		{"×××君", "×××君他", true}, // Symbol conservation alone cannot certify referent grammar.
	} {
		issue := translationFidelityIssue(NodeTranslationRequest{SourceText: c.source}, NodeTranslationResult{TargetText: c.target, TargetSegments: []string{c.target}}, false)
		if (issue == "") != c.valid {
			t.Fatalf("%q => %q: %s", c.source, c.target, issue)
		}
	}
	yes := true
	request := NodeTranslationRequest{ID: "anonymous", SourceText: "×××君", SourceTextLocked: true}
	backend := &fidelityBackend{results: [][]NodeTranslationResult{
		{{ID: request.ID, IsText: &yes, SourceText: request.SourceText, TargetText: "那位同学", TargetSegments: []string{"那位同学"}}},
		{{ID: request.ID, IsText: &yes, SourceText: request.SourceText, TargetText: "×××同学", TargetSegments: []string{"×××同学"}}},
	}}
	results, err := runFidelityLocalize(&Compiler{backend: backend}, "zh-CN", []NodeTranslationRequest{request})
	if err != nil || len(backend.calls) != 2 || len(results) != 1 || results[0].TargetText != "×××同学" || !strings.Contains(backend.calls[1][0].Correction, "masking-symbol") {
		t.Fatalf("anonymous omission did not trigger grounded repair: %+v / %v", backend.calls, err)
	}
}

func TestNormalizeChineseEllipsesAndCompilerIntegration(t *testing.T) {
	cases := []struct {
		text     string
		segs     []string
		wantText string
		wantSegs []string
	}{
		{"等…", []string{"等…"}, "等……", []string{"等……"}},
		{"………真的", []string{"………", "真的"}, "……真的", []string{"……", "真的"}},
		{"……好", []string{"……好"}, "……好", []string{"……好"}},
		{"等……什么", []string{"等…", "…", "什么"}, "等……什么", []string{"等……", "什么"}},
		{"等……啊", []string{"等…", "…啊"}, "等……啊", []string{"等……", "啊"}},
		{"123…×××君…○○", []string{"123…", "×××君", "…○○"}, "123……×××君……○○", []string{"123……", "×××君", "……○○"}},
	}
	for _, tc := range cases {
		gotText, gotSegs := normalizeChineseEllipses(tc.text, tc.segs)
		if gotText != tc.wantText {
			t.Fatalf("normalizeChineseEllipses(%q) text=%q want %q", tc.text, gotText, tc.wantText)
		}
		if len(gotSegs) != len(tc.wantSegs) {
			t.Fatalf("normalizeChineseEllipses(%v) segs=%v want %v", tc.segs, gotSegs, tc.wantSegs)
		}
		for i := range gotSegs {
			if gotSegs[i] != tc.wantSegs[i] || gotSegs[i] == "" {
				t.Fatalf("segment %d=%q want %q", i, gotSegs[i], tc.wantSegs[i])
			}
		}
		if strings.Join(gotSegs, "") != gotText {
			t.Fatalf("joined segments mismatch: %v vs %q", gotSegs, gotText)
		}
		issue := translationFidelityIssue(
			NodeTranslationRequest{SourceText: "123 ×××君 ○○"},
			NodeTranslationResult{TargetText: gotText, TargetSegments: gotSegs},
			false,
		)
		if strings.Contains(tc.text, "123") && issue != "" {
			t.Fatalf("unexpected fidelity issue after normalization: %s", issue)
		}
	}

	req := NodeTranslationRequest{ID: "ell-1", SourceText: "…123 ×××君"}
	yes := true
	zhBackend := &fidelityBackend{results: [][]NodeTranslationResult{{
		{ID: req.ID, IsText: &yes, SourceText: req.SourceText, TargetText: "…123 ×××君", TargetSegments: []string{"…", "123 ", "×××君"}},
	}}}
	zhOut, err := runFidelityLocalize(&Compiler{backend: zhBackend}, "zh-CN", []NodeTranslationRequest{req})
	if err != nil || len(zhOut) != 1 || zhOut[0].TargetText != "……123 ×××君" {
		t.Fatalf("zh-CN localizeScriptComplete did not normalize ellipsis: %+v / %v", zhOut, err)
	}

	enBackend := &fidelityBackend{results: [][]NodeTranslationResult{{
		{ID: req.ID, IsText: &yes, SourceText: req.SourceText, TargetText: "…123 ×××君", TargetSegments: []string{"…", "123 ", "×××君"}},
	}}}
	enOut, err := runFidelityLocalize(&Compiler{backend: enBackend}, "en", []NodeTranslationRequest{req})
	if err != nil || len(enOut) != 1 || enOut[0].TargetText != "…123 ×××君" {
		t.Fatalf("en localizeScriptComplete altered non-Chinese ellipsis: %+v / %v", enOut, err)
	}
}

func TestAnnotateDiscourseTopologyHints(t *testing.T) {
	reqs := []NodeTranslationRequest{
		{ID: "close", ReadingOrder: 2, SourceText: "犯人だったのか」"},
		{ID: "mixed", ReadingOrder: 0, SourceText: "だから言ったのに（…まさか本当だとは）"},
		{ID: "open", ReadingOrder: 1, SourceText: "「君が……"},
	}
	annotateDiscourseTopology(reqs)
	if reqs[1].DiscourseHint != "mixed_outer_and_parenthetical_monologue" {
		t.Fatalf("mixed node DiscourseHint=%q", reqs[1].DiscourseHint)
	}
	if reqs[2].DiscourseHint != "unclosed_quote_or_paren_continues_to_next" {
		t.Fatalf("open node DiscourseHint=%q", reqs[2].DiscourseHint)
	}
	if reqs[0].DiscourseHint != "closes_quote_or_paren_from_prev" {
		t.Fatalf("close node DiscourseHint=%q", reqs[0].DiscourseHint)
	}

	split := []NodeTranslationRequest{
		{ID: "n1", ReadingOrder: 0, Track: "primary", SourceText: "範囲攻撃の余波で、"},
		{ID: "n2", ReadingOrder: 1, Track: "primary", SourceText: "死んでしまったか"},
	}
	annotateDiscourseTopology(split)
	if !strings.Contains(split[0].DiscourseHint, "clause_continues_to_next") {
		t.Fatalf("expected clause_continues_to_next on n1, got %q", split[0].DiscourseHint)
	}
	if !strings.Contains(split[1].DiscourseHint, "continues_clause_from_prev") {
		t.Fatalf("expected continues_clause_from_prev on n2, got %q", split[1].DiscourseHint)
	}
}
