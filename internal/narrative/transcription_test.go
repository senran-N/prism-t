package narrative

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"image"
	"image/color"
	"image/png"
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

func TestMangaColumnOrderRequiresOneBandOfSeparateVerticalColumns(t *testing.T) {
	// The indexed crops are left, right, middle. Their padding overlaps,
	// but none of the three text centers is inside the next column.
	node := NodeTranslationRequest{BubbleSemantics: "speech_oval", SourceLines: [][]int{
		{11, 88, 37, 152}, {71, 91, 31, 99}, {42, 91, 33, 68},
	}}
	if got := mangaColumnOrder("manga_rtl", node); !slices.Equal(got, []int{1, 2, 0}) {
		t.Fatalf("right-to-left source indices = %v", got)
	}
	if mangaColumnOrder("comic_ltr", node) != nil {
		t.Fatal("overrode the visual order outside a right-to-left page")
	}
	for _, boxes := range [][][]int{
		{{10, 0, 28, 70}, {15, 0, 28, 65}},  // same column or duplicated crop
		{{10, 0, 10, 60}, {30, 55, 12, 60}}, // staggered blocks
		{{10, 0, 60, 10}, {10, 20, 60, 10}}, // horizontal lines
		{{10, 0, 20}, {20, 0, 0, 80}},
	} {
		node.SourceLines = boxes
		if got := mangaColumnOrder("manga_rtl", node); got != nil {
			t.Fatalf("ambiguous boxes %v forced to %v", boxes, got)
		}
	}
}

func TestNestedSourceLinesDistinguishSharedInkFromColumnPadding(t *testing.T) {
	if !hasNestedSourceLines([][]int{{20, 10, 17, 83}, {22, 35, 5, 10}}) ||
		hasNestedSourceLines([][]int{{20, 10, 17, 83}, {6, 10, 17, 55}}) ||
		hasNestedSourceLines([][]int{{12, 8, 70, 150}, {12, 8, 70, 150}}) {
		t.Fatal("nested detector fragment and padded adjacent columns must be distinguished")
	}
}

func TestShortReplyReviewUsesOnlyAnExchangeInTheSamePanel(t *testing.T) {
	id := 0
	before := NodeTranslationRequest{ID: "offer", PanelIndex: &id, Track: "primary", BubbleSemantics: "speech_oval",
		SourceText: "preceding utterance", DraftTranslation: "draft offer", BBox: []int{65, 10, 9, 30}}
	reply := before
	reply.ID, reply.SourceText, reply.BBox = "answer", "ok", []int{35, 17, 10, 8}
	reply.SourceLines = [][]int{reply.BBox}
	fx := before
	fx.ID, fx.BubbleSemantics = "sound", "floating_sfx"
	after := before
	after.ID, after.SourceText, after.BBox = "follow", "following explanation", []int{10, 12, 12, 25}
	nodes := []NodeTranslationRequest{before, fx, reply, after}
	got := shortRepliesInContext(nodes)
	if len(got) != 1 || got[0].ID != reply.ID || got[0].DraftTranslation != "" || !got[0].SourceTextLocked {
		t.Fatalf("unexpected candidate: %+v", got)
	}
	scene := got[0].ReplyContext
	if scene.Before != before.SourceText || scene.After != after.SourceText || !slices.Equal(scene.Scene, []int{10, 10, 64, 30}) {
		t.Fatalf("wrong context: %+v", scene)
	}
	other := 1
	for _, panel := range []*int{&other, nil} {
		nodes[3].PanelIndex = panel
		if len(shortRepliesInContext(nodes)) != 0 {
			t.Fatal("borrowed context across a panel boundary or missing panel metadata")
		}
	}
}

