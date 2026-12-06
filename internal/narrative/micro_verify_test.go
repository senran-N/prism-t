package narrative

import (
	"bytes"
	"context"
	"encoding/json"
	"image"
	"image/color"
	"image/png"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

func makeBlankVisionTestPNG(w, h int) []byte {
	img := image.NewRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			img.Set(x, y, color.RGBA{R: 240, G: 240, B: 240, A: 255})
		}
	}
	var buf bytes.Buffer
	_ = png.Encode(&buf, img)
	return buf.Bytes()
}

func TestSparseSourceInkIsVerifiedEvenWhenTheFirstModelRejectedIt(t *testing.T) {
	no := false
	domNodes := []dom.TextNode{{ID: "effect", Uncertainty: dom.UncertaintySpec{Reasons: []string{"sparse_text_evidence"}}}, {ID: "art"}}
	requests := []NodeTranslationRequest{{ID: "effect"}, {ID: "art"}}
	drafts := map[string]NodeTranslationResult{"effect": {IsText: &no}, "art": {IsText: &no}}
	verify, _ := collectSuspiciousMicroVerifyRequests(domNodes, requests, drafts)
	if len(verify) != 1 || verify[0].ID != "effect" || verify[0].DraftIsText == nil || *verify[0].DraftIsText {
		t.Fatalf("visual verification lost the sparse candidate or admitted unrelated art: %+v", verify)
	}
}

func TestStackedCaptionWithOnlyOneShortTargetRowGetsReviewed(t *testing.T) {
	requests := []NodeTranslationRequest{
		{ID: "card", BubbleSemantics: "narration_box", SourceLines: [][]int{{10, 10, 40, 10}, {10, 24, 25, 8}}},
		{ID: "vertical", Track: "primary", BubbleSemantics: "narration_box", SourceLines: [][]int{{15, 10, 10, 40}, {2, 10, 8, 25}}},
	}
	draft := NodeTranslationResult{SourceText: "レオン\n整備士", TargetText: "莱昂", TargetSegments: []string{"莱昂"}}
	drafts := map[string]NodeTranslationResult{"card": draft, "vertical": draft}
	check, _ := collectSuspiciousMicroVerifyRequests(nil, requests, drafts)
	if len(check) != 2 || check[0].ID != "card" || !strings.Contains(check[0].Correction, "STACKED CAPTION") ||
		check[1].ID != "vertical" || !strings.Contains(check[1].Correction, "SCENE ROLE") {
		t.Fatalf("stacked card needs all printed fields preserved: %+v", check)
	}
	withoutCard, _ := collectSuspiciousMicroVerifyRequests(nil, requests[1:], drafts)
	if len(withoutCard) != 0 {
		t.Fatalf("a vertical caption by itself did not supply scene role evidence: %+v", withoutCard)
	}
}

