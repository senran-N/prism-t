package store

import (
	"context"
	"path/filepath"
	"testing"

	"prism-t/internal/dom"
)

func TestNameHistoryTracksFinishedPagesAndEditorialChanges(t *testing.T) {
	ctx := context.Background()
	st, err := Open(filepath.Join(t.TempDir(), "names.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	work, err := st.EnsureWork(ctx, "names", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	page := dom.PageDOM{TargetLang: "zh-CN", Nodes: []dom.TextNode{{ID: "n", Track: "primary", SourceText: "アリ\nスです", TargetText: "我是爱丽丝。"}},
		NameBindings: []dom.NameBinding{{Source: "アリス", Target: "爱丽丝", Nodes: []string{"n"}}}}
	id, err := st.SavePage(ctx, work.ID, "chapter", 2, "test.png", "hash", page, []byte{1}, []byte{2}, "render_pending")
	if err != nil {
		t.Fatal(err)
	}
	check := func(index int, lang string, want int) {
		t.Helper()
		v, err := st.PreviousNameSpellings(ctx, work.ID, "chapter", index, lang)
		if err != nil || len(v) != want {
			t.Fatalf("index %d, language %s: %v %v", index, lang, v, err)
		}
	}
	check(3, "zh-CN", 0)
	if err := st.UpdatePageDOMAndStatus(ctx, id, page, nil, "translated"); err != nil {
		t.Fatal(err)
	}
	check(2, "zh-CN", 0)
	check(3, "zh-CN", 1)
	check(3, "en", 0)
	page.Nodes[0].TargetText = "我是艾莉丝。"
	if err := st.UpdatePageRender(ctx, id, page, []byte{2}, true); err != nil {
		t.Fatal(err)
	}
	check(3, "zh-CN", 0)
}
