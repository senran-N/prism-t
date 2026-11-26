package narrative

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"image/jpeg"
	"net/http"
	"net/http/httptest"
	"slices"
	"strings"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
)

func TestExchangeSpansEffectButStopsAtPanelBoundary(t *testing.T) {
	p, q := 0, 1
	nodes := []NodeTranslationRequest{
		{ID: "reply", ReadingOrder: 2, PanelIndex: &p, Track: "primary", BubbleSemantics: "speech_oval"},
		{ID: "effect", ReadingOrder: 1, PanelIndex: &p, Track: "primary", BubbleSemantics: "floating_sfx"},
		{ID: "opening", ReadingOrder: 0, PanelIndex: &p, Track: "primary", BubbleSemantics: "shout_spiky"},
		{ID: "other", ReadingOrder: 3, PanelIndex: &q, Track: "primary", BubbleSemantics: "speech_oval"},
	}
	groups := dialogueExchanges(nodes, false)
	if len(groups) != 1 || len(groups[0]) != 2 || groups[0][0].ID != "opening" || groups[0][1].ID != "reply" {
		t.Fatalf("unexpected exchange membership: %v", groups)
	}
}

func TestDialogueRewriteSeesTheWholePageWithLockedSource(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Messages []struct{ Content json.RawMessage }
		}
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil || len(req.Messages) < 2 {
			t.Errorf("bad multimodal request: %v", err)
			return
		}
		var parts []struct {
			Text  string
			Image struct{ URL string } `json:"image_url"`
		}
		if err := json.Unmarshal(req.Messages[1].Content, &parts); err != nil || len(parts) != 2 || !strings.Contains(parts[0].Text, "印刷原文") {
			t.Errorf("missing locked text or image: %v", err)
			return
		}
		data, err := base64.StdEncoding.DecodeString(strings.TrimPrefix(parts[1].Image.URL, "data:image/jpeg;base64,"))
		if err == nil {
			size, decErr := jpeg.DecodeConfig(bytes.NewReader(data))
			if decErr != nil || size.Width != 240 || size.Height != 320 {
				t.Errorf("expected full page, got %+v: %v", size, decErr)
			}
		} else {
			t.Error(err)
		}
		writeChatStream(w, `{"turns":[{"id":"a","meaning_in_context":"greets","target_segments":["你好"],"rubies":[]}]}`)
	}))
	defer server.Close()
	b := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
	ctx := context.WithValue(context.Background(), pageImageKey{}, makeBlankVisionTestPNG(240, 320))
	ctx = context.WithValue(ctx, dialogueExchangesKey{}, [][]dialogueTurn{{{ID: "a", Source: "possible interpretation"}}})
	got, err := b.localizeExchange(ctx, "zh-CN", nil, nil, []NodeTranslationRequest{{ID: "a", SourceText: "印刷原文", SourceTextLocked: true, BBox: []int{10, 10, 20, 20}}})
	if err != nil || len(got) != 1 || got[0].SourceText != "印刷原文" {
		t.Fatalf("rewrite altered the transcription: %v %v", got, err)
	}
}

func TestCompressionKeepsRepeatedPanelLetteringTogether(t *testing.T) {
	panel := 0
	nodes := []dom.TextNode{
		{ID: "a", PanelIndex: &panel, BubbleKind: "floating_sfx", SourceText: "effect", TargetText: "clack", CharBudgetMax: 12},
		{ID: "b", PanelIndex: &panel, BubbleKind: "floating_sfx", SourceText: "effect", TargetText: "clack", CharBudgetMax: 2},
	}
	nodes[1].Layout.FontSize = 10
	nodes[1].Style.SourceFontSizePx = 30
	engine := &interruptedBackend{}
	c := NewCompilerWithBackend(config.Config{}, engine)
	got, err := c.CompressShrunkNodes(context.Background(), nil, 0, "", 0, "en", &dom.PageDOM{Nodes: nodes}, nil)
	if err != nil || len(got) != 0 || len(engine.calls) != 0 {
		t.Fatalf("rewrote one occurrence of a matched sound: %v %v", got, err)
	}
}

func TestSourceResolutionBindsRecoveredPredicateWithoutMutatingTranscription(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		writeChatStream(w, `{"z":"The surprise was the result.","a":"Our score of 3 was surprising too."}`)
	}))
	defer server.Close()
	b := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
	original := []dialogueTurn{{ID: "z", Source: "The surprise was the result."}, {ID: "a", Source: "Our 3 too."}}
	got, err := b.resolveExchange(context.Background(), original, nil, false)
	if err != nil || got[1].Source != "Our score of 3 was surprising too." || original[1].Source != "Our 3 too." {
		t.Fatalf("source expansion overwrote the original or changed owners: %v %v", got, err)
	}
}

func TestCaptionAndSpokenResponseShareContextWithinTheirPanel(t *testing.T) {
	p, q := 0, 1
	page := []NodeTranslationRequest{
		{ID: "intro", Track: "primary", ReadingOrder: 0, PanelIndex: &p, BubbleSemantics: "narration_box"},
		{ID: "observation", Track: "primary", ReadingOrder: 1, PanelIndex: &q, BubbleSemantics: "narration_box"},
		{ID: "reply", Track: "primary", ReadingOrder: 2, PanelIndex: &q, BubbleSemantics: "speech_oval"},
	}
	groups := dialogueExchanges(page, false)
	if len(groups) != 1 || len(groups[0]) != 2 || groups[0][0].ID != "observation" || groups[0][1].ID != "reply" {
		t.Fatalf("panel observation and reaction: %+v", groups)
	}
	page[1].CaptionGroup = "long_prose"
	if groups := dialogueExchanges(page, false); len(groups) != 0 {
		t.Fatalf("split a connected prose caption into a spoken exchange: %+v", groups)
	}
}

func TestOrderedDialogueKeepsSourceWithOriginalSpeaker(t *testing.T) {
	nodes := []NodeTranslationRequest{{ID: "z", SourceText: "one"}, {ID: "a", SourceText: "two"}}
	ctx := context.WithValue(context.Background(), localizeDialogueKey{}, true)
	ctx = context.WithValue(ctx, dialogueExchangesKey{}, [][]dialogueTurn{{{ID: "z", Source: "one"}, {ID: "a", Source: "two"}}})
	for _, reversed := range []bool{false, true} {
		server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			var req struct {
				Format struct {
					Schema struct {
						Name string `json:"name"`
					} `json:"json_schema"`
				} `json:"response_format"`
			}
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil || req.Format.Schema.Name != "dialogue_script" {
				t.Errorf("missing ordered dialogue contract: %v", err)
			}
			lines := []map[string]any{{"id": "z", "target_segments": []string{"甲"}, "rubies": []any{}, "meaning_in_context": "first speaker"},
				{"id": "a", "target_segments": []string{"乙"}, "rubies": []any{}, "meaning_in_context": "second speaker"}}
			if reversed {
				slices.Reverse(lines)
			}
			body, _ := json.Marshal(map[string]any{"turns": lines})
			writeChatStream(w, string(body))
		}))
		b := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
		got, err := b.TranslateNodes(ctx, "zh-CN", nil, nil, nodes)
		server.Close()
		if reversed {
			if err == nil {
				t.Fatal("accepted swapped speaker IDs")
			}
		} else if err != nil || len(got) != 2 || got[0].SourceText != "one" || got[1].TargetText != "乙" {
			t.Fatalf("source or target assigned to wrong speaker: %v %v", got, err)
		}
	}
}
