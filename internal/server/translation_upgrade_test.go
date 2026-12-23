package server

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

func writeMockLLMSSEResponse(w http.ResponseWriter, chunks ...string) {
	w.Header().Set("Content-Type", "text/event-stream")
	w.WriteHeader(http.StatusOK)
	for _, chunk := range chunks {
		payload, _ := json.Marshal(map[string]any{
			"choices": []map[string]any{
				{"index": 0, "delta": map[string]string{"content": chunk}},
			},
		})
		_, _ = fmt.Fprintf(w, "data: %s\n\n", payload)
	}
	stop := "stop"
	endPayload, _ := json.Marshal(map[string]any{
		"choices": []map[string]any{
			{"index": 0, "delta": map[string]string{}, "finish_reason": &stop},
		},
	})
	_, _ = fmt.Fprintf(w, "data: %s\n\ndata: [DONE]\n\n", endPayload)
}

func newMockOpenAIServer(t *testing.T) *httptest.Server {
	t.Helper()
	return httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var body struct {
			ResponseFormat struct {
				JSONSchema struct {
					Name string `json:"name"`
				} `json:"json_schema"`
			} `json:"response_format"`
			Messages []struct {
				Role    string `json:"role"`
				Content any    `json:"content"`
			} `json:"messages"`
		}
		if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		schemaName := body.ResponseFormat.JSONSchema.Name
		switch schemaName {
		case "prism_t_text_translation":
			var userPayload struct {
				Segments []string `json:"segments"`
			}
			if len(body.Messages) > 1 {
				if s, ok := body.Messages[1].Content.(string); ok {
					_ = json.Unmarshal([]byte(s), &userPayload)
				}
			}
			translated := make([]string, len(userPayload.Segments))
			for i, seg := range userPayload.Segments {
				translated[i] = "译:" + seg
			}
			raw, _ := json.Marshal(map[string]any{"translations": translated})
			// Split into two chunks to exercise SSE delta streaming.
			mid := len(raw) / 2
			writeMockLLMSSEResponse(w, string(raw[:mid]), string(raw[mid:]))
		case "prism_t_translation_alternatives":
			raw, _ := json.Marshal(map[string]any{
				"alternatives": []map[string]string{
					{"text": "走吧！", "tone": "colloquial", "rationale": "casual"},
					{"text": "出发吧！", "tone": "natural", "rationale": "balanced"},
					{"text": "即刻启程！", "tone": "literary", "rationale": "dramatic"},
				},
			})
			writeMockLLMSSEResponse(w, string(raw))
		default:
			// Stage-3 script localization (used by node refine)
			raw, _ := json.Marshal(map[string]any{
				"turns": []map[string]any{
					{"badge": 1, "target_segments": []string{"上吧！"}},
				},
			})
			writeMockLLMSSEResponse(w, string(raw))
		}
	}))
}

func newTestServerForTranslationUpgrade(t *testing.T, llmURL string) (*Server, *store.Store, string) {
	t.Helper()
	dbPath := filepath.Join(t.TempDir(), "test.db")
	st, err := store.Open(dbPath)
	if err != nil {
		t.Fatalf("open store: %v", err)
	}
	t.Cleanup(func() { _ = st.Close() })

	cfg := config.Default()
	cfg.DataDir = t.TempDir()
	cfg.DBPath = dbPath
	cfg.AdminToken = "test-upgrade-token"
	cfg.LLMBaseURL = llmURL
	cfg.LLMModel = "mock-translator"
	cfg.LLMReasoningEffort = ""
	cfg.TranslationCacheSize = 128

	eng := engine.NewClient("http://127.0.0.1:1")
	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, eng, comp)
	srv := New(cfg, st, eng, orch, comp)
	return srv, st, cfg.AdminToken
}

