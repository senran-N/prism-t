package narrative

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

func TestUnchangedSurfaceTextHanziScriptEquivalence(t *testing.T) {
	cases := []struct {
		name       string
		bubbleKind string
		visualRole string
		source     string
		target     string
		targetLang string
		want       bool
	}{
		{"episode_shinjitai_zh_cn", "floating_sfx", "", "第13話", "第13话", "zh-CN", true},
		{"episode_shinjitai_zh_tw", "floating_sfx", "", "第13話", "第13话", "zh-TW", true},
		{"episode_fullwidth_digits", "diegetic_surface", "", "第１３話", "第13话", "zh-CN", true},
		{"episode_sign_role_over_narration_box", "narration_box", "sign", "第13話", "第13话", "zh-CN", true},
		{"final_episode_zh_cn", "floating_sfx", "", "最終回", "最终回", "zh-CN", true},
		{"final_episode_zh_tw", "diegetic_surface", "", "最終回", "最终回", "zh-TW", true},
		{"volume_shinjitai_zh_cn", "floating_sfx", "", "第2巻", "第2卷", "zh-CN", true},
		{"volume_shinjitai_zh_tw", "floating_sfx", "", "第2巻", "第2卷", "zh-TW", true},
		{"transitive_variant_chain", "floating_sfx", "", "蕓", "艺", "zh-CN", true},
		{"fullwidth_ascii_nfkc_en", "floating_sfx", "", "ＵＮＩＴ ０１", "UNIT 01", "en-US", true},
		{"semantic_diff_tegami_letter", "floating_sfx", "", "手紙", "信", "zh-CN", false},
		{"semantic_diff_eki_station", "floating_sfx", "", "駅", "站", "zh-CN", false},
		{"contains_hiragana_ore_wa", "floating_sfx", "", "俺は", "我", "zh-CN", false},
		{"english_translation_chapter_13", "floating_sfx", "", "第13話", "Chapter 13", "en-US", false},
		{"non_chinese_target_does_not_fold_hanzi", "floating_sfx", "", "第13話", "第13话", "en-US", false},
		{"speech_oval_never_skipped", "speech_oval", "", "第13話", "第13话", "zh-CN", false},
		{"speech_oval_dialogue_never_skipped", "speech_oval", "dialogue", "第13話", "第13话", "zh-CN", false},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got := isUnchangedSurfaceText(tc.bubbleKind, tc.visualRole, tc.source, tc.target, tc.targetLang)
			if got != tc.want {
				t.Fatalf("isUnchangedSurfaceText(%q, %q, %q, %q, %q) = %v, want %v",
					tc.bubbleKind, tc.visualRole, tc.source, tc.target, tc.targetLang, got, tc.want)
			}
		})
	}

	// Verify isHanziScriptEquivalent rejects any source containing Hiragana or Katakana (including halfwidth).
	for _, tc := range []struct {
		source, target, lang string
		want                 bool
	}{
		{"第13話", "第13话", "zh-CN", true},
		{"第１３話", "第13话", "zh-TW", true},
		{"最終回", "最终回", "zh-CN", true},
		{"第2巻", "第2卷", "zh-CN", true},
		{"俺は", "俺は", "zh-CN", false},
		{"ｱｲ", "アイ", "zh-CN", false},
		{"第13話", "第13话", "en-US", false},
		{"", "", "zh-CN", false},
	} {
		if got := isHanziScriptEquivalent(tc.source, tc.target, tc.lang); got != tc.want {
			t.Fatalf("isHanziScriptEquivalent(%q, %q, %q) = %v, want %v", tc.source, tc.target, tc.lang, got, tc.want)
		}
	}
}