func TestIsolatedOutlinePreservesOwnedOriginalInkAndOmitsNeighborArt(t *testing.T) {
	source := image.NewGray(image.Rect(0, 0, 12, 12))
	source.SetGray(4, 5, color.Gray{Y: 40})
	source.SetGray(6, 7, color.Gray{Y: 71})
	mask := image.NewGray(image.Rect(0, 0, 5, 5))
	mask.SetGray(1, 1, color.Gray{Y: 255})
	mask.SetGray(3, 3, color.Gray{Y: 255})
	var buf bytes.Buffer
	if err := png.Encode(&buf, mask); err != nil {
		t.Fatal(err)
	}
	req := SourceNodeRequest{outlineInk: base64.StdEncoding.EncodeToString(buf.Bytes()), outlineROI: []int{3, 4, 5, 5}}
	encoded, err := isolatedOutlinePNG(source, req, nil)
	if err != nil {
		t.Fatal(err)
	}
	crop, err := png.Decode(base64.NewDecoder(base64.StdEncoding, strings.NewReader(encoded)))
	if err != nil {
		t.Fatal(err)
	}
	if crop.Bounds() != image.Rect(0, 0, 3, 3) ||
		color.GrayModel.Convert(crop.At(0, 0)).(color.Gray).Y != 40 ||
		color.GrayModel.Convert(crop.At(2, 2)).(color.Gray).Y != 71 ||
		color.GrayModel.Convert(crop.At(1, 1)).(color.Gray).Y != 255 {
		t.Fatal("isolated crop changed owned ink or included unrelated nearby pixels")
	}
	tile, err := isolatedOutlinePNG(source, req, []int{5, 6, 2, 2})
	if err != nil {
		t.Fatal(err)
	}
	fragment, err := png.Decode(base64.NewDecoder(base64.StdEncoding, strings.NewReader(tile)))
	if err != nil || fragment.Bounds() != image.Rect(0, 0, 1, 1) ||
		color.GrayModel.Convert(fragment.At(0, 0)).(color.Gray).Y != 71 {
		t.Fatalf("fragment did not keep its native source pixel: %v", err)
	}
}

func TestMeasuredOutlineTranscriptionJoinsFragmentsInPhysicalOrder(t *testing.T) {
	mask := image.NewGray(image.Rect(0, 0, 10, 12))
	mask.SetGray(4, 1, color.Gray{Y: 255})
	mask.SetGray(4, 8, color.Gray{Y: 255})
	var pixels bytes.Buffer
	if err := png.Encode(&pixels, mask); err != nil {
		t.Fatal(err)
	}
	req := SourceNodeRequest{
		ID: "sound", BBox: []int{0, 0, 10, 12},
		SourceLines: [][]int{{3, 0, 3, 3}, {3, 7, 3, 3}},
		outlineInk:  base64.StdEncoding.EncodeToString(pixels.Bytes()), outlineROI: []int{0, 0, 10, 12},
	}
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var input struct {
			Messages []struct{ Content json.RawMessage }
		}
		if err := json.NewDecoder(r.Body).Decode(&input); err != nil {
			t.Error(err)
			return
		}
		if !bytes.Contains(input.Messages[1].Content, []byte("Measured fragment 0 for sound")) ||
			!bytes.Contains(input.Messages[1].Content, []byte("Measured fragment 1 for sound")) {
			t.Error("source reader did not receive the indexed measured fragments")
		}
		writeChatStream(w, `{"sources":{"sound":{"id":"sound","is_text":true,"line_texts":["ピ","タ・・"],"line_order":[1,0],"reason":""}}}`)
	}))
	defer server.Close()
	ctx := context.WithValue(context.Background(), pageImageKey{}, makeBlankVisionTestPNG(10, 12))
	compiler := &Compiler{backend: &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}}
	results, err := compiler.readIndependentSource(ctx, []SourceNodeRequest{req})
	if err != nil || len(results) != 1 || transcribedSource(results[0]) != "ピタ・・" {
		t.Fatalf("physical order was lost: %+v, %v", results, err)
	}
}

