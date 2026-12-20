package narrative

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"slices"
	"strings"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

type splitPerceptionBackend struct {
	mockScriptBackend
	sizes []int
}

func (b *splitPerceptionBackend) PerceivePage(_ context.Context, _ string, batch []NodeTranslationRequest) (PagePerception, error) {
	b.sizes = append(b.sizes, len(batch))
	if len(batch) > 2 {
		return PagePerception{}, errTranslationBatchLimit
	}
	var p PagePerception
	for _, n := range batch {
		p.Nodes = append(p.Nodes, PerceivedNode{ID: n.ID, IsText: true, Role: "dialogue", SourceText: n.ID})
		p.ReadingOrder = append(p.ReadingOrder, n.ID)
	}
	slices.Reverse(p.ReadingOrder)
	if batch[0].ID == "c" {
		p.ReadingOrder = []string{"b", "b"}
	}
	return p, nil
}

func TestPerceptionKeepsValidLocalOrderAfterSplit(t *testing.T) {
	for _, limit := range []int{2, 4} {
		backend := &splitPerceptionBackend{}
		c := NewCompilerWithBackend(config.Config{LLMVision: true, LLMBatchSize: limit}, backend)
		page := dom.PageDOM{}
		for i, id := range []string{"a", "art", "b", "c", "d", "e", "f"} {
			page.Nodes = append(page.Nodes, dom.TextNode{ID: id, ReadingOrder: i, KeepOriginal: id == "art"})
		}
		if err := c.PerceivePageDOM(context.Background(), nil, 0, "", 0, &page, []byte("mock")); err != nil {
			t.Fatal(err)
		}
		for i, id := range []string{"b", "art", "a", "c", "d", "f", "e"} {
			if page.Nodes[i].ID != id || page.Nodes[i].ReadingOrder != i {
				t.Fatalf("limit %d, position %d: got %s, want %s", limit, i, page.Nodes[i].ID, id)
			}
		}
		if limit == 4 && !slices.Equal(backend.sizes, []int{4, 2, 2, 2}) {
			t.Fatalf("repeated oversized request: %v", backend.sizes)
		}
	}
}

