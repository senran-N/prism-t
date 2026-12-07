package narrative

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"image/jpeg"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"slices"
	"strings"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

type mockScriptBackend struct {
	fixtureSourceOrdering
	perceiveCalls []string
	planInputs    []ChapterPlanInput
	scriptInputs  []ScriptLocalizationInput
	perception    PagePerception
	plan          ChapterPlan
	turnsQueue    [][]ScriptTurnResult
}

func (m *mockScriptBackend) TranscribeNodes(_ context.Context, reqs []SourceNodeRequest) ([]dom.SourceTranscription, error) {
	return fixtureSources(reqs, nil), nil
}

func (m *mockScriptBackend) PerceivePage(_ context.Context, formatProfile string, nodes []NodeTranslationRequest) (PagePerception, error) {
	m.perceiveCalls = append(m.perceiveCalls, formatProfile)
	return m.perception, nil
}

func (m *mockScriptBackend) PlanChapter(_ context.Context, _ string, input ChapterPlanInput) (ChapterPlan, error) {
	m.planInputs = append(m.planInputs, input)
	return m.plan, nil
}

func (m *mockScriptBackend) LocalizeScript(_ context.Context, _ string, input ScriptLocalizationInput) ([]ScriptTurnResult, error) {
	m.scriptInputs = append(m.scriptInputs, input)
	idx := len(m.scriptInputs) - 1
	if idx < len(m.turnsQueue) {
		return m.turnsQueue[idx], nil
	}
	out := make([]ScriptTurnResult, len(input.Nodes))
	for i, n := range input.Nodes {
		out[i] = ScriptTurnResult{ID: n.ID, Intent: "ok", TargetSegments: []string{"译文"}}
	}
	return out, nil
}

