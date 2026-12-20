package engine

import (
	"context"
	"errors"
	"testing"

	"prism-t/internal/archive"
	"prism-t/internal/config"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

type failedSeam struct {
	PageOperators
	err error
}

func (f failedSeam) CheckSeam(context.Context, []byte, []byte) (bool, error) { return false, f.err }

func TestSeamFailureStopsBeforeSavingSplitPages(t *testing.T) {
	st, err := store.Open(":memory:")
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	cfg := config.Default()
	failure := errors.New("seam service unavailable")
	orch := NewOrchestrator(cfg, st, failedSeam{err: failure}, narrative.NewCompiler(cfg))
	pages := []archive.InputPage{{Filename: "1.png", Width: 12, Height: 24, PNGBytes: makeEngineTestPNG(12, 24)}, {Filename: "2.png", Width: 12, Height: 24, PNGBytes: makeEngineTestPNG(12, 24)}}
	for _, mode := range []string{"archive", "stream"} {
		t.Run(mode, func(t *testing.T) {
			ctx := context.Background()
			opts := TranslateBatchOptions{WorkTitle: mode, AnalyzeOnly: true, FormatProfile: "webtoon_vertical", ContinueOnError: true}
			var err error
			if mode == "archive" {
				_, _, err = orch.TranslatePages(ctx, pages, opts)
			} else {
				stream := make(chan StreamPageItem, len(pages))
				for i, p := range pages {
					stream <- StreamPageItem{Index: i, Total: len(pages), Page: p}
				}
				close(stream)
				_, _, err = orch.TranslatePageStream(ctx, len(pages), stream, opts)
			}
			if !errors.Is(err, failure) {
				t.Fatalf("seam failure was lost: %v", err)
			}
			if stats, err := st.GetStats(ctx); err != nil || stats.Pages != 0 {
				t.Fatalf("unexpected pages: %+v %v", stats, err)
			}
		})
	}
}