func TestOutlinedEvidenceExpandsBothNarrativeAndSourceOnlyCrops(t *testing.T) {
	n := dom.TextNode{ID: "n", BBox: []int{10, 20, 55, 180}, SourceText: "雨が", BubbleKind: "floating_sfx",
		SourceLines: [][]int{{13, 23, 45, 176}}, SourceReviewLines: [][]int{{13, 23, 45, 210}}}
	neighbor := dom.TextNode{ID: "punct", BBox: []int{17, 235, 33, 48}, SourceText: "!!!", SourceExclamationCount: 3}
	req := buildNodeTranslationRequests([]dom.TextNode{n, neighbor}, nil, nil, false, false)
	if len(req) != 2 || !req[0].ReviewOutlinedContinuation || req[0].NeighborExclamationCount != 3 || !slices.Equal(req[0].BBox, []int{10, 20, 55, 213}) {
		t.Fatalf("unexpected narrative geometry: %+v", req)
	}
	source := sourceNodeRequests(req)[0]
	if !slices.Equal(source.SourceLines[0], []int{13, 23, 45, 210}) || source.SourceQuadrilaterals[0][0][1] != 233 || source.NeighborExclamationCount != 3 {
		t.Fatalf("unexpected source-only geometry: %+v", source)
	}
	if !slices.Equal(n.BBox, []int{10, 20, 55, 180}) || n.SourceLines[0][3] != 176 {
		t.Fatalf("the original detector geometry changed: %+v", n)
	}
}

func TestSingleGlyphReviewUsesOnlyOriginalGeometry(t *testing.T) {
	node := dom.TextNode{ID: "a", BubbleKind: "speech_oval", BBox: []int{4, 6, 30, 40},
		SourceLines: [][]int{{8, 9, 12, 16}}, SourceReadings: []dom.SourceReading{{Text: "星"}}}
	no := false
	for _, tc := range []struct {
		name   string
		edit   func(*dom.TextNode)
		isText *bool
		want   int
	}{
		{"single reading on layout DOM", func(*dom.TextNode) {}, nil, 1},
		{"two readings", func(n *dom.TextNode) { n.SourceReadings = append(n.SourceReadings, dom.SourceReading{Text: "星"}) }, nil, 0},
		{"long reading", func(n *dom.TextNode) { n.SourceReadings = []dom.SourceReading{{Text: "星空"}} }, nil, 0},
		{"truncated", func(n *dom.TextNode) { n.SourceReadings = []dom.SourceReading{{Text: "星", Truncated: true}} }, nil, 0},
		{"already rejected", func(*dom.TextNode) {}, &no, 0},
	} {
		t.Run(tc.name, func(t *testing.T) {
			n := node
			tc.edit(&n)
			got := artworkSourceCandidates([]dom.TextNode{n}, map[string]NodeTranslationResult{"a": {IsText: tc.isText, SourceText: "an earlier guess"}})
			if len(got) != tc.want || (len(got) > 0 && (len(got[0].SourceReadings) != 0 || !slices.Equal(got[0].BBox, n.BBox))) {
				t.Fatalf("unexpected isolated crop: %+v", got)
			}
		})
	}
}

func TestUncorroboratedDraftsUseOriginalCropsWithoutForwardingTheGuess(t *testing.T) {
	source := "まだ何も始まっていない"
	reads := []dom.SourceReading{{LineIndex: 0, Text: "猫"}, {LineIndex: 0, Text: ""}}
	requests := []NodeTranslationRequest{
		{ID: "speech", SourceReadings: []dom.SourceReading{{Text: source}}},
		{ID: "copy", BBox: []int{10, 10, 20, 30}, SourceReadings: reads},
		{ID: "art", SourceReadings: reads},
		{ID: "short_caption", BubbleSemantics: "narration_box", SourceReadings: reads},
		{ID: "short_effect", BubbleSemantics: "floating_sfx", SourceLines: [][]int{{15, 10, 20, 30}}, SourceReadings: reads},
		{ID: "confirmed_effect", BubbleSemantics: "floating_sfx", SourceLines: [][]int{{15, 10, 20, 30}}, SourceReadings: []dom.SourceReading{{Text: "猫"}, {Text: "猫"}}},
		{ID: "known_art", SourceReadings: reads},
	}
	uncertainty := dom.UncertaintySpec{Reasons: []string{"low_confidence_candidate"}}
	nodes := []dom.TextNode{{ID: "art", Uncertainty: uncertainty}, {ID: "known_art", Uncertainty: uncertainty}}
	no := false
	drafts := map[string]NodeTranslationResult{
		"speech":           {SourceText: source},
		"copy":             {SourceText: source + "。"},
		"art":              {SourceText: "わあ"},
		"short_caption":    {SourceText: "だから"},
		"short_effect":     {SourceText: "猫"},
		"confirmed_effect": {SourceText: "猫"},
		"known_art":        {IsText: &no},
	}
	check := uncorroboratedSourceRequests(nodes, requests, drafts)
	if len(check) != 4 || check[0].ID != "copy" || check[1].ID != "art" || check[2].ID != "short_caption" ||
		check[3].ID != "short_effect" || len(check[3].SourceReadings) != 0 ||
		len(check[0].SourceReadings) != 0 || len(check[1].SourceReadings) != 0 || len(check[0].BBox) != 4 {
		t.Fatalf("unexpected independent source checks: %+v", check)
	}
}

