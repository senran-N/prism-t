package server

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"image"
	"image/png"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"reflect"
	"sync/atomic"
	"testing"
	"time"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

func TestPreviewIsReadOnlyAndMatchesSavedRender(t *testing.T) {
	raw := makeSmallPNG(32, 32)
	img := image.NewNRGBA(image.Rect(0, 0, 32, 32))
	img.Pix[3] = 255
	var buf bytes.Buffer
	if err := png.Encode(&buf, img); err != nil {
		t.Fatal(err)
	}
	ink := buf.Bytes()
	var renders atomic.Int32
	op := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req engine.RenderRequest
		if r.URL.Path != "/v1/render" || json.NewDecoder(r.Body).Decode(&req) != nil || len(req.DOM.Nodes) != 1 {
			http.Error(w, "unexpected operator", 400)
			return
		}
		n := &req.DOM.Nodes[0]
		if !n.Style.ManualInk || !n.Style.ManualOutline || !reflect.DeepEqual(n.Style.FgColorRGBA, []int{17, 140, 221, 128}) || !reflect.DeepEqual(n.Style.OutlineColorRGBA, []int{8, 9, 10, 64}) {
			http.Error(w, "lost manual colors", 400)
			return
		}
		if n.TargetText != "draft" || n.Style.SizeOverride != 51 || n.Style.Tracking == nil || *n.Style.Tracking != 0.15 || n.Style.Leading != 1.6 {
			http.Error(w, "missing draft", 400)
			return
		}
		renders.Add(1)
		n.Layout.FontSize = 13
		_ = json.NewEncoder(w).Encode(engine.RenderResponse{DOM: req.DOM, CompositePNGB64: base64.StdEncoding.EncodeToString(ink)})
	}))
	defer op.Close()
	cfg := config.Default()
	cfg.AdminToken = "preview-test"
	cfg.EngineURL = op.URL
	st, err := store.Open(filepath.Join(t.TempDir(), "preview.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "preview", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	page := dom.PageDOM{Width: 32, Height: 32, Nodes: []dom.TextNode{{ID: "n1", TargetText: "saved", BBox: []int{0, 0, 32, 32}}}}
	id, err := st.SavePage(ctx, work.ID, "chapter", 0, "page.png", "raw", page, raw, raw, "reviewed")
	if err != nil {
		t.Fatal(err)
	}
	client := engine.NewClient(op.URL)
	comp := narrative.NewCompiler(cfg)
	app := New(cfg, st, client, engine.NewOrchestrator(cfg, st, client, comp), comp).Handler()
	before, err := st.GetPage(ctx, id)
	if err != nil {
		t.Fatal(err)
	}
	spacing := 0.15
	page.Nodes[0].TargetText = "draft"
	page.Nodes[0].Style = dom.StyleSpec{SizeOverride: 51, Tracking: &spacing, Leading: 1.6, ManualStyle: true, ManualInk: true, ManualOutline: true, FgColorRGBA: []int{17, 140, 221, 128}, OutlineColorRGBA: []int{8, 9, 10, 64}}
	call := func(route, rev string, review bool) *httptest.ResponseRecorder {
		data, _ := json.Marshal(pageEditRequest{DOM: page, BaseRevision: rev, MarkReviewed: review})
		req := httptest.NewRequest("POST", fmt.Sprintf("/api/v1/pages/%d/%s", id, route), bytes.NewReader(data))
		req.Header.Set("X-Prism-Token", cfg.AdminToken)
		w := httptest.NewRecorder()
		app.ServeHTTP(w, req)
		return w
	}
	if w := call("preview", "", false); w.Code != 428 {
		t.Fatal(w.Code)
	}
	if w := call("preview", before.Revision, true); w.Code != 400 {
		t.Fatal(w.Code)
	}
	if w := call("preview", "stale", false); w.Code != 409 {
		t.Fatal(w.Code)
	}
	preview := call("preview", before.Revision, false)
	if preview.Code != 200 || preview.Header().Get("Content-Type") != "image/png" || preview.Header().Get("X-Prism-Font-Sizes") != "[13]" || !bytes.Equal(preview.Body.Bytes(), ink) {
		t.Fatalf("bad preview %d %s", preview.Code, preview.Header())
	}
	after, err := st.GetPage(ctx, id)
	if err != nil || !reflect.DeepEqual(before, after) || renders.Load() != 1 {
		t.Fatalf("preview must not save or analyze: %v", err)
	}
	if w := call("rerender", before.Revision, false); w.Code != 200 {
		t.Fatal(w.Code, w.Body.String())
	}
	saved, err := st.GetPage(ctx, id)
	if err != nil || saved.Revision == before.Revision || saved.DOM.Nodes[0].Layout.FontSize != 13 || !bytes.Equal(saved.CompositePNG, preview.Body.Bytes()) {
		t.Fatal("preview did not match commit", err)
	}
	if w := call("preview", before.Revision, false); w.Code != 409 || renders.Load() != 2 {
		t.Fatal("stale preview reached renderer")
	}
}

func TestPageEditsRejectStaleSnapshots(t *testing.T) {
	pixels := makeSmallPNG(32, 32)
	rendering, release := make(chan struct{}), make(chan struct{})
	op := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var request engine.RenderRequest
		if r.URL.Path != "/v1/render" || json.NewDecoder(r.Body).Decode(&request) != nil {
			http.Error(w, "unexpected request", 400)
			return
		}
		if request.DOM.Nodes[0].TargetText == "slow" {
			close(rendering)
			<-release
		}
		_ = json.NewEncoder(w).Encode(engine.RenderResponse{DOM: request.DOM, CompositePNGB64: base64.StdEncoding.EncodeToString(pixels)})
	}))
	defer op.Close()
	defer close(release)
	cfg := config.Default()
	cfg.AdminToken, cfg.EngineURL = "page-edit-test-token", op.URL
	st, err := store.Open(filepath.Join(t.TempDir(), "edits.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "collaboration", "ja", "en", "auto")
	if err != nil {
		t.Fatal(err)
	}
	page := dom.PageDOM{Width: 32, Height: 32, Nodes: []dom.TextNode{
		{ID: "first", TargetText: "first"}, {ID: "second", TargetText: "second"},
	}}
	id, err := st.SavePage(ctx, work.ID, "chapter", 0, "page.png", "raw", page, pixels, pixels, "translated")
	if err != nil {
		t.Fatal(err)
	}
	client := engine.NewClient(cfg.EngineURL)
	compiler := narrative.NewCompilerWithBackend(cfg, testTranslationBackend{})
	app := New(cfg, st, client, engine.NewOrchestrator(cfg, st, client, compiler), compiler).Handler()
	type response struct {
		DOM            dom.PageDOM
		Revision, Code string
		status         int
	}
	call := func(method, endpoint string, payload any) response {
		data, _ := json.Marshal(payload)
		req := httptest.NewRequest(method, fmt.Sprintf("/api/v1/pages/%d/%s", id, endpoint), bytes.NewReader(data))
		req.Header.Set("X-Prism-Token", cfg.AdminToken)
		w := httptest.NewRecorder()
		app.ServeHTTP(w, req)
		result := response{status: w.Code}
		if err := json.Unmarshal(w.Body.Bytes(), &result); err != nil {
			t.Errorf("decode %s: %v", endpoint, err)
		}
		return result
	}
	save := func(doc response) response {
		return call("POST", "rerender", map[string]any{"dom": doc.DOM, "base_revision": doc.Revision})
	}
	left, right := call("GET", "dom", nil), call("GET", "dom", nil)
	if left.status != 200 || right.status != 200 || len(left.DOM.Nodes) != 2 || len(right.DOM.Nodes) != 2 {
		t.Fatal("could not load page")
	}
	left.DOM.Nodes[0].TargetText = "slow"
	result := make(chan response, 1)
	go func() { result <- save(left) }()
	select {
	case <-rendering:
	case <-time.After(3 * time.Second):
		t.Fatal("first render never started")
	}
	right.DOM.Nodes[1].TargetText = "winner"
	winner := save(right)
	if winner.status != 200 {
		t.Fatalf("second save got %d %s", winner.status, winner.Code)
	}
	release <- struct{}{}
	loser := <-result
	if loser.status != 409 || loser.Code != "page_conflict" {
		t.Fatalf("overlapping save got %d %s, want 409 page_conflict", loser.status, loser.Code)
	}
	current := call("GET", "dom", nil)
	if winner.Revision == left.Revision || winner.Revision != current.Revision || current.DOM.Nodes[0].TargetText != "first" || current.DOM.Nodes[1].TargetText != "winner" {
		t.Fatalf("incorrect persisted winner: %+v", current)
	}
	for _, route := range []string{"rerender", "review", "translate"} {
		stale := call("POST", route, map[string]any{"dom": right.DOM, "base_revision": right.Revision})
		if stale.status != 409 || stale.Code != "page_conflict" {
			t.Errorf("stale %s got %d %s", route, stale.status, stale.Code)
		}
	}
	missing := call("POST", "rerender", map[string]any{"dom": current.DOM})
	if missing.status != 428 || missing.Code != "page_revision_required" {
		t.Errorf("unversioned replacement got %d %s", missing.status, missing.Code)
	}
	current.DOM.Nodes[0].TargetText = "retry"
	retry := save(current)
	if retry.status != 200 || retry.Revision == current.Revision || retry.DOM.Nodes[0].TargetText != "retry" || retry.DOM.Nodes[1].TargetText != "winner" {
		t.Fatalf("retry lost an edit: %+v", retry)
	}
}
