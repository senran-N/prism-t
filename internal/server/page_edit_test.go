package server

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"testing"
	"time"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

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