func TestUncorroboratedDraftIsRemovedOnlyAfterANegativeSourceCheck(t *testing.T) {
	no := false
	yes := true
	calls := 0
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		calls++
		writeChatStream(w, `{"sources":{
			"art":{"id":"art","is_text":false,"line_texts":[""],"line_order":[0],"reason":"Only eyes and a face."},
			"effect":{"id":"effect","is_text":true,"line_texts":["sound"],"line_order":[0],"reason":""}
		}}`)
	}))
	defer server.Close()
	style := dom.UncertaintySpec{Reasons: []string{"low_confidence_candidate"}}
	nodes := []dom.TextNode{{ID: "art", Uncertainty: style}, {ID: "effect", Uncertainty: style}}
	requests := []NodeTranslationRequest{{ID: "art", BBox: []int{1, 1, 10, 10}}, {ID: "effect", BBox: []int{15, 15, 10, 10}}}
	drafts := map[string]NodeTranslationResult{
		"art":    {ID: "art", SourceText: "invented", TargetText: "误译", IsText: &yes},
		"effect": {ID: "effect", SourceText: "sound", TargetText: "拟声", IsText: &yes},
	}
	ctx := context.WithValue(context.Background(), pageImageKey{}, makeBlankVisionTestPNG(40, 40))
	backend := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
	c := &Compiler{backend: backend}
	if err := c.rejectUncorroboratedVisualDrafts(ctx, nodes, requests, drafts); err != nil {
		t.Fatal(err)
	}
	if calls != 1 || drafts["art"].IsText == nil || *drafts["art"].IsText != no || drafts["art"].TargetText != "" ||
		drafts["art"].Reason == "" || drafts["effect"].TargetText != "拟声" {
		t.Fatalf("incorrect source reconciliation: %+v", drafts)
	}
}

func TestSourceOnlyHTTPContractCannotSeeTranslationDraft(t *testing.T) {
	requests := []NodeTranslationRequest{{ID: "n", SourceText: "old guess", DraftTranslation: "target answer", Speaker: "persona", BBox: []int{0, 0, 4, 4}, SourceLines: [][]int{{0, 0, 2, 4}, {2, 0, 2, 4}}, SourceReadings: []dom.SourceReading{{LineIndex: 0, Recognizer: "independent", Text: "observation"}}}}
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var request struct {
			Messages []struct {
				Content json.RawMessage `json:"content"`
			} `json:"messages"`
			ResponseFormat map[string]any `json:"response_format"`
		}
		if err := json.NewDecoder(r.Body).Decode(&request); err != nil {
			t.Error(err)
			return
		}
		if bytes.Contains(request.Messages[1].Content, []byte("old guess")) || bytes.Contains(request.Messages[1].Content, []byte("target answer")) || bytes.Contains(request.Messages[1].Content, []byte("persona")) {
			t.Error("source reader received target/source draft or persona")
		}
		if !bytes.Contains(request.Messages[1].Content, []byte("observation")) || !bytes.Contains(request.Messages[1].Content, []byte("data:image/png;base64,")) {
			t.Error("source reader lost independent observations/native pixels")
		}
		var content []struct {
			Text string `json:"text"`
		}
		if err := json.Unmarshal(request.Messages[1].Content, &content); err != nil {
			t.Fatal(err)
		}
		_, metadata, ok := strings.Cut(content[len(content)-2].Text, "Tiles: ")
		var tiles []sourceAtlasTile
		if !ok || json.Unmarshal([]byte(metadata), &tiles) != nil || len(tiles) != 2 ||
			tiles[0].LineIndex != 0 || tiles[0].SourceRect != [4]int{0, 0, 2, 4} ||
			tiles[1].LineIndex != 1 || tiles[1].SourceRect != [4]int{2, 0, 2, 4} {
			t.Error("source reader lost owned line identities or coordinates")
		}
		root := request.ResponseFormat["json_schema"].(map[string]any)["schema"].(map[string]any)
		fields := root["properties"].(map[string]any)["sources"].(map[string]any)["properties"].(map[string]any)["n"].(map[string]any)["properties"].(map[string]any)
		lines := fields["line_texts"].(map[string]any)
		if lines["minItems"] != float64(2) || lines["maxItems"] != float64(2) || fields["target_text"] != nil {
			t.Error("source schema does not enforce independent per-line transcription")
		}
		writeChatStream(w, `{"sources":{"n":{"id":"n","is_text":true,"line_texts":["second","first"],"line_order":[1,0],"reason":""}}}`)
	}))
	defer server.Close()
	var raw bytes.Buffer
	png.Encode(&raw, image.NewNRGBA(image.Rect(0, 0, 4, 4)))
	backend := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
	ctx := context.WithValue(context.Background(), pageImageKey{}, raw.Bytes())
	results, err := backend.TranscribeNodes(ctx, sourceNodeRequests(requests))
	if err != nil || len(results) != 1 || transcribedSource(results[0]) != "first\nsecond" || results[0].LineTexts[0] != "second" {
		t.Fatalf("source response lost: %+v / %v", results, err)
	}
}