func TestCompilePageTranslationsSkipsHanziEquivalentSurfaceText(t *testing.T) {
	st, err := store.Open(filepath.Join(t.TempDir(), "hanzi_surface.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "SurfaceHanzi", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}

	backend := &responseBackend{
		perceptions: []PagePerception{{
			Nodes: []PerceivedNode{
				{ID: "roof_ep", IsText: true, Role: "sign", SourceText: "第13話"},
				{ID: "corner_end", IsText: true, Role: "sign", SourceText: "最終回"},
				{ID: "bubble_ep", IsText: true, Role: "dialogue", SourceText: "第13話"},
				{ID: "dlg", IsText: true, Role: "dialogue", SourceText: "おはよう"},
			},
			ReadingOrder: []string{"roof_ep", "corner_end", "bubble_ep", "dlg"},
		}},
		responses: [][]ScriptTurnResult{{
			{ID: "roof_ep", TargetSegments: []string{"第13话"}},
			{ID: "corner_end", TargetSegments: []string{"最终回"}},
			{ID: "bubble_ep", TargetSegments: []string{"第13话"}},
			{ID: "dlg", TargetSegments: []string{"早上好"}},
		}},
	}
	page := dom.PageDOM{Nodes: []dom.TextNode{
		{ID: "roof_ep", BubbleKind: "floating_sfx", RecognitionPending: true, BBox: []int{0, 0, 10, 10}},
		{ID: "corner_end", BubbleKind: "narration_box", RecognitionPending: true, BBox: []int{12, 0, 10, 10}},
		{ID: "bubble_ep", BubbleKind: "speech_oval", RecognitionPending: true, BBox: []int{0, 12, 10, 10}},
		{ID: "dlg", BubbleKind: "speech_oval", RecognitionPending: true, BBox: []int{12, 12, 10, 10}},
	}}
	compiler := NewCompilerWithBackend(config.Config{LLMVision: true, LLMBatchSize: 16, TargetLang: "zh-CN"}, backend)
	if err := compiler.CompilePageTranslations(ctx, st, work.ID, "Ch13", 0, "zh-CN", &page, makeBlankVisionTestPNG(32, 32)); err != nil {
		t.Fatalf("CompilePageTranslations: %v", err)
	}

	if len(page.Nodes) != 2 || page.Nodes[0].ID != "bubble_ep" || page.Nodes[1].ID != "dlg" {
		t.Fatalf("expected only speech_oval nodes kept, got %+v", page.Nodes)
	}
	if len(page.RejectedRegions) != 2 {
		t.Fatalf("expected 2 Hanzi-equivalent surface regions rejected, got %+v", page.RejectedRegions)
	}
	for idx, wantID := range []string{"roof_ep", "corner_end"} {
		rej := page.RejectedRegions[idx]
		if rej.ID != wantID || rej.Reason != "unchanged_surface_text" {
			t.Fatalf("rejected[%d] = %+v, want ID=%q Reason=unchanged_surface_text", idx, rej, wantID)
		}
	}
}

func TestStage1KeepOriginalExcludesNodeFromStage2AndStage3(t *testing.T) {
	var stage1Payload map[string]any
	var stage1HasKeepOriginalProp bool
	var stage1HasKeepOriginalReq bool
	var stage2Body string
	var stage3Body string

	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Format struct {
				Schema struct {
					Name   string         `json:"name"`
					Schema map[string]any `json:"schema"`
				} `json:"json_schema"`
			} `json:"response_format"`
			Messages []struct {
				Content json.RawMessage `json:"content"`
			} `json:"messages"`
		}
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Errorf("decode request: %v", err)
			return
		}
		switch req.Format.Schema.Name {
		case "comic_page_perception":
			props := req.Format.Schema.Schema["properties"].(map[string]any)
			nodesItem := props["nodes"].(map[string]any)["items"].(map[string]any)
			nodeProps := nodesItem["properties"].(map[string]any)
			_, stage1HasKeepOriginalProp = nodeProps["keep_original"]
			for _, f := range nodesItem["required"].([]any) {
				if f.(string) == "keep_original" {
					stage1HasKeepOriginalReq = true
				}
			}
			var parts []struct {
				Type string `json:"type"`
				Text string `json:"text"`
			}
			_ = json.Unmarshal(req.Messages[1].Content, &parts)
			if len(parts) > 0 {
				_ = json.Unmarshal([]byte(parts[0].Text), &stage1Payload)
			}
			writeChatStream(w, `{"nodes":[
				{"id":"node_title","is_text":true,"keep_original":true,"role":"sign","source_text":"第13話","speaker":"","scene_cue":"屋顶章节标题","reason":"中文读者可直接阅读的纯汉字话数标"},
				{"id":"node_url","is_text":false,"keep_original":false,"role":"non_text","source_text":"","speaker":"","scene_cue":"","reason":"browser status bar URL tooltip"},
				{"id":"node_dlg","is_text":true,"keep_original":false,"role":"dialogue","source_text":"おはよう","speaker":"主角","scene_cue":"微笑打招呼","reason":""}
			],"reading_order":["node_title","node_dlg","node_url"]}`)
		case "comic_chapter_director_plan":
			stage2Body = string(req.Messages[1].Content)
			writeChatStream(w, `{"characters":[],"relations":[],"glossary":[],"chapter_summary":"主角打招呼。"}`)
		case "comic_page_script_localization":
			stage3Body = string(req.Messages[1].Content)
			writeChatStream(w, `{"turns":[{"badge":1,"intent":"日常问候","target_segments":["早上好"],"rubies":[]}]}`)
		default:
			t.Errorf("unexpected schema %q", req.Format.Schema.Name)
		}
	}))
	defer server.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "stage1_keep.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "KeepOriginalWork", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}

	page := dom.PageDOM{
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{ID: "node_title", ReadingOrder: 0, BubbleKind: "floating_sfx", BBox: []int{10, 10, 40, 20}, RecognitionPending: true},
			{ID: "node_url", ReadingOrder: 1, BubbleKind: "floating_sfx", BBox: []int{2, 85, 60, 10}, RecognitionPending: true},
			{ID: "node_dlg", ReadingOrder: 2, BubbleKind: "speech_oval", BBox: []int{50, 20, 40, 40}, RecognitionPending: true, CharBudgetMax: 16},
		},
	}
	cfg := config.Config{DataDir: t.TempDir(), LLMBaseURL: server.URL, LLMModel: "mock", LLMVision: true, TargetLang: "zh-CN"}
	if err := NewCompiler(cfg).CompilePageTranslations(ctx, st, work.ID, "Ch13", 0, "zh-CN", &page, makeBlankVisionTestPNG(100, 100)); err != nil {
		t.Fatalf("CompilePageTranslations: %v", err)
	}

	if !stage1HasKeepOriginalProp || !stage1HasKeepOriginalReq {
		t.Fatalf("Stage-1 schema missing keep_original (prop=%v req=%v)", stage1HasKeepOriginalProp, stage1HasKeepOriginalReq)
	}
	if stage1Payload["target_lang"] != "zh-CN" {
		t.Fatalf("Stage-1 payload target_lang = %v, want zh-CN", stage1Payload["target_lang"])
	}
	if strings.Contains(stage2Body, "第13話") || strings.Contains(stage2Body, "node_title") || strings.Contains(stage2Body, "node_url") {
		t.Fatalf("Stage-2 received keep_original or non_text node: %s", stage2Body)
	}
	if strings.Contains(stage3Body, "第13話") {
		t.Fatalf("Stage-3 received keep_original node: %s", stage3Body)
	}
	if len(page.Nodes) != 1 || page.Nodes[0].ID != "node_dlg" || page.Nodes[0].TargetText != "早上好" {
		t.Fatalf("expected only node_dlg localized, got %+v", page.Nodes)
	}
	if len(page.RejectedRegions) != 2 {
		t.Fatalf("expected 2 rejected regions (keep_original + non_text), got %+v", page.RejectedRegions)
	}
	if page.RejectedRegions[0].ID != "node_title" || !strings.HasPrefix(page.RejectedRegions[0].Reason, "keep_original:") {
		t.Fatalf("expected node_title recorded with keep_original prefix, got %+v", page.RejectedRegions[0])
	}
	if page.RejectedRegions[1].ID != "node_url" {
		t.Fatalf("expected node_url recorded in RejectedRegions, got %+v", page.RejectedRegions[1])
	}
}