func TestThreeStagePipelineCorrectsOrderActivatesPersonaAndLocalizesInOrder(t *testing.T) {
	ctx := context.Background()
	st, err := store.Open(filepath.Join(t.TempDir(), "three_stage.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	work, err := st.EnsureWork(ctx, "DragonTest", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	// Pre-populate one user-curated glossary term and verify Stage 2 never overwrites it.
	if err := st.UpsertGlossaryTerm(ctx, store.GlossaryTerm{
		WorkID:     work.ID,
		SourceTerm: "チャンボ",
		TargetTerm: "昌博（人工定名）",
		Notes:      "manual",
	}); err != nil {
		t.Fatal(err)
	}

	// Simulate page 015 where upstream geometry mis-ordered right-bottom ("签名照") after mid-top ("第2名")
	// and misclassified a dialogue bubble as narration_box.
	p2 := 2
	page := dom.PageDOM{
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{ID: "node_001", ReadingOrder: 0, PanelIndex: &p2, Track: "primary", BubbleKind: "narration_box", BBox: []int{660, 580, 60, 140}, RecognitionPending: true, CharBudgetMax: 12},
			{ID: "node_002", ReadingOrder: 1, PanelIndex: &p2, Track: "primary", BubbleKind: "speech_oval", BBox: []int{365, 625, 90, 105}, RecognitionPending: true, CharBudgetMax: 24},
			{ID: "node_003", ReadingOrder: 2, PanelIndex: &p2, Track: "primary", BubbleKind: "narration_box", BBox: []int{510, 915, 85, 112}, RecognitionPending: true, CharBudgetMax: 22},
		},
	}

	mb := &mockScriptBackend{
		perception: PagePerception{
			Nodes: []PerceivedNode{
				{ID: "node_001", IsText: true, Role: "dialogue", SourceText: "3位は…", Speaker: "小韦恩", SceneCue: "台上宣布奖品"},
				{ID: "node_002", IsText: true, Role: "dialogue", SourceText: "2位は…Aランクのお宝です!", Speaker: "小韦恩", SceneCue: "接着宣布第二名奖品"},
				{ID: "node_003", IsText: true, Role: "dialogue", SourceText: "チャンボ王のサイン写真です!", Speaker: "小韦恩", SceneCue: "举起签名照片"},
			},
			// Visual panel boundary puts node_003 immediately after node_001, before node_002!
			ReadingOrder: []string{"node_001", "node_003", "node_002"},
		},
		plan: ChapterPlan{
			Characters: []CharacterProfileBrief{
				{NameRaw: "リトル・ウエイン", NameTarget: "小韦恩", FirstPerson: "我", SpeechStyle: "礼貌恭敬的司仪"},
				{NameRaw: "チャンボ", NameTarget: "昌波", FirstPerson: "本大爷", SpeechStyle: "嚣张随性"},
			},
			Relations: []CharacterRelationBrief{
				{FromName: "小韦恩", ToName: "昌波", Honorific: "昌博大人", RegisterNote: "敬语"},
			},
			Glossary: []GlossaryBrief{
				{Source: "チャンボ", Target: "昌波", Kind: "person"},
				{Source: "Aランク", Target: "A级", Kind: "term"},
			},
			ChapterSummary: "小韦恩在台上依次公布第三名和第二名的奖品。",
		},
		turnsQueue: [][]ScriptTurnResult{{
			{ID: "node_001", Intent: "宣布第三名", TargetSegments: []string{"第三名是……"}},
			{ID: "node_003", Intent: "揭晓第三名奖品是签名照", TargetSegments: []string{"昌博（人工定名）王的", "签名照！"}},
			{ID: "node_002", Intent: "公布第二名丰厚奖品", TargetSegments: []string{"第二名是……", "A级宝物！"}},
		}},
	}

	comp := NewCompilerWithBackend(config.Config{LLMVision: true, TargetLang: "zh-CN"}, mb)
	if err := comp.CompilePageTranslations(ctx, st, work.ID, "Ch24", 0, "zh-CN", &page, makeBlankVisionTestPNG(800, 1133)); err != nil {
		t.Fatalf("CompilePageTranslations: %v", err)
	}

	// Verify Stage-1 visual reading order repair took effect.
	gotOrder := []string{page.Nodes[0].ID, page.Nodes[1].ID, page.Nodes[2].ID}
	if !slices.Equal(gotOrder, []string{"node_001", "node_003", "node_002"}) {
		t.Fatalf("visual reading_order repair not applied: %v", gotOrder)
	}
	if page.Nodes[0].VisualRole != "dialogue" || page.Nodes[0].SpeakerCue != "小韦恩" {
		t.Fatalf("visual role/speaker cue not persisted: %+v", page.Nodes[0])
	}

	// Verify Stage-3 received nodes strictly in repaired reading order + summary + cast + manual glossary intact.
	if len(mb.scriptInputs) != 1 || len(mb.scriptInputs[0].Nodes) != 3 {
		t.Fatalf("expected 1 Stage-3 call with 3 ordered nodes, got %d", len(mb.scriptInputs))
	}
	s3 := mb.scriptInputs[0]
	if s3.Nodes[0].ID != "node_001" || s3.Nodes[1].ID != "node_003" || s3.Nodes[2].ID != "node_002" {
		t.Fatalf("Stage-3 did not receive visually corrected order: %+v", s3.Nodes)
	}
	if s3.ChapterSummary != "小韦恩在台上依次公布第三名和第二名的奖品。" || len(s3.Characters) < 2 {
		t.Fatalf("Stage-2 summary/cast missing in Stage-3: summary=%q chars=%+v", s3.ChapterSummary, s3.Characters)
	}

	// Verify SQLite state machine was activated and manual glossary entry was never overwritten.
	gloss, err := st.ListGlossary(ctx, work.ID)
	if err != nil {
		t.Fatal(err)
	}
	foundManual, foundAuto := false, false
	for _, g := range gloss {
		if g.SourceTerm == "チャンボ" {
			foundManual = true
			if g.TargetTerm != "昌博（人工定名）" {
				t.Fatalf("auto planner overwrote manual glossary term: got %q", g.TargetTerm)
			}
		}
		if g.SourceTerm == "Aランク" && g.TargetTerm == "A级" {
			foundAuto = true
		}
	}
	if !foundManual || !foundAuto {
		t.Fatalf("unexpected persisted glossary: %+v", gloss)
	}
	summary, err := st.GetChapterSummary(ctx, work.ID, "Ch24")
	if err != nil || summary == "" {
		t.Fatalf("chapter summary not persisted: %q / %v", summary, err)
	}

	// Verify natural Chinese spoken numerals ("第三名", "第二名") passed fidelity cleanly!
	if page.Nodes[0].TargetText != "第三名是……" || page.Nodes[2].TargetText != "第二名是……A级宝物！" {
		t.Fatalf("unexpected final localized text: %+v", page.Nodes)
	}
}

func TestChineseSpokenNumeralFidelityAllowsNaturalOrdinalsButCatchesRealDrops(t *testing.T) {
	cases := []struct {
		name   string
		source string
		target string
		wantOK bool
	}{
		{"ordinal_3_to_chinese", "3位は…", "第三名是……", true},
		{"pair_2_3_to_chinese", "2位と3位の差ありすぎじゃない…?", "第二和第三名的差距也太大了吧……？", true},
		{"dropped_1_in_1day", "1日平均作業時間8時間", "日均作业8小时", false},
		{"explicit_1_chinese", "1日平均作業時間8時間", "每一天平均作业8小时", true},
		{"chapter_heading_protected", "7 - I suppose that explains it.", "七——我想这就是原因。", false},
		{"multidigit_strict", "12個ある", "十二个", false},
		{"time_strict", "16:45集合", "十六点四十五集合", false},
		{"leftover_kana_rejected", "すごいっ！", "好厉害っ！", false},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			issue := translationFidelityIssueForLang(
				NodeTranslationRequest{SourceText: tc.source},
				NodeTranslationResult{TargetText: tc.target, TargetSegments: []string{tc.target}},
				false,
				"zh-CN",
			)
			if (issue == "") != tc.wantOK {
				t.Fatalf("%s (%q -> %q): wantOK=%v, got issue=%q", tc.name, tc.source, tc.target, tc.wantOK, issue)
			}
		})
	}
}