func TestSourceContractRejectsIdentityLossAndMissingLines(t *testing.T) {
	for _, raw := range []string{`{"n":{"id":"n"},"n":{"id":"n"}}`, `{"n":{"id":"other"}}`, `[{"id":"n"}]`} {
		var results keyedSources
		if json.Unmarshal([]byte(raw), &results) == nil {
			t.Fatalf("ambiguous source identity accepted: %s", raw)
		}
	}
	yes, no := true, false
	request := SourceNodeRequest{ID: "n", SourceLines: [][]int{{0, 0, 1, 1}, {1, 0, 1, 1}}}
	for _, result := range []dom.SourceTranscription{
		{ID: "n", IsText: &yes, LineTexts: []string{"only one line"}},
		{ID: "n", IsText: &yes, LineTexts: []string{"", ""}},
		{ID: "n", IsText: &no, LineTexts: []string{"writing", ""}, Reason: "art"},
		{ID: "n", LineTexts: []string{"first", "second"}},
		{ID: "n", IsText: &yes, LineTexts: []string{"first", "second"}, LineOrder: []int{0, 0}},
		{ID: "n", IsText: &yes, LineTexts: []string{"first", "second"}, LineOrder: []int{0, 2}},
		{ID: "n", IsText: &yes, LineTexts: []string{"first", "second"}, LineOrder: []int{0}},
	} {
		if sourceResultIssue(request, result) == "" {
			t.Fatalf("invalid transcription accepted: %+v", result)
		}
	}
}

func TestLockedSourceCannotBeRewrittenToEvadeFidelity(t *testing.T) {
	yes := true
	request := NodeTranslationRequest{ID: "n", SourceText: "7\nsource", SourceTextLocked: true}
	bad := NodeTranslationResult{ID: "n", IsText: &yes, SourceText: "source", TargetText: "译文", TargetSegments: []string{"译文"}}
	backend := &fidelityBackend{results: [][]NodeTranslationResult{{bad}, {{ID: "n", IsText: &yes, SourceText: request.SourceText, TargetText: "7译文", TargetSegments: []string{"7", "译文"}}}}}
	result, err := (&Compiler{cfg: config.Config{LLMVision: true}, backend: backend}).translateComplete(context.Background(), "zh-CN", nil, nil, []NodeTranslationRequest{request})
	if err != nil || len(result) != 1 || len(backend.calls) != 2 || backend.calls[1][0].SourceText != request.SourceText || !strings.Contains(backend.calls[1][0].Correction, "locked") {
		t.Fatalf("rewritten source escaped repair: %+v / %v", backend.calls, err)
	}
	no := false
	if issue := translationFidelityIssue(request, NodeTranslationResult{IsText: &no, Reason: "actual illustration without writing"}, true); issue != "" {
		t.Fatal("source hallucinations cannot be rejected as artwork")
	}
}

