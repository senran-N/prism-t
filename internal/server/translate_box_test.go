package server

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"reflect"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

type probeBackend struct {
	testTranslationBackend
	fail bool
}

func (probeBackend) TranscribeNodes(_ context.Context, requests []narrative.SourceNodeRequest) ([]dom.SourceTranscription, error) {
	yes := true
	return []dom.SourceTranscription{{ID: requests[0].ID, IsText: &yes, LineTexts: []string{"テスト"}, LineOrder: []int{0}}}, nil
}
func (b probeBackend) LocalizeScript(ctx context.Context, lang string, input narrative.ScriptLocalizationInput) ([]narrative.ScriptTurnResult, error) {
	if b.fail {
		return nil, errors.New("provider unavailable after transcription")
	}
	return b.testTranslationBackend.LocalizeScript(ctx, lang, input)
}
func (probeBackend) PlanChapter(context.Context, string, narrative.ChapterPlanInput) (narrative.ChapterPlan, error) {
	return narrative.ChapterPlan{}, errors.New("single box must not plan a chapter")
}

func TestTranslateBoxRequiresVision(t *testing.T) {
	s, cfg, cleanup := newSetupTestServer(t, "test-token")
	defer cleanup()
	cfg.LLMVision = false
	s.compiler = narrative.NewCompilerWithBackend(cfg, probeBackend{})
	req := httptest.NewRequest("POST", "/api/v1/pages/1/translate-box", bytes.NewBufferString(`{"bbox":[0,0,50,50]}`))
	req.Header.Set("X-Prism-Token", cfg.AdminToken)
	w := httptest.NewRecorder()
	s.Handler().ServeHTTP(w, req)
	if w.Code != 422 || !bytes.Contains(w.Body.Bytes(), []byte("vision_required")) {
		t.Fatalf("unexpected response: %d %s", w.Code, w.Body.String())
	}
}

func TestTranslateBoxLeavesPageUnchangedUntilRerender(t *testing.T) {
	for _, tc := range []struct {
		name          string
		prepass, fail bool
	}{{"vision", false, false}, {"transcription", true, false}, {"failure", true, true}} {
		t.Run(tc.name, func(t *testing.T) {
			pixels := makeSmallPNG(100, 100)
			op := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				var req engine.RenderRequest
				if r.URL.Path != "/v1/render" || json.NewDecoder(r.Body).Decode(&req) != nil {
					http.Error(w, "unexpected", 400)
					return
				}
				_ = json.NewEncoder(w).Encode(engine.RenderResponse{DOM: req.DOM, CompositePNGB64: base64.StdEncoding.EncodeToString(pixels)})
			}))
			defer op.Close()
			cfg := config.Default()
			cfg.AdminToken, cfg.EngineURL, cfg.LLMVision, cfg.LLMSourcePrepass, cfg.LLMVisionAudit = "test-box", op.URL, true, tc.prepass, false
			st, err := store.Open(filepath.Join(t.TempDir(), "box.db"))
			if err != nil {
				t.Fatal(err)
			}
			defer st.Close()
			ctx := context.Background()
			work, err := st.EnsureWork(ctx, "box", "ja", "zh-CN", "manga_rtl")
			if err != nil {
				t.Fatal(err)
			}
			page := dom.PageDOM{Width: 100, Height: 100, FormatProfile: "manga_rtl", Nodes: []dom.TextNode{
				{ID: "a", BBox: []int{10, 10, 30, 60}, RecognitionPending: true},
				{ID: "b", BBox: []int{60, 10, 30, 60}, SourceText: "source", TargetText: "existing"},
			}, RecognitionProgress: &dom.RecognitionProgress{ContextHash: "existing-page-ocr"}, TranslationProgress: &dom.TranslationProgress{ContextHash: "existing-page-translation"}}
			id, err := st.SavePage(ctx, work.ID, "chapter", 0, "example.png", "raw", page, pixels, pixels, "translation_pending")
			if err != nil {
				t.Fatal(err)
			}
			client := engine.NewClient(op.URL)
			compiler := narrative.NewCompilerWithBackend(cfg, probeBackend{fail: tc.fail})
			app := New(cfg, st, client, engine.NewOrchestrator(cfg, st, client, compiler), compiler).Handler()
			post := func(route string, payload any) *httptest.ResponseRecorder {
				data, err := json.Marshal(payload)
				if err != nil {
					t.Fatal(err)
				}
				req := httptest.NewRequest("POST", fmt.Sprintf("/api/v1/pages/%d/%s", id, route), bytes.NewReader(data))
				req.Header.Set("X-Prism-Token", cfg.AdminToken)
				w := httptest.NewRecorder()
				app.ServeHTTP(w, req)
				return w
			}
			before, err := st.GetPage(ctx, id)
			if err != nil {
				t.Fatal(err)
			}
			result := post("translate-box", map[string]any{"bbox": page.Nodes[0].BBox, "target_lang": "zh-CN"})
			after, err := st.GetPage(ctx, id)
			if err != nil {
				t.Fatal(err)
			}
			if !reflect.DeepEqual(before, after) {
				t.Fatalf("probe changed page revision %s -> %s (status %d)", before.Revision, after.Revision, result.Code)
			}
			if tc.fail {
				if result.Code == 200 {
					t.Fatal("expected failed probe")
				}
				return
			}
			var box narrative.NodeTranslationResult
			if result.Code != 200 || json.Unmarshal(result.Body.Bytes(), &box) != nil || box.SourceText == "" || box.TargetText == "" || box.IsText == nil || !*box.IsText {
				t.Fatalf("invalid probe: %d %s", result.Code, result.Body.String())
			}
			n := &before.DOM.Nodes[0]
			n.SourceText, n.TargetText, n.TargetSegments, n.RecognitionPending = box.SourceText, box.TargetText, box.TargetSegments, false
			body := map[string]any{"dom": before.DOM, "base_revision": before.Revision, "target_lang": "zh-CN"}
			if saved := post("rerender", body); saved.Code != 200 {
				t.Fatalf("save after probe: %d %s", saved.Code, saved.Body.String())
			}
			saved, err := st.GetPage(ctx, id)
			if err != nil || saved.Revision == before.Revision || saved.DOM.Nodes[0].TargetText != box.TargetText || saved.DOM.Nodes[1].TargetText != "existing" {
				t.Fatal("incorrect saved page", err)
			}
			if stale := post("rerender", body); stale.Code != 409 {
				t.Fatalf("stale save: %d", stale.Code)
			}
		})
	}
}