func TestCompressionSkipsUnreasonablyTinyBudgetEstimate(t *testing.T) {
	node := dom.TextNode{
		ID:            "tiny_budget",
		BubbleKind:    "speech_oval",
		SourceText:    "2位と3位の差ありすぎじゃない…?",
		TargetText:    "第二名和第三名的差距也太大了吧……？",
		CharBudgetMax: 4, // Unrealistic tiny SDF estimate for an 18-rune sentence
		Style:         dom.StyleSpec{SourceFontSizePx: 22},
		Layout:        dom.TypesetLayout{FontSize: 13},
	}
	backend := &fidelityBackend{}
	c := NewCompilerWithBackend(config.Config{}, backend)
	got, err := c.CompressShrunkNodes(context.Background(), nil, 0, "Ch1", 0, "zh-CN", &dom.PageDOM{Nodes: []dom.TextNode{node}}, nil)
	if err != nil || len(got) != 0 || len(backend.calls) != 0 {
		t.Fatalf("expected distorted tiny budget to skip telegraphic compression: got=%v calls=%d err=%v", got, len(backend.calls), err)
	}
	if !strings.Contains(node.TargetText, "第二名") {
		t.Fatal("target text mutated unexpectedly")
	}
}

func TestStage3WireUsesVisualBadgesAndCheckpointMatchesInspectSchema(t *testing.T) {
	var stage3PayloadText string
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Format struct {
				Schema struct{ Name string } `json:"json_schema"`
			} `json:"response_format"`
			Messages []struct {
				Content json.RawMessage `json:"content"`
			} `json:"messages"`
		}
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Error(err)
			return
		}
		switch req.Format.Schema.Name {
		case "comic_page_perception":
			// Drop node_002 (false positive) and swap node_006 ahead of node_005.
			writeChatStream(w, `{"nodes":[
				{"id":"node_002","is_text":false,"role":"non_text","source_text":"","speaker":"","scene_cue":"","reason":"hair lines"},
				{"id":"node_005","is_text":true,"role":"dialogue","source_text":"2位は…宝物です!","speaker":"主持人","scene_cue":"公布第二名","reason":""},
				{"id":"node_006","is_text":true,"role":"dialogue","source_text":"王様の写真です!","speaker":"主持人","scene_cue":"公布第三名","reason":""}
			],"reading_order":["node_006","node_005","node_002"]}`)
		case "comic_chapter_director_plan":
			writeChatStream(w, `{"characters":[],"relations":[],"glossary":[],"chapter_summary":"主持人公布奖品。"}`)
		case "comic_page_script_localization":
			var parts []struct {
				Type string `json:"type"`
				Text string `json:"text"`
			}
			_ = json.Unmarshal(req.Messages[1].Content, &parts)
			stage3PayloadText = parts[0].Text
			writeChatStream(w, `{"turns":[
				{"badge":1,"intent":"公布第三名奖品","target_segments":["是国王的照片！"],"rubies":[]},
				{"badge":2,"intent":"公布第二名奖品","target_segments":["第二名是……宝物！"],"rubies":[]}
			]}`)
		}
	}))
	defer server.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "badges.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "Badges", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	page := dom.PageDOM{
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{ID: "node_002", ReadingOrder: 0, BubbleKind: "floating_sfx", BBox: []int{10, 10, 20, 20}, RecognitionPending: true},
			{ID: "node_005", ReadingOrder: 1, BubbleKind: "speech_oval", BBox: []int{40, 10, 60, 80}, RecognitionPending: true, CharBudgetMax: 24},
			{ID: "node_006", ReadingOrder: 2, BubbleKind: "speech_oval", BBox: []int{120, 10, 60, 80}, RecognitionPending: true, CharBudgetMax: 24},
		},
	}
	cfg := config.Config{DataDir: t.TempDir(), LLMBaseURL: server.URL, LLMModel: "mock", LLMVision: true, TargetLang: "zh-CN"}
	if err := NewCompiler(cfg).CompilePageTranslations(ctx, st, work.ID, "1", 0, "zh-CN", &page, makeBlankVisionTestPNG(240, 200)); err != nil {
		t.Fatalf("CompilePageTranslations: %v", err)
	}

	// Internal IDs must NOT appear in Stage-3 wire payload where they could collide with #1/#2 visual badges.
	if strings.Contains(stage3PayloadText, "node_006") || strings.Contains(stage3PayloadText, "node_005") {
		t.Fatalf("Stage-3 wire payload leaked colliding internal node IDs: %s", stage3PayloadText)
	}
	if len(page.Nodes) != 2 || page.Nodes[0].ID != "node_006" || page.Nodes[0].TargetText != "是国王的照片！" ||
		page.Nodes[1].ID != "node_005" || page.Nodes[1].TargetText != "第二名是……宝物！" {
		t.Fatalf("unexpected badge-mapped output: %+v", page.Nodes)
	}
	// RecognitionProgress.Results must only contain standard SourceTranscription records with is_text.
	if page.RecognitionProgress == nil || len(page.RecognitionProgress.Results) != 3 {
		t.Fatalf("expected 3 standard SourceTranscription checkpoints, got %+v", page.RecognitionProgress)
	}
	for k, raw := range page.RecognitionProgress.Results {
		var m map[string]any
		if err := json.Unmarshal(raw, &m); err != nil {
			t.Fatalf("unmarshal RecognitionProgress[%q]: %v", k, err)
		}
		if _, hasIsText := m["is_text"]; !hasIsText {
			t.Fatalf("RecognitionProgress[%q] missing is_text field (breaks inspect_result.py): %s", k, string(raw))
		}
		if m["line_order"] == nil || m["line_texts"] == nil {
			t.Fatalf("RecognitionProgress[%q] has null line_order/line_texts (breaks inspect_result.py): %s", k, string(raw))
		}
	}
}