func TestPresetKeepOriginalNodeBypassesLLMAndPreservesDOM(t *testing.T) {
	ctx := context.Background()

	// Case 1: Mixed page with one pre-set KeepOriginal node and one normal node.
	var perceivedIDs []string
	var plannedIDs []string
	var localizedIDs []string
	mb := &keepOrigTrackingBackend{
		onPerceive: func(nodes []NodeTranslationRequest) PagePerception {
			out := make([]PerceivedNode, len(nodes))
			order := make([]string, len(nodes))
			for i, n := range nodes {
				perceivedIDs = append(perceivedIDs, n.ID)
				out[i] = PerceivedNode{ID: n.ID, IsText: true, Role: "dialogue", SourceText: "おはよう"}
				order[i] = n.ID
			}
			return PagePerception{Nodes: out, ReadingOrder: order}
		},
		onPlan: func(in ChapterPlanInput) {
			for _, pg := range in.Pages {
				for _, l := range pg.Lines {
					plannedIDs = append(plannedIDs, l.ID)
				}
			}
		},
		onLocalize: func(in ScriptLocalizationInput) []ScriptTurnResult {
			out := make([]ScriptTurnResult, len(in.Nodes))
			for i, n := range in.Nodes {
				localizedIDs = append(localizedIDs, n.ID)
				out[i] = ScriptTurnResult{ID: n.ID, Intent: "问候", TargetSegments: []string{"早上好"}}
			}
			return out
		},
	}

	page := dom.PageDOM{
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{ID: "node_keep", ReadingOrder: 0, BubbleKind: "floating_sfx", BBox: []int{5, 5, 30, 15}, SourceText: "第13話", KeepOriginal: true},
			{ID: "node_dlg", ReadingOrder: 1, BubbleKind: "speech_oval", BBox: []int{40, 20, 40, 40}, RecognitionPending: true, CharBudgetMax: 16},
		},
	}
	comp := NewCompilerWithBackend(config.Config{LLMVision: true, TargetLang: "zh-CN"}, mb)
	if err := comp.CompilePageTranslations(ctx, nil, 0, "Ch13", 0, "zh-CN", &page, makeBlankVisionTestPNG(100, 100)); err != nil {
		t.Fatalf("CompilePageTranslations mixed: %v", err)
	}
	if len(perceivedIDs) != 1 || perceivedIDs[0] != "node_dlg" {
		t.Fatalf("Stage-1 saw KeepOriginal node: %v", perceivedIDs)
	}
	if len(plannedIDs) != 1 || plannedIDs[0] != "node_dlg" {
		t.Fatalf("Stage-2 saw KeepOriginal node: %v", plannedIDs)
	}
	if len(localizedIDs) != 1 || localizedIDs[0] != "node_dlg" {
		t.Fatalf("Stage-3 saw KeepOriginal node: %v", localizedIDs)
	}
	if len(page.Nodes) != 2 || !page.Nodes[0].KeepOriginal || page.Nodes[0].TargetText != "" || page.Nodes[1].TargetText != "早上好" {
		t.Fatalf("unexpected mixed DOM result: %+v", page.Nodes)
	}
	if len(page.RejectedRegions) != 0 {
		t.Fatalf("pre-set KeepOriginal node must stay in Nodes, not RejectedRegions: %+v", page.RejectedRegions)
	}

	// Case 2: Page containing ONLY pre-set KeepOriginal node (even with empty SourceText and LLMVision=false) makes 0 LLM calls.
	calls := 0
	zeroBackend := &keepOrigTrackingBackend{
		onPerceive: func(nodes []NodeTranslationRequest) PagePerception { calls++; return PagePerception{} },
		onPlan:     func(ChapterPlanInput) { calls++ },
		onLocalize: func(ScriptLocalizationInput) []ScriptTurnResult { calls++; return nil },
	}
	onlyKeep := dom.PageDOM{
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{ID: "node_only_keep", ReadingOrder: 0, BBox: []int{5, 5, 30, 15}, KeepOriginal: true},
		},
	}
	compNoVision := NewCompilerWithBackend(config.Config{LLMVision: false, TargetLang: "zh-CN"}, zeroBackend)
	if err := compNoVision.CompilePageTranslations(ctx, nil, 0, "Ch13", 0, "zh-CN", &onlyKeep, nil); err != nil {
		t.Fatalf("CompilePageTranslations only-KeepOriginal: %v", err)
	}
	if calls != 0 {
		t.Fatalf("expected 0 LLM calls for only-KeepOriginal page, got %d", calls)
	}
	if onlyKeep.TargetLang != "zh-CN" || len(onlyKeep.Nodes) != 1 || !onlyKeep.Nodes[0].KeepOriginal {
		t.Fatalf("unexpected only-KeepOriginal DOM: %+v", onlyKeep)
	}
}