type sourceCheckpointBackend struct {
	interruptedBackend
	sourceCalls  [][]SourceNodeRequest
	failSourceOn int
}

func (b *sourceCheckpointBackend) TranscribeNodes(_ context.Context, requests []SourceNodeRequest) ([]dom.SourceTranscription, error) {
	b.sourceCalls = append(b.sourceCalls, requests)
	if b.failSourceOn == len(b.sourceCalls) {
		return nil, errors.New("source upstream interrupted")
	}
	return fixtureSources(requests, map[string]string{"a": "first", "b": "second"}), nil
}

func TestSourceSQLiteCheckpointResumesWithoutReadingTargets(t *testing.T) {
	ctx := context.Background()
	st, err := store.Open(filepath.Join(t.TempDir(), "source.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	work, err := st.EnsureWork(ctx, "Source", "en", "zh-CN", "comic_ltr")
	if err != nil {
		t.Fatal(err)
	}
	page := dom.PageDOM{Nodes: []dom.TextNode{{ID: "a", RecognitionPending: true}, {ID: "b", RecognitionPending: true}}}
	id, err := st.SavePage(ctx, work.ID, "1", 0, "fixture.png", "hash", page, []byte("raw"), []byte("preview"), "analyzed")
	if err != nil {
		t.Fatal(err)
	}
	cfg := config.Config{LLMVision: true, LLMSourcePrepass: true, LLMBatchSize: 1, LLMModel: "model"}
	backend := &sourceCheckpointBackend{failSourceOn: 2}
	if NewCompilerWithBackend(cfg, backend).CompilePageTranslations(ctx, st, work.ID, "1", 0, "zh-CN", &page, []byte("raw")) == nil {
		t.Fatal("source interruption was hidden")
	}
	saved, err := st.GetPage(ctx, id)
	if err != nil {
		t.Fatal(err)
	}
	if saved.Summary.Status != "analyzed" || saved.DOM.RecognitionProgress == nil || len(saved.DOM.RecognitionProgress.Results) != 1 || saved.DOM.TranslationProgress != nil {
		t.Fatal("partial recognition lost or masquerading as translated")
	}
	resumed := &sourceCheckpointBackend{}
	if err := NewCompilerWithBackend(cfg, resumed).CompilePageTranslations(ctx, st, work.ID, "1", 0, "zh-CN", &saved.DOM, []byte("raw")); err != nil {
		t.Fatal(err)
	}
	if len(resumed.sourceCalls) != 1 || resumed.sourceCalls[0][0].ID != "b" || len(saved.DOM.RecognitionProgress.Results) != 2 || saved.DOM.Nodes[0].SourceText != "first" {
		t.Fatalf("source resume lost provenance: %+v", resumed.sourceCalls)
	}
	for _, calls := range resumed.calls {
		for _, request := range calls {
			if !request.SourceTextLocked {
				t.Fatal("translation/audit received unlocked source")
			}
		}
	}
	independent := &sourceCheckpointBackend{}
	requests := []NodeTranslationRequest{{ID: "a", SourceText: "new target-influenced guess"}, {ID: "b"}}
	if err := NewCompilerWithBackend(cfg, independent).transcribePage(ctx, st, work.ID, "1", 0, &saved.DOM, []byte("raw"), requests); err != nil {
		t.Fatal(err)
	}
	if len(independent.sourceCalls) != 0 || requests[0].SourceText != "first" {
		t.Fatal("translation draft changed source checkpoint identity")
	}
	cfg.LLMModel = "changed-model"
	changed := &sourceCheckpointBackend{}
	if err := NewCompilerWithBackend(cfg, changed).transcribePage(ctx, st, work.ID, "1", 0, &saved.DOM, []byte("raw"), requests); err != nil {
		t.Fatal(err)
	}
	if len(changed.sourceCalls) != 2 || requests[0].SourceText != "first" {
		t.Fatal("changed source model reused stale readings")
	}
}