func TestStage3DuplicateTargetAcrossDistinctSourcesTriggersTargetedRepair(t *testing.T) {
	ctx := context.Background()
	mb := &mockScriptBackend{
		perception: PagePerception{
			Nodes: []PerceivedNode{
				{ID: "n1", IsText: true, Role: "dialogue", SourceText: "王様のサイン入り写真です!", Speaker: "主持人"},
				{ID: "n2", IsText: true, Role: "dialogue", SourceText: "2位はAランクとBランクのお宝です!", Speaker: "主持人"},
			},
			ReadingOrder: []string{"n1", "n2"},
		},
		plan: ChapterPlan{ChapterSummary: "公布奖品"},
		turnsQueue: [][]ScriptTurnResult{
			// First call mistakenly outputs identical translation for two different source texts!
			{
				{ID: "n1", Intent: "错位", TargetSegments: []string{"第二名是A级和B级的宝物！"}},
				{ID: "n2", Intent: "第二名", TargetSegments: []string{"第二名是A级和B级的宝物！"}},
			},
			// Targeted repair fixes both cleanly.
			{
				{ID: "n1", Intent: "第三名奖品", TargetSegments: []string{"国王的亲笔签名照！"}},
				{ID: "n2", Intent: "第二名奖品", TargetSegments: []string{"第二名是A级和B级的宝物！"}},
			},
		},
	}
	page := dom.PageDOM{
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{ID: "n1", ReadingOrder: 0, BubbleKind: "speech_oval", BBox: []int{10, 10, 60, 80}, RecognitionPending: true, CharBudgetMax: 24},
			{ID: "n2", ReadingOrder: 1, BubbleKind: "speech_oval", BBox: []int{80, 10, 60, 80}, RecognitionPending: true, CharBudgetMax: 24},
		},
	}
	comp := NewCompilerWithBackend(config.Config{LLMVision: true, TargetLang: "zh-CN"}, mb)
	if err := comp.CompilePageTranslations(ctx, nil, 0, "Ch1", 0, "zh-CN", &page, makeBlankVisionTestPNG(200, 150)); err != nil {
		t.Fatalf("CompilePageTranslations: %v", err)
	}
	if len(mb.scriptInputs) != 2 {
		t.Fatalf("expected 1 initial + 1 duplicate-target repair call, got %d", len(mb.scriptInputs))
	}
	if page.Nodes[0].TargetText != "国王的亲笔签名照！" || page.Nodes[1].TargetText != "第二名是A级和B级的宝物！" {
		t.Fatalf("duplicate-target repair did not restore distinct translations: %+v", page.Nodes)
	}
}