func TestPerceptionContextHashInvalidatesOnTargetLangChange(t *testing.T) {
	cfg := config.Config{LLMBaseURL: "http://example", LLMModel: "m1"}
	reqs := []NodeTranslationRequest{{ID: "n1", BBox: []int{0, 0, 10, 10}}}
	hZH, err := perceptionContextHash(cfg, "zh-CN", "manga_rtl", reqs, []byte("img"))
	if err != nil {
		t.Fatal(err)
	}
	hEN, err := perceptionContextHash(cfg, "en-US", "manga_rtl", reqs, []byte("img"))
	if err != nil {
		t.Fatal(err)
	}
	if hZH == hEN {
		t.Fatalf("expected perceptionContextHash to differ across target languages, both=%q", hZH)
	}
}

type keepOrigTrackingBackend struct {
	fixtureSourceOrdering
	onPerceive func([]NodeTranslationRequest) PagePerception
	onPlan     func(ChapterPlanInput)
	onLocalize func(ScriptLocalizationInput) []ScriptTurnResult
}

func (*keepOrigTrackingBackend) TranscribeNodes(_ context.Context, reqs []SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return fixtureSources(reqs, nil), nil
}

func (b *keepOrigTrackingBackend) PerceivePage(_ context.Context, _ string, nodes []NodeTranslationRequest) (PagePerception, error) {
	if b.onPerceive != nil {
		return b.onPerceive(nodes), nil
	}
	return PagePerception{}, nil
}

func (b *keepOrigTrackingBackend) PlanChapter(_ context.Context, _ string, input ChapterPlanInput) (ChapterPlan, error) {
	if b.onPlan != nil {
		b.onPlan(input)
	}
	return ChapterPlan{}, nil
}

func (b *keepOrigTrackingBackend) LocalizeScript(_ context.Context, _ string, input ScriptLocalizationInput) ([]ScriptTurnResult, error) {
	if b.onLocalize != nil {
		return b.onLocalize(input), nil
	}
	return nil, nil
}
