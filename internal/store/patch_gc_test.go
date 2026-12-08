package store

import (
	"context"
	"encoding/base64"
	"fmt"
	"path/filepath"
	"testing"

	"prism-t/internal/dom"
)

func TestPatchGCConcurrentImport(t *testing.T) {
	ctx := context.Background()
	path := filepath.Join(t.TempDir(), "library.db")
	library, err := Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer library.Close()
	importer, err := Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer importer.Close()
	work, err := library.EnsureWork(ctx, "library", "ja", "zh", "auto")
	if err != nil {
		t.Fatal(err)
	}
	const count = 48
	const bubbles = 16
	save := func(s *Store, chapter string, i int) (int64, error) {
		patch := base64.StdEncoding.EncodeToString([]byte(fmt.Sprintf("%s-%064d", chapter, i)))
		page := dom.PageDOM{Nodes: make([]dom.TextNode, bubbles)}
		for j := range page.Nodes {
			page.Nodes[j] = dom.TextNode{ID: fmt.Sprintf("n%d", j), Patches: dom.PatchLayers{CleanZ0PNGB64: patch}}
		}
		return s.SavePage(ctx, work.ID, chapter, i, fmt.Sprintf("%d.png", i), "", page, []byte("raw"), []byte("image"), "analyzed")
	}
	var obsolete [count]int64
	for i := range obsolete {
		obsolete[i], err = save(library, "old", i)
		if err != nil {
			t.Fatal(err)
		}
	}
	var imported [count]int64
	importDone := make(chan error, 1)
	go func() {
		for i := range imported {
			id, err := save(importer, "new", i)
			if err != nil {
				importDone <- err
				return
			}
			imported[i] = id
		}
		importDone <- nil
	}()
	for _, id := range obsolete {
		if _, err = library.DeletePage(ctx, id); err != nil {
			break
		}
	}
	if importErr := <-importDone; importErr != nil {
		t.Fatal(importErr)
	}
	if err != nil {
		t.Fatal(err)
	}
	for i, id := range imported {
		page, err := library.GetPage(ctx, id)
		if err != nil {
			t.Fatalf("read imported page %d: %v", i, err)
		}
		want := base64.StdEncoding.EncodeToString([]byte(fmt.Sprintf("new-%064d", i)))
		if len(page.DOM.Nodes) != bubbles || page.DOM.Nodes[0].Patches.CleanZ0PNGB64 != want {
			t.Fatalf("imported page %d lost its repair layer", i)
		}
	}
}

func TestPatchGCRollsBackDeletionOnInvalidDOM(t *testing.T) {
	for _, target := range []string{"page", "work"} {
		t.Run(target, func(t *testing.T) {
			ctx := context.Background()
			st, err := Open(filepath.Join(t.TempDir(), "library.db"))
			if err != nil {
				t.Fatal(err)
			}
			defer st.Close()
			keep, err := st.EnsureWork(ctx, "keep", "ja", "zh", "auto")
			if err != nil {
				t.Fatal(err)
			}
			remove, err := st.EnsureWork(ctx, "remove", "ja", "zh", "auto")
			if err != nil {
				t.Fatal(err)
			}
			save := func(workID int64, axis int) int64 {
				t.Helper()
				page := dom.PageDOM{Nodes: []dom.TextNode{{Patches: dom.PatchLayers{CleanZ0PNGB64: makeTestVecB64(axis)}}}}
				id, err := st.SavePage(ctx, workID, "ch", 0, "1.png", "", page, []byte("raw"), []byte("image"), "analyzed")
				if err != nil {
					t.Fatal(err)
				}
				return id
			}
			otherID := save(keep.ID, 0)
			targetID := save(remove.ID, 1)
			if _, err := st.db.ExecContext(ctx, `UPDATE pages SET dom_json = dom_json || '!' WHERE id = ?`, otherID); err != nil {
				t.Fatal(err)
			}
			if target == "page" {
				_, err = st.DeletePage(ctx, targetID)
			} else {
				err = st.DeleteWork(ctx, remove.ID)
			}
			if err == nil {
				t.Fatal("deletion succeeded despite unreadable surviving references")
			}
			if _, err := st.GetPage(ctx, targetID); err != nil {
				t.Fatalf("failed deletion removed target page or patch: %v", err)
			}
			if _, err := st.db.ExecContext(ctx, `UPDATE pages SET dom_json = substr(dom_json, 1, length(dom_json)-1) WHERE id = ?`, otherID); err != nil {
				t.Fatal(err)
			}
			if _, err := st.GetPage(ctx, otherID); err != nil {
				t.Fatalf("failed deletion removed surviving patch: %v", err)
			}
		})
	}
}