func TestStage3WireOmitsDuplicatePageScriptAndUsesLowDetail768Overview(t *testing.T) {
	var seenPayloads []string
	var seenImageDetail string
	var seenOverviewMaxDim int

	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Format struct {
				Schema struct{ Name string } `json:"json_schema"`
			} `json:"response_format"`
			Messages []struct {
				Content json.RawMessage `json:"content"`
			} `json:"messages"`
		}
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Error(err)
			return
		}
		if req.Format.Schema.Name != "comic_page_script_localization" {
			t.Errorf("unexpected schema %q", req.Format.Schema.Name)
			return
		}
		var parts []struct {
			Type     string `json:"type"`
			Text     string `json:"text"`
			ImageURL *struct {
				URL    string `json:"url"`
				Detail string `json:"detail"`
			} `json:"image_url"`
		}
		if json.Unmarshal(req.Messages[1].Content, &parts) == nil && len(parts) > 0 {
			seenPayloads = append(seenPayloads, parts[0].Text)
			for _, part := range parts {
				if part.Type == "image_url" && part.ImageURL != nil {
					seenImageDetail = part.ImageURL.Detail
					const prefix = "data:image/jpeg;base64,"
					if raw, err := base64.StdEncoding.DecodeString(strings.TrimPrefix(part.ImageURL.URL, prefix)); err == nil {
						if img, err := jpeg.Decode(bytes.NewReader(raw)); err == nil {
							b := img.Bounds()
							seenOverviewMaxDim = max(b.Dx(), b.Dy())
						}
					}
				}
			}
		} else {
			var plain string
			_ = json.Unmarshal(req.Messages[1].Content, &plain)
			seenPayloads = append(seenPayloads, plain)
		}
		var payload struct {
			Nodes []struct {
				Badge int `json:"badge"`
			} `json:"nodes"`
		}
		_ = json.Unmarshal([]byte(seenPayloads[len(seenPayloads)-1]), &payload)
		if len(payload.Nodes) == 2 {
			writeChatStream(w, `{"turns":[
				{"badge":1,"intent":"问候","target_segments":["你好"],"rubies":[]},
				{"badge":2,"intent":"应答","target_segments":["再见"],"rubies":[]}
			]}`)
			return
		}
		writeChatStream(w, `{"turns":[
			{"badge":2,"intent":"修正","target_segments":["再见！"],"rubies":[]}
		]}`)
	}))
	defer server.Close()

	backend := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
	allNodes := []ScriptNodeInput{
		{Index: 1, ID: "n1", Role: "dialogue", SourceText: "こんにちは"},
		{Index: 2, ID: "n2", Role: "dialogue", SourceText: "さようなら"},
	}
	callouts := []NodeTranslationRequest{
		{ID: "n1", BBox: []int{20, 20, 120, 120}},
		{ID: "n2", BBox: []int{200, 20, 120, 120}},
	}
	ctx := context.WithValue(context.Background(), pageImageKey{}, makeBlankVisionTestPNG(1520, 1152))
	ctx = context.WithValue(ctx, stage3CalloutsKey{}, callouts)

	// Full-page pass: nodes == page_script -> omit page_script, attach 768px low-detail overview.
	if _, err := backend.LocalizeScript(ctx, "zh-CN", ScriptLocalizationInput{
		TargetLanguage: "zh-CN",
		PageScript:     allNodes,
		Nodes:          allNodes,
	}); err != nil {
		t.Fatalf("full-page LocalizeScript: %v", err)
	}
	// Subset repair pass: nodes is a subset -> keep page_script for full-page context.
	if _, err := backend.LocalizeScript(ctx, "zh-CN", ScriptLocalizationInput{
		TargetLanguage: "zh-CN",
		PageScript:     allNodes,
		Nodes:          allNodes[1:],
		RepairMode:     true,
	}); err != nil {
		t.Fatalf("repair LocalizeScript: %v", err)
	}

	if len(seenPayloads) != 2 {
		t.Fatalf("expected 2 payloads, got %d", len(seenPayloads))
	}
	if strings.Contains(seenPayloads[0], `"page_script"`) {
		t.Fatalf("full-page Stage-3 payload duplicated page_script alongside identical nodes: %s", seenPayloads[0])
	}
	if !strings.Contains(seenPayloads[1], `"page_script"`) {
		t.Fatalf("subset repair Stage-3 payload omitted page_script context: %s", seenPayloads[1])
	}
	if seenImageDetail != "low" {
		t.Fatalf("expected Stage-3 overview image detail=low, got %q", seenImageDetail)
	}
	if seenOverviewMaxDim != 768 {
		t.Fatalf("expected Stage-3 overview max dim 768 for 1520x1152 page, got %d", seenOverviewMaxDim)
	}
}