func TestTargetedMicroVerificationRejectsFalsePositiveAndFixesBrackets(t *testing.T) {
	var stageSchemas []string
	var stage3RepairBadges []int
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			ReasoningEffort string `json:"reasoning_effort"`
			Format          struct {
				Schema struct{ Name string } `json:"json_schema"`
			} `json:"response_format"`
			Messages []struct {
				Content json.RawMessage `json:"content"`
			} `json:"messages"`
		}
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Errorf("decode LLM request: %v", err)
			return
		}
		if req.ReasoningEffort != "none" {
			t.Errorf("expected configured reasoning_effort=none, got %q", req.ReasoningEffort)
		}
		name := req.Format.Schema.Name
		stageSchemas = append(stageSchemas, name)
		switch name {
		case "comic_page_perception":
			writeChatStream(w, `{"nodes":[
				{"id":"node_good","is_text":true,"role":"dialogue","source_text":"こんにちは","speaker":"角色A","scene_cue":"打招呼","reason":""},
				{"id":"node_fp","is_text":false,"role":"non_text","source_text":"","speaker":"","scene_cue":"","reason":"Uniform collar fold, no writing"},
				{"id":"node_unbal","is_text":true,"role":"thought","source_text":"（これはまずい）","speaker":"角色A","scene_cue":"心中暗惊","reason":""}
			],"reading_order":["node_good","node_fp","node_unbal"]}`)
		case "comic_chapter_director_plan":
			writeChatStream(w, `{"characters":[],"relations":[],"glossary":[],"chapter_summary":"角色打招呼并暗觉不妙。"}`)
		case "comic_page_script_localization":
			var textBody string
			var parts []struct {
				Type string `json:"type"`
				Text string `json:"text"`
			}
			if json.Unmarshal(req.Messages[1].Content, &parts) == nil && len(parts) > 0 {
				textBody = parts[0].Text
			} else {
				_ = json.Unmarshal(req.Messages[1].Content, &textBody)
			}
			var payload struct {
				Nodes []struct {
					Badge int `json:"badge"`
				} `json:"nodes"`
			}
			_ = json.Unmarshal([]byte(textBody), &payload)
			if len(payload.Nodes) == 2 {
				writeChatStream(w, `{"turns":[
					{"badge":1,"intent":"友好问候","target_segments":["你好！"],"rubies":[]},
					{"badge":2,"intent":"内心暗惊","target_segments":["（这可不妙"],"rubies":[]}
				]}`)
				return
			}
			for _, n := range payload.Nodes {
				stage3RepairBadges = append(stage3RepairBadges, n.Badge)
			}
			writeChatStream(w, `{"turns":[
				{"badge":2,"intent":"补全闭合括号","target_segments":["（这可不妙）"],"rubies":[]}
			]}`)
		default:
			t.Errorf("unexpected schema %q", name)
		}
	}))
	defer server.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "micro_verify.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "MicroVerify", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}

	page := dom.PageDOM{
		Nodes: []dom.TextNode{
			{
				ID:                   "node_good",
				ReadingOrder:         0,
				BubbleKind:           "speech_oval",
				BBox:                 []int{20, 20, 140, 120},
				SourceLines:          [][]int{{40, 30, 30, 90}},
				SourceQuadrilaterals: [][][]float64{{{40, 30}, {70, 30}, {70, 120}, {40, 120}}},
				RecognitionPending:   true,
				CharBudgetMax:        12,
			},
			{
				ID:                   "node_fp",
				ReadingOrder:         1,
				BubbleKind:           "floating_sfx",
				BBox:                 []int{220, 100, 28, 36},
				SourceLines:          [][]int{{222, 102, 24, 32}},
				SourceQuadrilaterals: [][][]float64{{{222, 102}, {246, 102}, {246, 134}, {222, 134}}},
				SourceReadings:       []dom.SourceReading{{LineIndex: 0, Recognizer: "a", Text: "希"}, {LineIndex: 0, Recognizer: "b", Text: ""}},
				RecognitionPending:   true,
				CharBudgetMax:        4,
			},
			{
				ID:                 "node_unbal",
				ReadingOrder:       2,
				BubbleKind:         "speech_oval",
				BBox:               []int{20, 180, 150, 100},
				SourceLines:        [][]int{{30, 190, 30, 80}},
				RecognitionPending: true,
				CharBudgetMax:      12,
			},
		},
	}

	cfg := config.Config{
		DataDir:            t.TempDir(),
		LLMBaseURL:         server.URL,
		LLMModel:           "mock-vision",
		LLMReasoningEffort: "none",
		LLMVision:          true,
		LLMVisionAudit:     false,
		LLMBatchSize:       32,
		TargetLang:         "zh-CN",
	}
	if err := NewCompiler(cfg).CompilePageTranslations(ctx, st, work.ID, "1", 0, "zh-CN", &page, makeBlankVisionTestPNG(400, 400)); err != nil {
		t.Fatalf("CompilePageTranslations: %v", err)
	}

	if len(stage3RepairBadges) != 1 || stage3RepairBadges[0] != 2 {
		t.Fatalf("expected single-node bracket repair on badge 2 (node_unbal), got %v (schemas=%v)", stage3RepairBadges, stageSchemas)
	}
	if len(page.RejectedRegions) != 1 || page.RejectedRegions[0].ID != "node_fp" {
		t.Fatalf("expected node_fp rejected in Stage 1, got %+v", page.RejectedRegions)
	}
	if len(page.Nodes) != 2 || page.Nodes[0].ID != "node_good" || page.Nodes[1].ID != "node_unbal" {
		t.Fatalf("unexpected surviving nodes: %+v", page.Nodes)
	}
	if page.Nodes[1].TargetText != "（这可不妙）" {
		t.Fatalf("expected unbalanced punctuation fixed to （这可不妙）, got %q", page.Nodes[1].TargetText)
	}
}

