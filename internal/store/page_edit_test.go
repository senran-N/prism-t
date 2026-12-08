package store

import (
	"context"
	"errors"
	"path/filepath"
	"testing"

	"prism-t/internal/dom"
)

func TestPageEditCheckpointsStopWhenAnotherWriterSaves(t *testing.T) {
	ctx := context.Background()
	path := filepath.Join(t.TempDir(), "checkpoints.db")
	st, err := Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	work, err := st.EnsureWork(ctx, "book", "ja", "en", "auto")
	if err != nil {
		t.Fatal(err)
	}
	page := dom.PageDOM{Nodes: []dom.TextNode{{ID: "a", TargetText: "before"}}}
	id, err := st.SavePage(ctx, work.ID, "chapter", 0, "a.png", "raw", page, []byte{1}, []byte{2}, "translated")
	if err != nil {
		t.Fatal(err)
	}
	initial, err := st.GetPage(ctx, id)
	if err != nil {
		t.Fatal(err)
	}
	translator := WithPageEdit(ctx, id, initial.Revision)
	if err := st.SaveRecognitionProgress(translator, work.ID, "chapter", 0, &dom.RecognitionProgress{ContextHash: "ocr"}); err != nil {
		t.Fatal(err)
	}
	if err := st.SaveTranslationProgress(translator, work.ID, "chapter", 0, &dom.TranslationProgress{ContextHash: "text"}); err != nil {
		t.Fatal(err)
	}
	partial, err := st.GetPage(translator, id)
	if err != nil || partial.Revision == initial.Revision || partial.DOM.RecognitionProgress == nil || partial.DOM.TranslationProgress == nil {
		t.Fatalf("missing checkpoint: revision=%s err=%v", partial.Revision, err)
	}

	other, err := Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer other.Close()
	page.Nodes[0].TargetText = "other editor"
	if err := other.UpdatePageRender(WithPageEdit(ctx, id, partial.Revision), id, page, []byte{3}, false); err != nil {
		t.Fatal(err)
	}
	if err := st.SaveTranslationProgress(translator, work.ID, "chapter", 0, &dom.TranslationProgress{ContextHash: "stale"}); !errors.Is(err, ErrPageConflict) {
		t.Fatalf("stale checkpoint: %v", err)
	}
	if err := st.UpdatePageDOMAndStatus(translator, id, partial.DOM, []byte{}, "render_pending"); !errors.Is(err, ErrPageConflict) {
		t.Fatalf("stale page: %v", err)
	}
	if _, err := st.GetPage(translator, id); !errors.Is(err, ErrPageConflict) {
		t.Fatalf("acknowledged another author's revision: %v", err)
	}
	saved, err := st.GetPage(ctx, id)
	if err != nil || saved.DOM.TranslationProgress != nil || saved.DOM.Nodes[0].TargetText != "other editor" || len(saved.CompositePNG) != 1 || saved.CompositePNG[0] != 3 {
		t.Fatalf("lost edit after checkpoint: %v", err)
	}
}