func TestLocalizationSeparatesRepairsAndSharesAcceptedContext(t *testing.T) {
	backend := &responseBackend{responses: [][]ScriptTurnResult{
		{{ID: "a", TargetSegments: []string{"在车站等。"}}, {ID: "b", TargetSegments: []string{"还有多久？"}}},
		{{ID: "c", TargetSegments: []string{"马上到。"}}, {ID: "d", TargetSegments: []string{"还有几分钟。"}}},
		{{ID: "a", TargetSegments: []string{"在12号站等。"}}, {ID: "d", TargetSegments: []string{"还有15分钟。"}}},
	}}
	requests := []NodeTranslationRequest{{ID: "a", SourceText: "Station 12"}, {ID: "b", SourceText: "How long?"}, {ID: "c", SourceText: "Almost there."}, {ID: "d", SourceText: "15 minutes."}}
	nodes := buildScriptNodeInputs(requests, nil)
	c := NewCompilerWithBackend(config.Config{LLMBatchSize: 2}, backend)
	got, err := c.localizeScriptComplete(context.Background(), backend, "zh-CN", ScriptLocalizationInput{PageScript: nodes}, requests, nodes, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 4 || len(backend.inputs) != 3 {
		t.Fatalf("results: %v; calls: %d", got, len(backend.inputs))
	}
	second, repair := backend.inputs[1], backend.inputs[2]
	if second.RepairMode || second.PageScript[0].DraftTranslation != "" || second.PageScript[1].DraftTranslation != "还有多久？" {
		t.Fatal("primary batch received a bad draft or lost a valid one")
	}
	if !repair.RepairMode || repair.Nodes[0].Index != 1 || repair.Nodes[1].Index != 4 || repair.PageScript[2].DraftTranslation != "马上到。" {
		t.Fatal("repair lost page context or original badges")
	}
	if nodes[1].DraftTranslation != "" {
		t.Fatal("input script mutated")
	}
}

func TestResumeRechecksPageAndPreservesSibling(t *testing.T) {
	requests := []NodeTranslationRequest{{ID: "a", SourceText: "Wait"}, {ID: "b", SourceText: "Here"}}
	nodes := buildScriptNodeInputs(requests, nil)
	cp := &translationCheckpoint{progress: &dom.TranslationProgress{Results: map[string]json.RawMessage{}}, save: func() error { return nil }}
	for i, line := range []string{"（等等", "在这里"} {
		r := localizedTurn(requests[i], ScriptTurnResult{TargetSegments: []string{line}}, "zh-CN")
		raw, err := json.Marshal(r)
		if err != nil {
			t.Fatal(err)
		}
		cp.progress.Results[r.ID] = raw
	}
	b := &responseBackend{responses: [][]ScriptTurnResult{{{ID: "a", TargetSegments: []string{"（等等）"}}}}}
	got, err := (&Compiler{}).localizeScriptComplete(context.Background(), b, "zh-CN", ScriptLocalizationInput{PageScript: nodes}, requests, nodes, cp)
	if err != nil || b.calls != 1 || !b.inputs[0].RepairMode || got["a"].TargetText != "（等等）" || got["b"].TargetText != "在这里" {
		t.Fatalf("resume: %v %v", got, err)
	}
}

func TestSourceAndPerceptionCheckpointsCoexist(t *testing.T) {
	for _, prepass := range []bool{false, true} {
		cfg := config.Config{LLMVision: true, LLMSourcePrepass: prepass, LLMSourceLineBatchSize: 2}
		backend := &megaNodeBackend{}
		c := NewCompilerWithBackend(cfg, backend)
		var progress *dom.RecognitionProgress
		for _, lang := range []string{"zh-CN", "zh-CN", "zh-TW"} {
			page := dom.PageDOM{RecognitionProgress: progress, Nodes: []dom.TextNode{
				{ID: "dense", BBox: []int{0, 0, 8, 8}, SourceLines: [][]int{{0, 0, 2, 8}, {2, 0, 2, 8}, {4, 0, 2, 8}}},
				{ID: "other", BBox: []int{8, 0, 2, 8}},
			}}
			ctx := WithPageCompileOptions(context.Background(), PageCompileOptions{TargetLang: lang})
			if err := c.PerceivePageDOM(ctx, nil, 1, "", 0, &page, []byte("mock")); err != nil {
				t.Fatal(err)
			}
			data, err := json.Marshal(page.RecognitionProgress)
			if err != nil {
				t.Fatal(err)
			}
			progress = nil
			if err := json.Unmarshal(data, &progress); err != nil {
				t.Fatal(err)
			}
		}
		if len(backend.orderedIDs) != 1 || len(backend.perceiveCalls) != 2 || len(progress.Results) != 2 {
			t.Fatalf("prepass=%t, orders=%v, perceptions=%d, results=%d", prepass, backend.orderedIDs, len(backend.perceiveCalls), len(progress.Results))
		}
	}
}

func TestPageWideBadgesAcrossBatchesAndAudit(t *testing.T) {
	raw := makeBlankVisionTestPNG(360, 320)
	page := dom.PageDOM{Nodes: []dom.TextNode{{ID: "private_a", ReadingOrder: 0, BBox: []int{30, 50, 60, 100}, SourceText: "First"}, {ID: "private_b", ReadingOrder: 1, BBox: []int{210, 80, 90, 120}, SourceText: "Second"}}}
	expected, err := pageOverview(withPageImage(context.Background(), raw), buildNodeTranslationRequests(page.Nodes, nil, nil, true, false))()
	if err != nil {
		t.Fatal(err)
	}
	calls := 0
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Messages []struct{ Content json.RawMessage }
		}
		var parts []struct {
			Text  string
			Image struct{ URL string } `json:"image_url"`
		}
		var input struct {
			Nodes      []struct{ Badge int }
			PageScript []struct{ Badge int } `json:"page_script"`
		}
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Error(err)
			return
		}
		if !strings.Contains(string(req.Messages[0].Content), "繁體中文") {
			t.Error("wrong locale")
		}
		if err := json.Unmarshal(req.Messages[1].Content, &parts); err != nil || len(parts) != 3 {
			t.Errorf("missing overview: %v", err)
			return
		}
		if err := json.Unmarshal([]byte(parts[0].Text), &input); err != nil {
			t.Error(err)
			return
		}
		badge := calls%2 + 1
		calls++
		if parts[2].Image.URL != expected || strings.Contains(parts[0].Text, "private_") || len(input.Nodes) != 1 || input.Nodes[0].Badge != badge || len(input.PageScript) != 2 || input.PageScript[1].Badge != 2 {
			t.Errorf("wrong overview or badge for call %d", calls)
		}
		writeChatStream(w, fmt.Sprintf(`{"turns":[{"badge":%d,"target_segments":["%s"]}]}`, badge, []string{"先說。", "後說。"}[badge-1]))
	}))
	defer server.Close()
	backend := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
	c := NewCompilerWithBackend(config.Config{LLMVision: true, LLMVisionAudit: true, LLMBatchSize: 1}, backend)
	ctx := WithPageCompileOptions(context.Background(), PageCompileOptions{AlreadyPerceived: true, SkipChapterPlan: true})
	if err := c.CompilePageTranslations(ctx, nil, 0, "", 0, "zh-TW", &page, raw); err != nil {
		t.Fatal(err)
	}
	if calls != 4 || page.Nodes[1].TargetText != "後說。" {
		t.Fatalf("got %d calls, %s", calls, page.Nodes[1].TargetText)
	}
}

