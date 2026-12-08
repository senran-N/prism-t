package store

import (
	"context"
	"encoding/base64"
	"encoding/binary"
	"fmt"
	"math"
	"path/filepath"
	"strings"
	"sync"
	"testing"

	"prism-t/internal/dom"
)

func makeTestVecB64(axis int) string {
	buf := make([]byte, 16*4)
	for i := 0; i < 16; i++ {
		val := float32(0)
		if i == axis {
			val = 1.0
		}
		binary.LittleEndian.PutUint32(buf[i*4:(i+1)*4], math.Float32bits(val))
	}
	return base64.StdEncoding.EncodeToString(buf)
}

func TestEditingAPendingPageOnlyCompletesItWhenAllTargetsAreReady(t *testing.T) {
	ctx := context.Background()
	st, err := Open(filepath.Join(t.TempDir(), "edit.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	work, err := st.EnsureWork(ctx, "work", "ja", "en", "auto")
	if err != nil {
		t.Fatal(err)
	}
	page := dom.PageDOM{Nodes: []dom.TextNode{{ID: "first", TargetText: "done"}, {ID: "second"}},
		TranslationProgress: &dom.TranslationProgress{ContextHash: "checkpoint"}}
	id, err := st.SavePage(ctx, work.ID, "c", 0, "page.png", "hash", page, []byte("raw"), []byte("preview"), "translation_pending")
	if err != nil {
		t.Fatal(err)
	}
	if err := st.UpdatePageRender(ctx, id, page, []byte("partial edit"), false); err != nil {
		t.Fatal(err)
	}
	rec, err := st.GetPage(ctx, id)
	if err != nil || rec.Summary.Status != "translation_pending" || rec.HasExportableComposite() || rec.DOM.TranslationProgress == nil {
		t.Fatalf("partial edit was finalized or its checkpoint was lost: %s, %v", rec.Summary.Status, err)
	}
	if err := st.UpdatePageRender(ctx, id, page, []byte("invalid approval"), true); err == nil {
		t.Fatal("incomplete edit was approved")
	}
	page.Nodes[1].KeepOriginal = true
	if err := st.UpdatePageRender(ctx, id, page, []byte("final edit"), true); err != nil {
		t.Fatal(err)
	}
	rec, err = st.GetPage(ctx, id)
	if err != nil || rec.Summary.Status != "reviewed" || !rec.HasExportableComposite() || string(rec.CompositePNG) != "final edit" {
		t.Fatalf("completed manual edit was not exportable: %s, %v", rec.Summary.Status, err)
	}
}

func TestChaptersStayTogetherInNaturalReadingOrder(t *testing.T) {
	st, err := Open(filepath.Join(t.TempDir(), "chapters.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "Chapter order", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	for _, chapter := range []string{"Chapter 10", "Chapter 2", "Chapter 1"} {
		for _, index := range []int{1, 0} {
			_, err = st.SavePage(ctx, work.ID, chapter, index, fmt.Sprintf("%d.png", index), "hash", dom.PageDOM{Width: 1, Height: 1}, []byte("raw"), []byte("composite"), "translated")
			if err != nil {
				t.Fatal(err)
			}
		}
	}
	pages, err := st.ListPages(ctx, work.ID, false)
	if err != nil {
		t.Fatal(err)
	}
	for i, page := range pages {
		expectedChapter := []string{"Chapter 1", "Chapter 2", "Chapter 10"}[i/2]
		if page.ChapterTitle != expectedChapter || page.PageIndex != i%2 {
			t.Fatalf("position %d: %+v", i, page)
		}
	}
}

func TestStoreClusterKeyMonotonicSlimDialogueAndStats(t *testing.T) {
	st, err := Open(filepath.Join(t.TempDir(), "store_test.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer st.Close()
	ctx := context.Background()

	work, err := st.EnsureWork(ctx, "Store Test Work", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatalf("EnsureWork: %v", err)
	}

	c1, err := st.MatchOrRegisterSpeaker(ctx, work.ID, makeTestVecB64(0))
	if err != nil {
		t.Fatal(err)
	}
	c2, err := st.MatchOrRegisterSpeaker(ctx, work.ID, makeTestVecB64(1))
	if err != nil {
		t.Fatal(err)
	}
	// Delete first character; registering a 3rd distinct speaker must NOT collide with c2's cluster_key!
	if _, err := st.db.ExecContext(ctx, `DELETE FROM characters WHERE id = ?`, c1.ID); err != nil {
		t.Fatal(err)
	}
	c3, err := st.MatchOrRegisterSpeaker(ctx, work.ID, makeTestVecB64(2))
	if err != nil {
		t.Fatalf("MatchOrRegisterSpeaker after deletion collided: %v", err)
	}
	if c3.ClusterKey == c2.ClusterKey {
		t.Fatalf("cluster_key collision: c2=%s c3=%s", c2.ClusterKey, c3.ClusterKey)
	}

	pdom := dom.PageDOM{
		SchemaVersion: 1,
		Width:         100,
		Height:        120,
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{
			{
				ID:               "n1",
				Track:            "primary",
				SpeakerClusterID: c2.ClusterKey,
				SourceText:       "行くぞ！",
				TargetText:       "上吧！",
			},
		},
	}
	if _, err := st.SavePage(ctx, work.ID, "Ch1", 0, "001.png", "hash1", pdom, []byte("raw"), []byte("comp"), "translated"); err != nil {
		t.Fatalf("SavePage: %v", err)
	}
	turns, err := st.GetRecentChapterDialogue(ctx, work.ID, "Ch1", 1, 8)
	if err != nil {
		t.Fatalf("GetRecentChapterDialogue: %v", err)
	}
	if len(turns) != 1 || turns[0].TargetText != "上吧！" || turns[0].Speaker != c2.ClusterKey {
		t.Fatalf("unexpected dialogue turns: %+v", turns)
	}

	stats, err := st.GetStats(ctx)
	if err != nil {
		t.Fatalf("GetStats: %v", err)
	}
	if stats.Works != 1 || stats.Pages != 1 || stats.Characters != 2 {
		t.Fatalf("unexpected stats: %+v", stats)
	}
}

func TestUpdatePageDOMAndStatusPreservesRawPNG(t *testing.T) {
	st, err := Open(filepath.Join(t.TempDir(), "update_dom.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "Update Work", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	rawBytes := []byte("original-raw-bytes")
	previewBytes := []byte("preview-bytes")
	oldRawBytes := []byte("older-row-raw-bytes")
	oldPreviewBytes := []byte("older-row-preview")
	initDOM := dom.PageDOM{
		SchemaVersion: 1,
		Width:         100,
		Height:        120,
		FormatProfile: "manga_rtl",
		Nodes:         []dom.TextNode{{ID: "n1", SourceText: "テスト"}},
	}
	// Insert two distinct filenames at the same (work_id, chapter_title, page_index=0).
	oldID, err := st.SavePage(ctx, work.ID, "Ch1", 0, "old.png", "h0", initDOM, oldRawBytes, oldPreviewBytes, "analyzed")
	if err != nil {
		t.Fatal(err)
	}
	pageID, err := st.SavePage(ctx, work.ID, "Ch1", 0, "001.png", "h1", initDOM, rawBytes, previewBytes, "layout_detected")
	if err != nil {
		t.Fatal(err)
	}

	transDOM := initDOM
	transDOM.Nodes[0].TargetText = "测试"
	transDOM.Nodes[0].Uncertainty.NeedsReview = true
	if err := st.UpdatePageDOMAndStatus(ctx, pageID, transDOM, nil, "translated"); err != nil {
		t.Fatalf("UpdatePageDOMAndStatus(nil comp): err=%v", err)
	}
	oldRec, err := st.GetPage(ctx, oldID)
	if err != nil {
		t.Fatal(err)
	}
	if oldRec.Summary.Status != "analyzed" || string(oldRec.RawPNG) != string(oldRawBytes) || string(oldRec.CompositePNG) != string(oldPreviewBytes) || oldRec.DOM.Nodes[0].TargetText != "" {
		t.Fatalf("UpdatePageDOMAndStatus leaked into sibling row at same page_index: %+v", oldRec.Summary)
	}
	rec, err := st.GetPage(ctx, pageID)
	if err != nil {
		t.Fatal(err)
	}
	if string(rec.RawPNG) != string(rawBytes) || string(rec.CompositePNG) != string(previewBytes) {
		t.Fatalf("expected raw and preview bytes preserved, got raw=%q comp=%q", rec.RawPNG, rec.CompositePNG)
	}
	if rec.Summary.Status != "translated" || !rec.Summary.NeedsReview || rec.DOM.Nodes[0].TargetText != "测试" {
		t.Fatalf("unexpected updated summary/dom: %+v / %+v", rec.Summary, rec.DOM)
	}

	finalComp := []byte("final-composite")
	transDOM.Nodes[0].Uncertainty.NeedsReview = false
	if err := st.UpdatePageDOMAndStatus(ctx, pageID, transDOM, finalComp, "reviewed"); err != nil {
		t.Fatal(err)
	}
	rec2, err := st.GetPage(ctx, pageID)
	if err != nil {
		t.Fatal(err)
	}
	if string(rec2.RawPNG) != string(rawBytes) || string(rec2.CompositePNG) != string(finalComp) {
		t.Fatalf("expected raw preserved and composite updated, got raw=%q comp=%q", rec2.RawPNG, rec2.CompositePNG)
	}
	if rec2.Summary.Status != "reviewed" || rec2.Summary.NeedsReview {
		t.Fatalf("expected reviewed status with needs_review=false, got %+v", rec2.Summary)
	}
}

func TestPatchBlobDehydrationHydrationAndOrphanPruning(t *testing.T) {
	st, err := Open(filepath.Join(t.TempDir(), "blobs.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()

	work, err := st.EnsureWork(ctx, "Blob Work", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}

	rawPatchA := make([]byte, 256)
	for i := range rawPatchA {
		rawPatchA[i] = byte(i)
	}
	rawPatchB := make([]byte, 256)
	for i := range rawPatchB {
		rawPatchB[i] = byte(255 - i)
	}
	b64A := base64.StdEncoding.EncodeToString(rawPatchA)
	b64B := base64.StdEncoding.EncodeToString(rawPatchB)

	pdom1 := dom.PageDOM{
		SchemaVersion: 1,
		Width:         100,
		Height:        100,
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{{
			ID: "n1",
			Patches: dom.PatchLayers{
				ROI:                   []int{0, 0, 16, 16},
				CleanZ0PNGB64:         b64A,
				StrokeAlphaPNGB64:     b64A, // Duplicate content shares one patch_blobs row
				LetteringDomainPNGB64: b64A,
				RenderedZ1PNGB64:      b64B,
				InpaintUnknownPNGB64:  "short-stub",
			},
		}},
	}
	pdom2 := dom.PageDOM{
		SchemaVersion: 1,
		Width:         100,
		Height:        100,
		FormatProfile: "manga_rtl",
		Nodes: []dom.TextNode{{
			ID: "n1",
			Patches: dom.PatchLayers{
				ROI:           []int{0, 0, 16, 16},
				CleanZ0PNGB64: b64A, // Shared across pages
			},
		}},
	}

	pageID1, err := st.SavePage(ctx, work.ID, "Ch1", 0, "001.png", "h1", pdom1, []byte("raw1"), []byte("comp1"), "translated")
	if err != nil {
		t.Fatal(err)
	}
	if pdom1.Nodes[0].Patches.CleanZ0PNGB64 != b64A {
		t.Fatal("SavePage mutated caller PageDOM")
	}
	pageID2, err := st.SavePage(ctx, work.ID, "Ch1", 1, "002.png", "h2", pdom2, []byte("raw2"), []byte("comp2"), "translated")
	if err != nil {
		t.Fatal(err)
	}

	var storedDOM string
	if err := st.readDB.QueryRowContext(ctx, `SELECT dom_json FROM pages WHERE id = ?`, pageID1).Scan(&storedDOM); err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(storedDOM, blobRefPrefix) || strings.Contains(storedDOM, b64A) || strings.Contains(storedDOM, b64B) {
		t.Fatalf("expected dehydrated @blob: refs in dom_json, got %s", storedDOM)
	}

	var blobCount int
	if err := st.readDB.QueryRowContext(ctx, `SELECT COUNT(*) FROM patch_blobs`).Scan(&blobCount); err != nil {
		t.Fatal(err)
	}
	if blobCount != 2 {
		t.Fatalf("expected 2 deduplicated patch_blobs, got %d", blobCount)
	}

	rec1, err := st.GetPage(ctx, pageID1)
	if err != nil {
		t.Fatal(err)
	}
	if rec1.DOM.Nodes[0].Patches.CleanZ0PNGB64 != b64A ||
		rec1.DOM.Nodes[0].Patches.StrokeAlphaPNGB64 != b64A ||
		rec1.DOM.Nodes[0].Patches.LetteringDomainPNGB64 != b64A ||
		rec1.DOM.Nodes[0].Patches.RenderedZ1PNGB64 != b64B ||
		rec1.DOM.Nodes[0].Patches.InpaintUnknownPNGB64 != "short-stub" {
		t.Fatalf("hydrated patches mismatch: %+v", rec1.DOM.Nodes[0].Patches)
	}

	// Delete page 1: b64B becomes orphan and is pruned, while b64A stays referenced by page 2.
	if _, err := st.DeletePage(ctx, pageID1); err != nil {
		t.Fatal(err)
	}
	if err := st.readDB.QueryRowContext(ctx, `SELECT COUNT(*) FROM patch_blobs`).Scan(&blobCount); err != nil {
		t.Fatal(err)
	}
	if blobCount != 1 {
		t.Fatalf("expected 1 surviving patch_blob after deleting page 1, got %d", blobCount)
	}
	rec2, err := st.GetPage(ctx, pageID2)
	if err != nil {
		t.Fatal(err)
	}
	if rec2.DOM.Nodes[0].Patches.CleanZ0PNGB64 != b64A {
		t.Fatalf("shared patch_blob on page 2 damaged: %+v", rec2.DOM.Nodes[0].Patches)
	}

	if err := st.DeleteWork(ctx, work.ID); err != nil {
		t.Fatal(err)
	}
	if err := st.readDB.QueryRowContext(ctx, `SELECT COUNT(*) FROM patch_blobs`).Scan(&blobCount); err != nil {
		t.Fatal(err)
	}
	if blobCount != 0 {
		t.Fatalf("expected 0 patch_blobs after deleting work, got %d", blobCount)
	}
}

func TestConcurrentReadWritePoolsEpisodicRecallSpeakerDriftAndAutoGlossary(t *testing.T) {
	st, err := Open(filepath.Join(t.TempDir(), "concurrent_recall.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	ctx := context.Background()

	work, err := st.EnsureWork(ctx, "Episodic Work", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}

	// Save 9 pages in Ch1 so pages 0..2 fall outside the recent 6-page window when on page 9.
	for i := 0; i < 9; i++ {
		src := fmt.Sprintf("台词 %d", i)
		tgt := fmt.Sprintf("台词译 %d", i)
		spk := "char_02"
		if i == 1 {
			src = "魔王ゾルディクの封印"
			tgt = "魔王佐尔迪克的封印"
			spk = "char_01"
		}
		pdom := dom.PageDOM{
			SchemaVersion: 1,
			Width:         64,
			Height:        64,
			FormatProfile: "manga_rtl",
			Nodes: []dom.TextNode{{
				ID:               "n1",
				ReadingOrder:     0,
				Track:            "primary",
				SpeakerClusterID: spk,
				SourceText:       src,
				TargetText:       tgt,
			}},
		}
		if _, err := st.SavePage(ctx, work.ID, "Ch1", i, fmt.Sprintf("%03d.png", i), "h", pdom, []byte("r"), []byte("c"), "translated"); err != nil {
			t.Fatal(err)
		}
	}

	recent, err := st.GetRecentChapterDialogue(ctx, work.ID, "Ch1", 9, 16)
	if err != nil {
		t.Fatal(err)
	}
	if len(recent) != 6 || recent[0].PageIndex != 3 {
		t.Fatalf("expected recent 6 pages starting at 3, got %+v", recent)
	}

	episodic, err := st.RecallEpisodicDialogue(ctx, work.ID, "Ch1", 9, []string{"char_01"}, []string{"ゾルディク"}, 4)
	if err != nil {
		t.Fatal(err)
	}
	if len(episodic) == 0 || episodic[0].PageIndex != 1 || episodic[0].TargetText != "魔王佐尔迪克的封印" {
		t.Fatalf("expected episodic recall of page 1, got %+v", episodic)
	}

	// A matching opening line should still be recalled when it is on a recent
	// page and has fallen outside the bounded dialogue window.
	page := dom.PageDOM{SchemaVersion: 1, Width: 64, Height: 64, FormatProfile: "comic_ltr"}
	page.Nodes = append(page.Nodes, dom.TextNode{
		ID: "title", Track: "primary", SourceText: "Enter ASTERHAVEN", TargetText: "进入星港",
	})
	for i := 1; i <= 20; i++ {
		page.Nodes = append(page.Nodes, dom.TextNode{
			ID: fmt.Sprint(i), ReadingOrder: i, Track: "primary",
			SourceText: "The old Asterhavenian buildings", TargetText: "旧式建筑",
		})
	}
	if _, err := st.SavePage(ctx, work.ID, "Ch2", 0, "000.png", "h", page, []byte("r"), []byte("c"), "translated"); err != nil {
		t.Fatal(err)
	}
	lexical, err := st.RecallEpisodicDialogue(ctx, work.ID, "Ch2", 1, nil, []string{"asterhaven"}, 4)
	if err != nil || len(lexical) != 1 || lexical[0].TargetText != "进入星港" {
		t.Fatalf("expected case-insensitive whole term from the recent page, got %+v, %v", lexical, err)
	}

	// Verify concurrent reads and writes across WAL pools do not deadlock or return SQLITE_BUSY.
	var wg sync.WaitGroup
	errCh := make(chan error, 16)
	for r := 0; r < 6; r++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for k := 0; k < 20; k++ {
				if _, gErr := st.GetStats(ctx); gErr != nil {
					errCh <- gErr
					return
				}
				if _, dErr := st.GetRecentChapterDialogue(ctx, work.ID, "Ch1", 9, 8); dErr != nil {
					errCh <- dErr
					return
				}
			}
		}()
	}
	for w := 0; w < 2; w++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			for k := 0; k < 10; k++ {
				_ = st.InsertAutoGlossaryTermIfAbsent(ctx, GlossaryTerm{
					WorkID:     work.ID,
					SourceTerm: fmt.Sprintf("術式_%d_%d", worker, k),
					TargetTerm: fmt.Sprintf("术式_%d_%d", worker, k),
				})
			}
		}(w)
	}
	wg.Wait()
	close(errCh)
	for cErr := range errCh {
		t.Fatalf("concurrent read/write error: %v", cErr)
	}

	// Verify InsertAutoGlossaryTermIfAbsent does NOT overwrite manual terms.
	if err := st.UpsertGlossaryTerm(ctx, GlossaryTerm{WorkID: work.ID, SourceTerm: "聖剣", TargetTerm: "圣剑（人工）"}); err != nil {
		t.Fatal(err)
	}
	if err := st.InsertAutoGlossaryTermIfAbsent(ctx, GlossaryTerm{WorkID: work.ID, SourceTerm: "聖剣", TargetTerm: "圣剑（自动）"}); err != nil {
		t.Fatal(err)
	}
	terms, err := st.ListGlossary(ctx, work.ID)
	if err != nil {
		t.Fatal(err)
	}
	foundManual := false
	for _, g := range terms {
		if g.SourceTerm == "聖剣" {
			foundManual = true
			if g.TargetTerm != "圣剑（人工）" {
				t.Fatalf("InsertAutoGlossaryTermIfAbsent overwrote manual entry: %+v", g)
			}
		}
	}
	if !foundManual {
		t.Fatal("manual glossary entry missing")
	}

	// Verify speaker centroid drift prevention for borderline cos ~ 0.91 match (< cos(pi/9)).
	c0, err := st.MatchOrRegisterSpeaker(ctx, work.ID, makeTestVecB64(0))
	if err != nil {
		t.Fatal(err)
	}
	borderBuf := make([]byte, 16*4)
	w0, w1 := float32(0.915), float32(math.Sqrt(1.0-0.915*0.915))
	for i := 0; i < 16; i++ {
		var val float32
		if i == 0 {
			val = w0
		} else if i == 1 {
			val = w1
		}
		binary.LittleEndian.PutUint32(borderBuf[i*4:(i+1)*4], math.Float32bits(val))
	}
	matched, err := st.MatchOrRegisterSpeaker(ctx, work.ID, base64.StdEncoding.EncodeToString(borderBuf))
	if err != nil {
		t.Fatal(err)
	}
	if matched.ID != c0.ID {
		t.Fatalf("expected match to c0, got %+v", matched)
	}
	chars, err := st.ListCharacters(ctx, work.ID)
	if err != nil {
		t.Fatal(err)
	}
	if math.Abs(float64(chars[0].Appearance[0])-1.0) > 1e-6 || math.Abs(float64(chars[0].Appearance[1])) > 1e-6 {
		t.Fatalf("borderline match drifted speaker centroid: %+v", chars[0].Appearance[:4])
	}
}