func TestTargetedMicroVerificationSkippedOnCleanPageAndCrossNodeSplit(t *testing.T) {
	var scriptCalls int
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Format struct {
				Schema struct{ Name string } `json:"json_schema"`
			} `json:"response_format"`
		}
		_ = json.NewDecoder(r.Body).Decode(&req)
		switch req.Format.Schema.Name {
		case "comic_page_perception":
			writeChatStream(w, `{"nodes":[
				{"id":"sfx_ok","is_text":true,"role":"sfx","source_text":"バッ","speaker":"","scene_cue":"迅速闪动","reason":""},
				{"id":"split_open","is_text":true,"role":"thought","source_text":"（まさか","speaker":"主角","scene_cue":"","reason":""},
				{"id":"split_close","is_text":true,"role":"thought","source_text":"本当なのか）","speaker":"主角","scene_cue":"","reason":""}
			],"reading_order":["sfx_ok","split_open","split_close"]}`)
		case "comic_chapter_director_plan":
			writeChatStream(w, `{"characters":[],"relations":[],"glossary":[],"chapter_summary":"主角心生怀疑。"}`)
		case "comic_page_script_localization":
			scriptCalls++
			writeChatStream(w, `{"turns":[
				{"badge":1,"intent":"疾风闪动声","target_segments":["刷！"],"rubies":[]},
				{"badge":2,"intent":"内心怀疑起句","target_segments":["（难道说"],"rubies":[]},
				{"badge":3,"intent":"内心怀疑结句","target_segments":["是真的吗）"],"rubies":[]}
			]}`)
		}
	}))
	defer server.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "clean_skip.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "CleanSkip", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}

	page := dom.PageDOM{
		Nodes: []dom.TextNode{
			{
				ID:                 "sfx_ok",
				ReadingOrder:       0,
				BubbleKind:         "floating_sfx",
				BBox:               []int{10, 10, 30, 30},
				RecognitionPending: true,
				SourceReadings:     []dom.SourceReading{{LineIndex: 0, Recognizer: "a", Text: "バッ"}, {LineIndex: 0, Recognizer: "b", Text: "バッ"}},
				CharBudgetMax:      6,
			},
			{
				ID:                 "split_open",
				ReadingOrder:       1,
				BubbleKind:         "speech_oval",
				BBox:               []int{60, 10, 100, 100},
				RecognitionPending: true,
				CharBudgetMax:      10,
			},
			{
				ID:                 "split_close",
				ReadingOrder:       2,
				BubbleKind:         "speech_oval",
				BBox:               []int{180, 10, 100, 100},
				RecognitionPending: true,
				CharBudgetMax:      10,
			},
		},
	}
	cfg := config.Config{
		DataDir:            t.TempDir(),
		LLMBaseURL:         server.URL,
		LLMModel:           "mock-vision",
		LLMReasoningEffort: "none",
		LLMVision:          true,
		LLMBatchSize:       32,
		TargetLang:         "zh-CN",
	}
	if err := NewCompiler(cfg).CompilePageTranslations(ctx, st, work.ID, "1", 0, "zh-CN", &page, makeBlankVisionTestPNG(320, 200)); err != nil {
		t.Fatalf("CompilePageTranslations: %v", err)
	}
	if scriptCalls != 1 {
		t.Fatalf("expected exactly 1 Stage-3 script call on balanced cross-node split, got %d", scriptCalls)
	}
}

