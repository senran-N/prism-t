package engine

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"testing"

	"prism-t/internal/archive"
	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

func TestImportRetainsOnlyPageReferences(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v1/check_seam":
			_ = json.NewEncoder(w).Encode(map[string]bool{"needs_stitch": true})
		case "/v1/analyze":
			var req AnalyzeRequest
			if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
				t.Error(err)
				return
			}
			_ = json.NewEncoder(w).Encode(AnalyzeResponse{
				CleanPreviewPNGB64: req.ImagePNGB64,
				DOM:                dom.PageDOM{SeamSlices: req.SeamSlices, Nodes: []dom.TextNode{{ID: "bubble"}}},
			})
		default:
			http.NotFound(w, r)
		}
	}))
	defer server.Close()
	var pages []archive.InputPage
	const pairs = 12
	for i := range pairs * 2 {
		width := 32 + i/2%2 // Each pair stitches, the next pair has a different width.
		pages = append(pages, archive.InputPage{Filename: fmt.Sprintf("%02d.png", i),
			PNGBytes: makeEngineTestPNG(width, 24), Width: width, Height: 24})
	}
	cfg := config.Default()
	cfg.MaxConcurrency = 3
	st, err := store.Open(filepath.Join(t.TempDir(), "imports.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	orch := NewOrchestrator(cfg, st, NewClient(server.URL), narrative.NewCompiler(cfg))

	for _, mode := range []string{"archive", "stream"} {
		t.Run(mode, func(t *testing.T) {
			opts := TranslateBatchOptions{WorkTitle: mode, AnalyzeOnly: true, FormatProfile: "webtoon_vertical", ResultMetadataOnly: true}
			var delivered []int64
			opts.OnPageDone = func(r TranslatedUnitResult) error {
				if len(r.CompositePNG) == 0 || len(r.SliceEntries) != 2 || len(r.DOM.Nodes) != 1 {
					return fmt.Errorf("callback lost full page %s", r.Filename)
				}
				delivered = append(delivered, r.PageID)
				return nil
			}
			ctx := context.Background()
			var results []TranslatedUnitResult
			var err error
			if mode == "archive" {
				_, results, err = orch.TranslatePages(ctx, pages, opts)
			} else {
				stream := make(chan StreamPageItem, len(pages))
				for i, p := range pages {
					stream <- StreamPageItem{Index: i, Total: len(pages), Page: p}
				}
				close(stream)
				_, results, err = orch.TranslatePageStream(ctx, len(pages), stream, opts)
			}
			if err != nil || len(results) != pairs {
				t.Fatalf("got %d saved units, err %v", len(results), err)
			}
			var imageBytes, nodes int
			if len(delivered) != len(results) {
				t.Fatalf("received %d page callbacks, want %d", len(delivered), len(results))
			}
			for i, result := range results {
				if delivered[i] != result.PageID {
					t.Fatalf("callback out of order at %d", i)
				}
				rec, err := st.GetPage(ctx, result.PageID)
				if err != nil || rec.Summary.Filename != result.Filename || len(rec.CompositePNG) == 0 || len(rec.DOM.Nodes) != 1 || len(rec.DOM.SeamSlices) != 2 {
					t.Fatalf("stored page %d is missing its image, bubble or seams: %v", result.PageID, err)
				}
				imageBytes += len(result.CompositePNG)
				for _, slice := range result.SliceEntries {
					imageBytes += len(slice.Data)
				}
				nodes += len(result.DOM.Nodes)
			}
			if imageBytes != 0 || nodes != 0 {
				t.Fatalf("%d finished units retained %d image bytes and %d nodes", pairs, imageBytes, nodes)
			}
		})
	}
}
