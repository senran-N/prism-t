package server

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"image"
	"image/color"
	"image/draw"
	"image/png"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strconv"
	"testing"
	"time"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/source"
	"prism-t/internal/store"
)

func TestBookshelfDeleteRenameAndSourceStreamingTranslate(t *testing.T) {
	for _, analyzeOnly := range []bool{false, true} {
		t.Run(fmt.Sprintf("analyze_only_%v", analyzeOnly), func(t *testing.T) { testShelfSourceImport(t, analyzeOnly) })
	}
}
func testShelfSourceImport(t *testing.T, analyzeOnly bool) {
	samplePNG := makeSmallPNG(80, 100)
	sampleB64 := base64.StdEncoding.EncodeToString(samplePNG)
	roiB64 := base64.StdEncoding.EncodeToString(makeSmallPNG(24, 24))

	second := image.NewNRGBA(image.Rect(0, 0, 80, 100))
	draw.Draw(second, second.Bounds(), image.NewUniform(color.NRGBA{R: 21, G: 35, B: 94, A: 255}), image.Point{}, draw.Src)
	var secondPNG bytes.Buffer
	if err := png.Encode(&secondPNG, second); err != nil {
		t.Fatal(err)
	}
	// The catalog and its page origin use private headers. The public CDN only needs image URLs.
	const libraryKey = "library-fixture-only"
	cdn := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("X-Library-Key") != "" || r.Header.Get("Authorization") != "" {
			t.Error("private library credentials were sent to the public CDN")
		}
		w.Header().Set("Content-Type", "image/png")
		if r.URL.Path == "/p2.png" {
			_, _ = w.Write(secondPNG.Bytes())
			return
		}
		_, _ = w.Write(samplePNG)
	}))
	defer cdn.Close()
	imgSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("X-Library-Key") != libraryKey {
			http.Error(w, "private library", http.StatusUnauthorized)
			return
		}
		switch r.URL.Path {
		case "/manifest.json":
			w.Header().Set("Content-Type", "application/json")
			_ = json.NewEncoder(w).Encode(map[string]any{"title": "Stream Comic", "pages": []string{"/p1.png", cdn.URL + "/p2.png"}})
		case "/p1.png":
			http.Redirect(w, r, cdn.URL+"/p1.png", http.StatusFound)
		default:
			http.NotFound(w, r)
		}
	}))
	defer imgSrv.Close()

	// Stub local Python engine
	engSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		pd := dom.PageDOM{
			Width: 80, Height: 100, FormatProfile: "manga_rtl",
			Nodes: []dom.TextNode{{
				ID: "n1", ReadingOrder: 0, BBox: []int{10, 10, 24, 24},
				SourceText: "テスト", TargetText: "测试",
				Patches: dom.PatchLayers{ROI: []int{10, 10, 24, 24}, CleanZ0PNGB64: roiB64},
			}},
			Metrics: dom.PageMetrics{BitExactUnmaskedRatio: 1.0, TotalNodes: 1},
		}
		switch r.URL.RequestURI() {
		case "/v1/analyze?stage=layout":
			_ = json.NewEncoder(w).Encode(engine.DetectLayoutResponse{DOM: pd, LayoutToken: "tok"})
		case "/v1/analyze?stage=restore", "/v1/analyze":
			_ = json.NewEncoder(w).Encode(engine.AnalyzeResponse{DOM: pd, CleanPreviewPNGB64: sampleB64})
		case "/v1/render":
			_ = json.NewEncoder(w).Encode(engine.RenderResponse{DOM: pd, CompositePNGB64: sampleB64})
		default:
			http.NotFound(w, r)
		}
	}))
	defer engSrv.Close()

	dbPath := filepath.Join(t.TempDir(), "test.db")
	st, err := store.Open(dbPath)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()

	cfg := config.Default()
	cfg.AdminToken = "test-secret-token"
	cfg.EngineURL = engSrv.URL
	cfg.LLMVision = false

	engClient := engine.NewClient(engSrv.URL)
	cfg.LLMBaseURL, cfg.LLMAPIKey = "", ""
	comp := narrative.NewCompiler(cfg)
	if !analyzeOnly {
		comp = narrative.NewCompilerWithBackend(cfg, testTranslationBackend{})
	}
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := New(cfg, st, engClient, orch, comp)
	srv.srcClient = &source.Client{HTTP: imgSrv.Client()}
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()

	authDo := func(method, path string, body any) *http.Response {
		t.Helper()
		var rdr *bytes.Reader
		if body != nil {
			b, _ := json.Marshal(body)
			rdr = bytes.NewReader(b)
		} else {
			rdr = bytes.NewReader(nil)
		}
		req, err := http.NewRequest(method, ts.URL+path, rdr)
		if err != nil {
			t.Fatal(err)
		}
		req.Header.Set("Authorization", "Bearer "+cfg.AdminToken)
		if body != nil {
			req.Header.Set("Content-Type", "application/json")
		}
		resp, err := http.DefaultClient.Do(req)
		if err != nil {
			t.Fatal(err)
		}
		return resp
	}

	// No configured sources means no remote search or provider catalog.
	empty := authDo(http.MethodGet, "/api/v1/sources", nil)
	var response map[string]json.RawMessage
	if err := json.NewDecoder(empty.Body).Decode(&response); err != nil || len(response) != 1 || string(response["sources"]) != "[]" {
		t.Fatalf("unexpected default sources: %v, %v", response, err)
	}
	empty.Body.Close()
	missing := authDo(http.MethodPost, "/api/v1/sources/probe", map[string]any{"action": "search", "query": "title"})
	missing.Body.Close()
	if missing.StatusCode != http.StatusBadRequest {
		t.Fatalf("search without source: %d", missing.StatusCode)
	}

	// 1. Add and list a saved comic source
	resp := authDo(http.MethodPost, "/api/v1/sources", map[string]any{
		"name": "Local Test JSON", "kind": "json_manifest", "base_url": imgSrv.URL + "/manifest.json",
		"headers": map[string]string{"X-Library-Key": libraryKey, "Authorization": "Bearer private-fixture"}, "default_profile": "manga_rtl",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("create source status=%d", resp.StatusCode)
	}
	var createdSrc store.ComicSource
	_ = json.NewDecoder(resp.Body).Decode(&createdSrc)
	_ = resp.Body.Close()
	if len(createdSrc.Headers) != 0 {
		t.Fatal("create response exposes stored library credentials")
	}
	resp = authDo(http.MethodGet, "/api/v1/sources", nil)
	var listed struct {
		Sources []store.ComicSource `json:"sources"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&listed); err != nil {
		t.Fatal(err)
	}
	_ = resp.Body.Close()
	if len(listed.Sources) != 1 || len(listed.Sources[0].Headers) != 0 {
		t.Fatal("source listing must contain public metadata only")
	}

	// 2. Probe source
	resp = authDo(http.MethodPost, "/api/v1/sources/probe", map[string]any{
		"source_id": createdSrc.ID,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("probe source status=%d", resp.StatusCode)
	}
	var probed source.BrowseResult
	_ = json.NewDecoder(resp.Body).Decode(&probed)
	_ = resp.Body.Close()
	if probed.Kind != "pages" || len(probed.Pages) != 2 {
		t.Fatalf("probe unexpected: %+v", probed)
	}
	for _, page := range probed.Pages {
		if page.Headers["X-Library-Key"] != "" || page.Headers["Authorization"] != "" {
			t.Fatal("probe response exposes saved credentials")
		}
	}

	for query, expected := range map[string]int{"stREAM": 2, "no match": 0} {
		resp = authDo(http.MethodPost, "/api/v1/sources/probe", map[string]any{
			"source_id": createdSrc.ID, "action": "search", "query": query,
		})
		var result source.BrowseResult
		err := json.NewDecoder(resp.Body).Decode(&result)
		resp.Body.Close()
		if err != nil || resp.StatusCode != http.StatusOK || len(result.Pages) != expected {
			t.Fatalf("saved source search %q: %+v (%v)", query, result, err)
		}
	}

	// 3. Start streaming download-while-translating job
	resp = authDo(http.MethodPost, "/api/v1/jobs/source-translate", map[string]any{
		"source_kind":   "json_manifest",
		"work_title":    "流式下载测试漫",
		"chapter_title": "第1话",
		"pages":         probed.Pages,
		"source_id":     createdSrc.ID,
		"analyze_only":  analyzeOnly,
	})
	if resp.StatusCode != http.StatusAccepted {
		t.Fatalf("start source job status=%d", resp.StatusCode)
	}
	var jobWrap struct {
		Job JobSnapshot `json:"job"`
	}
	_ = json.NewDecoder(resp.Body).Decode(&jobWrap)
	_ = resp.Body.Close()
	snap := jobWrap.Job

	// Wait for streaming job completion
	deadline := time.Now().Add(8 * time.Second)
	for time.Now().Before(deadline) {
		r2, err := http.Get(ts.URL + "/api/v1/jobs/" + snap.ID)
		if err != nil {
			t.Fatal(err)
		}
		_ = json.NewDecoder(r2.Body).Decode(&jobWrap)
		_ = r2.Body.Close()
		snap = jobWrap.Job
		if snap.Status == "completed" || snap.Status == "failed" {
			break
		}
		time.Sleep(30 * time.Millisecond)
	}
	if snap.Status != "completed" || snap.WorkID == 0 || len(snap.PageIDs) != 2 || snap.DownloadedUnits != 2 {
		t.Fatalf("streaming job did not complete cleanly: %+v", snap)
	}

	// 4. Verify work cover_page_id & rename & single-page delete & whole-work delete
	w, err := st.GetWork(context.Background(), snap.WorkID)
	if err != nil || w.CoverPageID == 0 || w.PageCount != 2 || w.FormatProfile != "manga_rtl" {
		t.Fatalf("work metadata mismatch: %+v err=%v", w, err)
	}
	resp = authDo(http.MethodGet, fmt.Sprintf("/api/v1/pages/%d/thumbnail", w.CoverPageID), nil)
	cover, err := png.DecodeConfig(resp.Body)
	resp.Body.Close()
	if err != nil || resp.StatusCode != http.StatusOK || max(cover.Width, cover.Height) > 384 {
		t.Fatalf("book cover: %+v (%v)", cover, err)
	}
	for i, pageID := range snap.PageIDs {
		rec, err := st.GetPage(context.Background(), pageID)
		if err != nil {
			t.Fatal(err)
		}
		want := samplePNG
		if i == 1 {
			want = secondPNG.Bytes()
		}
		if !bytes.Equal(rec.RawPNG, want) {
			t.Fatalf("page %d was lost, modified, or imported out of order", i+1)
		}
		if analyzeOnly && rec.Summary.Status != "analyzed" || !analyzeOnly && rec.Summary.Status != "translated" {
			t.Fatalf("unexpected page status for analyze_only=%v: %q", analyzeOnly, rec.Summary.Status)
		}
	}
	// A missing saved source must not silently fall back to its unauthenticated URL.
	for _, endpoint := range []string{"/api/v1/sources/probe", "/api/v1/jobs/source-translate"} {
		resp = authDo(http.MethodPost, endpoint, map[string]any{"source_id": createdSrc.ID + 1, "url": imgSrv.URL + "/manifest.json", "analyze_only": true})
		if resp.StatusCode != http.StatusNotFound {
			t.Fatalf("missing saved source at %s produced %d", endpoint, resp.StatusCode)
		}
		resp.Body.Close()
	}

	resp = authDo(http.MethodPatch, "/api/v1/works/"+strconv.FormatInt(snap.WorkID, 10), map[string]any{"title": "已改名漫"})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("rename status=%d", resp.StatusCode)
	}
	_ = resp.Body.Close()

	resp = authDo(http.MethodDelete, "/api/v1/pages/"+strconv.FormatInt(snap.PageIDs[0], 10), nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("delete page status=%d", resp.StatusCode)
	}
	_ = resp.Body.Close()
	w, _ = st.GetWork(context.Background(), snap.WorkID)
	if w.PageCount != 1 || w.Title != "已改名漫" {
		t.Fatalf("after page delete + rename: %+v", w)
	}

	resp = authDo(http.MethodDelete, "/api/v1/works/"+strconv.FormatInt(snap.WorkID, 10), nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("delete work status=%d", resp.StatusCode)
	}
	_ = resp.Body.Close()
	works, _ := st.ListWorks(context.Background())
	if len(works) != 0 {
		t.Fatalf("expected 0 works after delete, got %d", len(works))
	}

	if analyzeOnly {
		pages := []source.PageAsset{probed.Pages[0], {Filename: "missing.png", URL: imgSrv.URL + "/missing.png"}, probed.Pages[1]}
		resp = authDo(http.MethodPost, "/api/v1/jobs/source-translate", map[string]any{"source_id": createdSrc.ID, "work_title": "Partial chapter", "chapter_title": "ch 1", "pages": pages, "analyze_only": true})
		if resp.StatusCode != http.StatusAccepted {
			t.Fatal(resp.StatusCode)
		}
		if err := json.NewDecoder(resp.Body).Decode(&jobWrap); err != nil {
			t.Fatal(err)
		}
		resp.Body.Close()
		jobID := jobWrap.Job.ID
		for deadline := time.Now().Add(8 * time.Second); time.Now().Before(deadline); {
			resp = authDo(http.MethodGet, "/api/v1/jobs/"+jobID, nil)
			if err := json.NewDecoder(resp.Body).Decode(&jobWrap); err != nil {
				t.Fatal(err)
			}
			resp.Body.Close()
			if jobWrap.Job.Status != "running" {
				break
			}
			time.Sleep(20 * time.Millisecond)
		}
		partial := jobWrap.Job
		if partial.Status != "failed" || partial.CompletedUnits != 2 || len(partial.PageIDs) != 2 || len(partial.Units) != 3 || partial.Units[1].Stage != "failed" || partial.Units[1].ErrorCode == "" {
			t.Fatalf("partial chapter must identify the missing page and retain both good pages: %+v", partial)
		}
		last, err := st.GetPage(context.Background(), partial.PageIDs[1])
		if err != nil || !bytes.Equal(last.RawPNG, secondPNG.Bytes()) {
			t.Fatalf("last page of partial chapter lost: %v", err)
		}
	}

	// 5. Delete saved source
	resp = authDo(http.MethodDelete, "/api/v1/sources/"+strconv.FormatInt(createdSrc.ID, 10), nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("delete source status=%d", resp.StatusCode)
	}
	_ = resp.Body.Close()
}