func TestShortNarrationWithDisagreeingRecognizersGetsContextReview(t *testing.T) {
	request := NodeTranslationRequest{
		ID: "short", Track: "primary", BubbleSemantics: "narration_box",
		SourceReadings: []dom.SourceReading{{LineIndex: 0, Text: "が"}, {LineIndex: 0, Text: "7"}},
	}
	result := map[string]NodeTranslationResult{"short": {ID: "short", SourceText: "が", TargetText: "咚"}}
	selected, _ := collectSuspiciousMicroVerifyRequests(nil, []NodeTranslationRequest{request}, result)
	if len(selected) != 1 || !strings.Contains(selected[0].Correction, "SHORT NARRATION") {
		t.Fatalf("short primary narration with conflicting observations was not reviewed: %+v", selected)
	}
	request.BubbleSemantics = "speech_oval"
	selected, _ = collectSuspiciousMicroVerifyRequests(nil, []NodeTranslationRequest{request}, result)
	if len(selected) != 0 {
		t.Fatalf("short speech was selected for narration review: %+v", selected)
	}
}

func TestTargetedMicroVerificationTriggersWhenCrossNodeSplitDropsClosingBracket(t *testing.T) {
	var scriptCallBadges [][]int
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
			writeChatStream(w, `{"nodes":[
				{"id":"split_open","is_text":true,"role":"thought","source_text":"（まさか","speaker":"主角","scene_cue":"","reason":""},
				{"id":"split_close","is_text":true,"role":"thought","source_text":"本当なのか）","speaker":"主角","scene_cue":"","reason":""}
			],"reading_order":["split_open","split_close"]}`)
		case "comic_chapter_director_plan":
			writeChatStream(w, `{"characters":[],"relations":[],"glossary":[],"chapter_summary":""}`)
		case "comic_page_script_localization":
			var textBody string
			var parts []struct {
				Text string `json:"text"`
			}
			if json.Unmarshal(req.Messages[1].Content, &parts) == nil && len(parts) > 0 {
				textBody = parts[0].Text
			} else {
				_ = json.Unmarshal(req.Messages[1].Content, &textBody)
			}
			var payload struct {
				Nodes []struct {
					Badge int `json:"badge"`
				} `json:"nodes"`
			}
			_ = json.Unmarshal([]byte(textBody), &payload)
			var badges []int
			for _, n := range payload.Nodes {
				badges = append(badges, n.Badge)
			}
			scriptCallBadges = append(scriptCallBadges, badges)
			if len(scriptCallBadges) == 1 {
				writeChatStream(w, `{"turns":[
					{"badge":1,"intent":"起句","target_segments":["（难道"],"rubies":[]},
					{"badge":2,"intent":"漏了闭括号","target_segments":["是真的吗"],"rubies":[]}
				]}`)
				return
			}
			writeChatStream(w, `{"turns":[
				{"badge":1,"intent":"修正括号配对","target_segments":["（难道）"],"rubies":[]}
			]}`)
		}
	}))
	defer server.Close()

	st, err := store.Open(filepath.Join(t.TempDir(), "dropped_split.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "DroppedSplit", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}

	page := dom.PageDOM{
		Nodes: []dom.TextNode{
			{ID: "split_open", ReadingOrder: 0, BubbleKind: "speech_oval", BBox: []int{20, 10, 100, 100}, RecognitionPending: true, CharBudgetMax: 10},
			{ID: "split_close", ReadingOrder: 1, BubbleKind: "speech_oval", BBox: []int{140, 10, 100, 100}, RecognitionPending: true, CharBudgetMax: 10},
		},
	}
	cfg := config.Config{
		DataDir:            t.TempDir(),
		LLMBaseURL:         server.URL,
		LLMModel:           "mock-vision",
		LLMReasoningEffort: "none",
		LLMVision:          true,
		LLMBatchSize:       32,
		TargetLang:         "zh-CN",
	}
	if err := NewCompiler(cfg).CompilePageTranslations(ctx, st, work.ID, "1", 0, "zh-CN", &page, makeBlankVisionTestPNG(260, 140)); err != nil {
		t.Fatalf("CompilePageTranslations: %v", err)
	}
	if len(scriptCallBadges) != 2 || len(scriptCallBadges[1]) != 1 || scriptCallBadges[1][0] != 1 {
		t.Fatalf("expected single-node bracket repair on unmatched badge 1 (split_open), got calls=%v", scriptCallBadges)
	}
}