func TestWritingSystemAndRubySchema(t *testing.T) {
	for _, lang := range []string{"zh-Hant", "zh-TW", "zh-HK", "zh-MO"} {
		if chineseWritingSystem(lang) != "繁體中文" {
			t.Errorf("%s should be traditional", lang)
		}
	}
	for _, lang := range []string{"zh-CN", "zh-Hans", "zh-SG"} {
		if chineseWritingSystem(lang) != "简体中文" {
			t.Errorf("%s should be simplified", lang)
		}
	}
	for _, rubies := range []bool{true, false} {
		schema, err := json.Marshal(localizationFormat([]int{2, 4}, rubies))
		if err != nil {
			t.Fatal(err)
		}
		if strings.Contains(string(schema), `"intent"`) || strings.Contains(string(schema), `"rubies"`) != rubies {
			t.Fatalf("unexpected generated fields: %s", schema)
		}
	}
}

func TestCompoundGlossaryNamesClaimOnlyTheirOwnMentions(t *testing.T) {
	nodes := []dom.TextNode{
		{ID: "full", SourceText: "星の\n王子様"},
		{ID: "both", SourceText: "星の王子様と王子様"},
		{ID: "latin", SourceText: "Annette and Ａｎｎ"},
		{ID: "longer", SourceText: "Annette"},
	}
	glossary := []store.GlossaryTerm{
		{SourceTerm: "王子様", TargetTerm: "殿下"},
		{SourceTerm: "星の王子様", TargetTerm: "小王子"},
		{SourceTerm: "Ann", TargetTerm: "安"},
	}
	got := deriveGroundedPageNameBindings(nodes, glossary, nil)
	if len(got) != 3 {
		t.Fatalf("missing names: %+v", got)
	}
	for _, name := range got {
		var want []string
		switch name.Source {
		case "星の王子様":
			want = []string{"full", "both"}
		case "王子様":
			want = []string{"both"}
		case "Ann":
			want = []string{"latin"}
		}
		if !slices.Equal(name.Nodes, want) {
			t.Errorf("%s: got %v, want %v", name.Source, name.Nodes, want)
		}
	}
}