func TestTranslationUpgradeEndpoints(t *testing.T) {
	llmSrv := newMockOpenAIServer(t)
	defer llmSrv.Close()

	srv, st, token := newTestServerForTranslationUpgrade(t, llmSrv.URL)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	doReq := func(method, path string, body []byte, contentType string, auth bool) *http.Response {
		t.Helper()
		var rdr *bytes.Reader
		if body != nil {
			rdr = bytes.NewReader(body)
		} else {
			rdr = bytes.NewReader(nil)
		}
		req, err := http.NewRequest(method, ts.URL+path, rdr)
		if err != nil {
			t.Fatal(err)
		}
		if contentType != "" {
			req.Header.Set("Content-Type", contentType)
		}
		if auth {
			req.Header.Set("X-Prism-Token", token)
		}
		resp, err := http.DefaultClient.Do(req)
		if err != nil {
			t.Fatal(err)
		}
		return resp
	}

	// 1. GET /api/v1/translation/styles (public read-only)
	resp := doReq(http.MethodGet, "/api/v1/translation/styles", nil, "", false)
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("GET /api/v1/translation/styles status=%d", resp.StatusCode)
	}
	var stylesResp struct {
		Styles []narrative.TranslationStylePreset `json:"styles"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&stylesResp); err != nil {
		t.Fatal(err)
	}
	if len(stylesResp.Styles) < 5 {
		t.Fatalf("expected >=5 built-in styles, got %d", len(stylesResp.Styles))
	}

	// 2. POST /api/v1/translate/detect
	respDetect := doReq(http.MethodPost, "/api/v1/translate/detect", []byte(`{"text":"おはようございます！"}`), "application/json", true)
	defer respDetect.Body.Close()
	if respDetect.StatusCode != http.StatusOK {
		t.Fatalf("POST /api/v1/translate/detect status=%d", respDetect.StatusCode)
	}
	var detectResp struct {
		Detected narrative.DetectedLanguage `json:"detected_source_lang"`
	}
	if err := json.NewDecoder(respDetect.Body).Decode(&detectResp); err != nil {
		t.Fatal(err)
	}
	if detectResp.Detected.Code != "ja" {
		t.Fatalf("expected ja, got %+v", detectResp.Detected)
	}

	// 3. Protected endpoint requires token
	respUnauth := doReq(http.MethodPost, "/api/v1/translate/text", []byte(`{"text":"Hello"}`), "application/json", false)
	respUnauth.Body.Close()
	if respUnauth.StatusCode != http.StatusUnauthorized {
		t.Fatalf("expected 401 without token, got %d", respUnauth.StatusCode)
	}

	// 4. POST /api/v1/translate/text (JSON + batch segments + cache)
	textBody := []byte(`{"segments":["First line","Second line"],"target_lang":"zh-CN","style":"concise","context":"Action scene"}`)
	respText := doReq(http.MethodPost, "/api/v1/translate/text", textBody, "application/json", true)
	defer respText.Body.Close()
	if respText.StatusCode != http.StatusOK {
		t.Fatalf("POST /api/v1/translate/text status=%d", respText.StatusCode)
	}
	var textRes narrative.TextTranslationResult
	if err := json.NewDecoder(respText.Body).Decode(&textRes); err != nil {
		t.Fatal(err)
	}
	if len(textRes.AlignedSegments) != 2 || textRes.Style != "concise" || textRes.DetectedSourceLang.Code != "en" || textRes.Cached {
		t.Fatalf("unexpected translate/text response: %+v", textRes)
	}
	// Repeat identical request -> must hit cache
	respText2 := doReq(http.MethodPost, "/api/v1/translate/text", textBody, "application/json", true)
	defer respText2.Body.Close()
	var textRes2 narrative.TextTranslationResult
	if err := json.NewDecoder(respText2.Body).Decode(&textRes2); err != nil {
		t.Fatal(err)
	}
	if !textRes2.Cached {
		t.Fatalf("expected second identical translate/text request to be cached, got %+v", textRes2)
	}

	// 5. POST /api/v1/translate/text?stream=1 (SSE streaming with delta + result)
	respStream := doReq(http.MethodPost, "/api/v1/translate/text?stream=1", []byte(`{"text":"Hello world","target_lang":"zh-CN"}`), "application/json", true)
	defer respStream.Body.Close()
	if respStream.StatusCode != http.StatusOK || !strings.Contains(respStream.Header.Get("Content-Type"), "text/event-stream") {
		t.Fatalf("expected SSE 200, got status=%d ct=%q", respStream.StatusCode, respStream.Header.Get("Content-Type"))
	}
	var sseBuf bytes.Buffer
	_, _ = sseBuf.ReadFrom(respStream.Body)
	if !strings.Contains(sseBuf.String(), "event: delta") || !strings.Contains(sseBuf.String(), "event: result") {
		t.Fatalf("expected event: delta and event: result in SSE stream, got %q", sseBuf.String())
	}

	// 6. POST /api/v1/translate/alternatives
	respAlt := doReq(http.MethodPost, "/api/v1/translate/alternatives", []byte(`{"source_text":"行こう！","target_lang":"zh-CN","style":"colloquial","count":3}`), "application/json", true)
	defer respAlt.Body.Close()
	if respAlt.StatusCode != http.StatusOK {
		t.Fatalf("POST /api/v1/translate/alternatives status=%d", respAlt.StatusCode)
	}
	var altRes narrative.AlternativesResult
	if err := json.NewDecoder(respAlt.Body).Decode(&altRes); err != nil {
		t.Fatal(err)
	}
	if len(altRes.Alternatives) != 3 {
		t.Fatalf("expected 3 alternatives, got %+v", altRes)
	}

	// 7. Create a work & page to test glossary import/export, node refine/alternatives, and bilingual script export
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "Upgrade Test Work", "manga_rtl", "ja", "zh-CN")
	if err != nil {
		t.Fatal(err)
	}

	// Glossary import CSV
	csvPayload := "source_term,target_term,ruby_override,notes\n黒崎,黑崎,,protagonist\n斬魄刀,斩魄刀,,weapon\n"
	respImp := doReq(http.MethodPost, fmt.Sprintf("/api/v1/works/%d/glossary/import?format=csv", work.ID), []byte(csvPayload), "text/csv", true)
	defer respImp.Body.Close()
	if respImp.StatusCode != http.StatusOK {
		t.Fatalf("glossary import CSV status=%d", respImp.StatusCode)
	}

	// Glossary export TSV
	respExp := doReq(http.MethodGet, fmt.Sprintf("/api/v1/works/%d/glossary/export?format=tsv", work.ID), nil, "", false)
	defer respExp.Body.Close()
	if respExp.StatusCode != http.StatusOK {
		t.Fatalf("glossary export TSV status=%d", respExp.StatusCode)
	}
	var tsvBuf bytes.Buffer
	_, _ = tsvBuf.ReadFrom(respExp.Body)
	if !strings.Contains(tsvBuf.String(), "黒崎\t黑崎") {
		t.Fatalf("unexpected TSV glossary export: %q", tsvBuf.String())
	}

	// Glossary import with replace=1
	respRep := doReq(http.MethodPost, fmt.Sprintf("/api/v1/works/%d/glossary/import?format=json&replace=1", work.ID), []byte(`[{"source_term":"新词","target_term":"NewTerm"}]`), "application/json", true)
	respRep.Body.Close()
	if respRep.StatusCode != http.StatusOK {
		t.Fatalf("glossary replace import status=%d", respRep.StatusCode)
	}
	terms, err := st.ListGlossary(ctx, work.ID)
	if err != nil || len(terms) != 1 || terms[0].SourceTerm != "新词" {
		t.Fatalf("expected replaced glossary with 1 term, got %+v err=%v", terms, err)
	}

	// Save a page with nodes
	rawImg := makeSmallPNG(64, 64)
	pageID, err := st.SavePage(
		ctx,
		work.ID,
		"Ch 1",
		0,
		"001.png",
		"hash-001",
		dom.PageDOM{
			SchemaVersion: 1,
			Width:         64,
			Height:        64,
			FormatProfile: "manga_rtl",
			SourceLang:    "ja",
			TargetLang:    "zh-CN",
			Nodes: []dom.TextNode{
				{ID: "n1", ReadingOrder: 0, BubbleKind: "speech", SourceText: "行くぞ！", TargetText: "出发吧！"},
			},
		},
		rawImg,
		rawImg,
		"completed",
	)
	if err != nil {
		t.Fatal(err)
	}

	// POST /api/v1/pages/{id}/nodes/{nodeId}/refine
	respRefine := doReq(http.MethodPost, fmt.Sprintf("/api/v1/pages/%d/nodes/n1/refine", pageID), []byte(`{"instruction":"More intense","style":"colloquial"}`), "application/json", true)
	defer respRefine.Body.Close()
	if respRefine.StatusCode != http.StatusOK {
		t.Fatalf("refine node status=%d", respRefine.StatusCode)
	}
	var refineRes narrative.NodeRefineResult
	if err := json.NewDecoder(respRefine.Body).Decode(&refineRes); err != nil {
		t.Fatal(err)
	}
	if refineRes.NodeID != "n1" || refineRes.TargetText != "上吧！" {
		t.Fatalf("unexpected refine result: %+v", refineRes)
	}

	// POST /api/v1/pages/{id}/nodes/{nodeId}/alternatives
	respNodeAlt := doReq(http.MethodPost, fmt.Sprintf("/api/v1/pages/%d/nodes/n1/alternatives", pageID), []byte(`{"count":3}`), "application/json", true)
	defer respNodeAlt.Body.Close()
	if respNodeAlt.StatusCode != http.StatusOK {
		t.Fatalf("node alternatives status=%d", respNodeAlt.StatusCode)
	}

	// Bilingual script exports (JSON, Markdown, TSV)
	for _, tc := range []struct {
		path string
		want string
	}{
		{fmt.Sprintf("/api/v1/pages/%d/export/script?format=json", pageID), `"source_text":"行くぞ！"`},
		{fmt.Sprintf("/api/v1/pages/%d/export/script?format=markdown", pageID), "| 001.png |"},
		{fmt.Sprintf("/api/v1/works/%d/export/script?format=tsv", work.ID), "001.png\tn1\t0"},
	} {
		r := doReq(http.MethodGet, tc.path, nil, "", false)
		var b bytes.Buffer
		_, _ = b.ReadFrom(r.Body)
		r.Body.Close()
		if r.StatusCode != http.StatusOK || !strings.Contains(b.String(), tc.want) {
			t.Fatalf("export script %s failed: status=%d body=%q", tc.path, r.StatusCode, b.String())
		}
	}

	// 8. PATCH /api/v1/settings with new translation fields + GET /api/v1/health cache metrics
	respPatch := doReq(http.MethodPatch, "/api/v1/settings", []byte(`{"translation_style":"literary","translation_context":"Historical drama","translation_cache_size":256}`), "application/json", true)
	respPatch.Body.Close()
	if respPatch.StatusCode != http.StatusOK {
		t.Fatalf("PATCH /api/v1/settings status=%d", respPatch.StatusCode)
	}

	respHealth := doReq(http.MethodGet, "/api/v1/health", nil, "", false)
	defer respHealth.Body.Close()
	var health map[string]any
	if err := json.NewDecoder(respHealth.Body).Decode(&health); err != nil {
		t.Fatal(err)
	}
	if health["translation_style"] != "literary" {
		t.Fatalf("expected health translation_style=literary, got %v", health["translation_style"])
	}
	if _, ok := health["translation_cache"].(map[string]any); !ok {
		t.Fatalf("expected translation_cache metrics in health, got %v", health["translation_cache"])
	}
}
