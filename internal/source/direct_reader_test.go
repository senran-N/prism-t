package source

import (
	"context"
	"fmt"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"
	"time"
)

func TestReaderImportsContentInsteadOfUnrelatedSiteImages(t *testing.T) {
	u, _ := url.Parse("https://books.example/chapter/7")
	if _, err := parseHTMLGallery(u, []byte(`<main><img src="/recommendation.jpg"></main>`), nil); err == nil {
		t.Fatal("ordinary web page offered a recommendation as a comic page")
	}
	res, err := parseHTMLGallery(u, []byte(`<title>Chapter 7</title><img src="/ad.jpg"><div class="reading-content"><img data-src="b.jpg"><img src="a.jpg"></div><img src="/next.jpg">`), nil)
	if err != nil || len(res.Pages) != 2 || !strings.HasSuffix(res.Pages[0].URL, "/b.jpg") || res.Title != "Chapter 7" {
		t.Fatalf("reader pages or title lost: %+v, %v", res, err)
	}
}

func TestDirectIIIFUsesEveryCanvasInDeclaredOrder(t *testing.T) {
	const p2 = `{"@type":"sc:Manifest","label":"Volume A","sequences":[{"canvases":[{"images":[{"resource":{"@id":"z.jpg","@type":"dctypes:Image"}}]},{"images":[{"resource":{"@id":"a.png","@type":"dctypes:Image"}}]}]}]}`
	const p3 = `{"type":"Manifest","label":{"ja":["Volume A"]},"items":[{"type":"Canvas","items":[{"items":[{"motivation":"painting","body":{"type":"Image","id":"z.jpg"}}]}]},{"type":"Canvas","items":[{"items":[{"motivation":"painting","body":{"type":"Image","id":"a.png"}}]}]}]}`
	for _, manifest := range []string{p2, p3} {
		server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { fmt.Fprint(w, manifest) }))
		res, err := (&Client{HTTP: server.Client()}).ResolveDirectInput(context.Background(), server.URL+"/book/manifest.json", nil)
		server.Close()
		if err != nil || res.Title != "Volume A" || len(res.Pages) != 2 || res.Pages[0].URL != server.URL+"/book/z.jpg" || res.Pages[1].URL != server.URL+"/book/a.png" {
			t.Fatalf("manifest lost its reading order: %+v, %v", res, err)
		}
	}
}

func TestXKCDArchivePaginatesPublishedComicsWithoutImportingNavigation(t *testing.T) {
	var doc strings.Builder
	doc.WriteString(`<a href="/9/">navigation</a>`)
	for n := 25; n > 0; n-- {
		fmt.Fprintf(&doc, `<a href="/%d/" title="2026-12-7">Title &amp; more</a>`, n)
	}
	first, err := xkcdChapters([]byte(doc.String()), 0)
	if err != nil || len(first.Chapters) != 24 || first.NextOffset != 24 || first.Chapters[0].Title != "#25 Title & more" {
		t.Fatalf("%+v, %v", first, err)
	}
	last, err := xkcdChapters([]byte(doc.String()), first.NextOffset)
	if err != nil || len(last.Chapters) != 1 || last.Chapters[0].URL != "https://xkcd.com/1/" || last.NextOffset != 0 {
		t.Fatalf("%+v, %v", last, err)
	}
}

func TestDownloadWindowAndFailedPagePreserveReadingOrder(t *testing.T) {
	first := make(chan struct{})
	third := make(chan struct{})
	second := make(chan struct{})
	png := makeTinyPNG(t, 10, 50, 90)
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/0":
			select {
			case <-first:
			case <-r.Context().Done():
				return
			}
		case "/1":
			close(second)
			http.NotFound(w, r)
			return
		case "/2":
			close(third)
		}
		w.Write(png)
	}))
	defer server.Close()
	assets := []PageAsset{}
	for i := range 4 {
		assets = append(assets, PageAsset{Index: i, Filename: fmt.Sprintf("%d.png", i), URL: fmt.Sprintf("%s/%d", server.URL, i)})
	}
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	stream := (&Client{HTTP: server.Client()}).StreamPages(ctx, assets, nil, 2, nil)
	select {
	case <-second:
	case <-ctx.Done():
		t.Fatal("second page never started")
	}
	select {
	case <-third:
		close(first)
		for range stream {
		}
		t.Fatal("page 3 downloaded before the first two pages could be consumed")
	case <-time.After(120 * time.Millisecond):
	}
	close(first)
	n := 0
	for item := range stream {
		if item.Index != n || (item.Err != nil) != (n == 1) || item.Page.Filename != assets[n].Filename {
			t.Fatalf("page %d: %+v", n, item)
		}
		n++
	}
	if n != len(assets) {
		t.Fatalf("received %d pages after one failure", n)
	}
}
