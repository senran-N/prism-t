package main

import (
	"bytes"
	"context"
	"encoding/json"
	"image"
	"image/color"
	"image/png"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"testing"

	"prism-t/internal/archive"
	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/store"
)

func TestTranslateArchiveKeepsSameNamedPagesInReadingOrder(t *testing.T) {
	root := t.TempDir()
	input := filepath.Join(root, "input.cbz")
	db := filepath.Join(root, "work.db")
	var images []archive.OutputEntry
	for i, name := range []string{"chapter1/001.png", "chapter1/002.png", "chapter2/001.png"} {
		im := image.NewNRGBA(image.Rect(0, 0, 1, 1))
		im.SetNRGBA(0, 0, color.NRGBA{R: uint8(i + 1), A: 255})
		var b bytes.Buffer
		if err := png.Encode(&b, im); err != nil {
			t.Fatal(err)
		}
		images = append(images, archive.OutputEntry{Filename: name, Data: b.Bytes()})
	}
	if err := archive.WriteCBZ(input, images); err != nil {
		t.Fatal(err)
	}
	op := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/health":
			json.NewEncoder(w).Encode(map[string]string{"status": "ok"})
		case "/v1/analyze":
			var req engine.AnalyzeRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Error(err)
				return
			}
			json.NewEncoder(w).Encode(engine.AnalyzeResponse{
				DOM: dom.PageDOM{Width: 1, Height: 1, FormatProfile: "comic_ltr"}, CleanPreviewPNGB64: req.ImagePNGB64,
			})
		default:
			t.Errorf("unexpected operator request %q", r.URL.Path)
			http.NotFound(w, r)
		}
	}))
	defer op.Close()
	for _, dst := range []string{"out", "out.cbz"} {
		out := filepath.Join(root, dst)
		if err := runTranslate([]string{"--in", input, "--out", out, "--db", db, "--engine-url", op.URL, "--analyze-only", "--profile", "comic_ltr"}); err != nil {
			t.Fatal(err)
		}
		pages, err := archive.ReadInputPages(out)
		if err != nil || len(pages) != len(images) {
			t.Fatalf("%s contains %d pages, want %d: %v", dst, len(pages), len(images), err)
		}
		for i, page := range pages {
			if !bytes.Equal(page.PNGBytes, images[i].Data) {
				t.Fatalf("%s page %d differs from %s", dst, i+1, images[i].Filename)
			}
		}
	}
	st, err := store.Open(db)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	rows, err := st.ListPages(context.Background(), 1, false)
	if err != nil || len(rows) != len(images) {
		t.Fatalf("importing twice left %d stored pages, want %d: %v", len(rows), len(images), err)
	}
}
