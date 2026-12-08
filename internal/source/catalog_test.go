package source

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestMangaDexHomeOpensTheCatalog(t *testing.T) {
	s := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		q := r.URL.Query()
		if r.URL.Path != "/manga" || q.Has("title") || q.Get("order[followedCount]") != "desc" || q.Get("availableTranslatedLanguage[]") != "ja" {
			t.Errorf("unexpected catalog request %v", r.URL)
		}
		fmt.Fprint(w, `{"data":[],"total":0}`)
	}))
	defer s.Close()
	c := &Client{MangaDexBase: s.URL, HTTP: s.Client()}
	opts := BrowseOptions{Language: "ja"}
	for _, address := range []string{"https://mangadex.org/", "https://www.mangadex.org/?ref=bookmark", DefaultMangaDexBase} {
		if _, err := c.BrowseMangaDex(context.Background(), address, opts); err != nil {
			t.Fatalf("open saved MangaDex source %q: %v", address, err)
		}
		if _, err := c.BrowseDirect(context.Background(), address, nil, opts); err != nil {
			t.Fatalf("open MangaDex link %q: %v", address, err)
		}
	}
}

func TestMangaDexFollowsTheSelectedWorkAndPaginatesUsingRawOffset(t *testing.T) {
	const manga = "11111111-2222-3333-4444-555555555555"
	const chapter = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"
	opts := BrowseOptions{Language: "en", DataSaver: true, Offset: 3, Limit: 2}
	var s *httptest.Server
	s = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		q := r.URL.Query()
		switch r.URL.Path {
		case "/manga":
			if q.Get("title") != "test & cat" || q.Get("offset") != "3" || q.Get("availableTranslatedLanguage[]") != "en" || q.Get("limit") != "2" {
				t.Errorf("wrong search params %v", q)
			}
			fmt.Fprintf(w, `{"data":[{"id":%q,"attributes":{"title":{"en":"Book"}}}],"total":9}`, manga)
		case "/manga/" + manga + "/feed":
			if q.Has("includeExternalUrl") || q.Get("title") != "" || q.Get("translatedLanguage[]") != "en" || q.Get("offset") != "3" {
				t.Errorf("wrong chapter params %v", q)
			}
			fmt.Fprintf(w, `{"data":[{"id":"1","attributes":{"externalUrl":"https://publisher.example/chapter"}},{"id":%q,"attributes":{"title":"A","pages":1},"relationships":[{"type":"manga","attributes":{"title":{"en":"Book"}}}]}],"total":10}`, chapter)
		case "/chapter/" + chapter:
			fmt.Fprintf(w, `{"data":{"id":%q,"attributes":{"title":"A","pages":1,"chapter":"1"},"relationships":[{"type":"manga","attributes":{"title":{"en":"Book"}}}]}}`, chapter)
		case "/at-home/server/" + chapter:
			fmt.Fprintf(w, `{"baseUrl":%q,"chapter":{"hash":"abc","data":["full.jpg"],"dataSaver":["small.jpg"]}}`, s.URL)
		default:
			t.Errorf("unexpected path %v", r.URL)
			http.NotFound(w, r)
		}
	}))
	defer s.Close()
	c := &Client{MangaDexBase: s.URL, HTTP: s.Client()}
	ctx := context.Background()
	res, err := c.BrowseMangaDex(ctx, "test & cat", opts)
	if err != nil || len(res.Comics) != 1 || res.NextOffset != 4 {
		t.Fatalf("search %+v %v", res, err)
	}
	res, err = c.BrowseMangaDex(ctx, res.Comics[0].URL, opts)
	if err != nil || len(res.Chapters) != 2 || res.NextOffset != 5 || res.Chapters[0].UnavailableReason == "" || res.Title != "Book" {
		t.Fatalf("chapters %+v %v", res, err)
	}
	res, err = c.BrowseMangaDex(ctx, res.Chapters[1].URL, opts)
	if err != nil || len(res.Pages) != 1 || !strings.HasSuffix(res.Pages[0].URL, "/data-saver/abc/small.jpg") || res.MangaDexChapterID != chapter ||
		res.WorkTitle != "Book" || res.ChapterTitle != "Ch.1 A" {
		t.Fatalf("chapter pages %+v %v", res, err)
	}
}

func TestCatalogRejectsUnsupportedDocumentsAndFiltersNonImageReadingOrder(t *testing.T) {
	if _, err := parseOPDSAtom("https://books.example", []byte(`<html><body>Sign in</body></html>`)); err == nil {
		t.Fatal("login form presented as an empty library")
	}
	if _, err := parseJSONManifest("https://books.example", []byte(`{"metadata":{"title":"Text Book"},"readingOrder":[{"href":"ch1.xhtml","type":"application/xhtml+xml"}]}`), nil); err == nil {
		t.Fatal("ebook markup exposed as an image")
	}
	res, err := parseJSONManifest("https://books.example/read/manifest", []byte(`{"metadata":{"title":{"en":"Comic"}},"readingOrder":[{"href":"10.jpg","type":"image/jpeg"},"1.png"]}`), nil)
	if err != nil || len(res.Pages) != 2 || res.Title != "Comic" || res.Pages[0].URL != "https://books.example/read/10.jpg" || res.Pages[1].URL != "https://books.example/read/1.png" {
		t.Fatalf("reading order: %+v err=%v", res, err)
	}
}

func TestCatalogAcquiresSupportedFormatAndKeepsNavigation(t *testing.T) {
	raw := []byte(`<feed xmlns="http://www.w3.org/2005/Atom" xml:base="books/">
	<title>Shelf</title><link rel="next" href="?p=2"/>
	<entry><title>Browse series</title><link rel="subsection" type="application/atom+xml" href="series"/></entry>
	<entry xml:base="issue/"><title>Issue 1</title>
	<link rel="http://opds-spec.org/acquisition" type="application/epub+zip" href="issue.epub"/>
	<link rel="http://opds-spec.org/acquisition/open-access" type="application/vnd.comicbook+zip" href="download"/></entry>
	<entry><title>PDF only</title><link rel="http://opds-spec.org/acquisition" type="application/pdf" href="only.pdf"/></entry>
	</feed>`)
	result, err := parseOPDSAtom("https://library.example/opds/root", raw)
	if err != nil || len(result.Comics) != 1 || len(result.Chapters) != 2 {
		t.Fatalf("mixed feed lost items: %+v err=%v", result, err)
	}
	if result.NextURL != "https://library.example/opds/books/?p=2" ||
		result.Comics[0].URL != "https://library.example/opds/books/series" ||
		result.Chapters[0].ArchiveURL != "https://library.example/opds/books/issue/download" ||
		result.Chapters[1].ArchiveURL != "" {
		t.Fatalf("wrong catalog actions: %+v", result)
	}
}

func TestMultiComicManifestRetainsEmbeddedChaptersWithoutReturningRequestHeaders(t *testing.T) {
	raw := []byte(`{"comics":[{"title":"A","chapters":[{"title":"1","pages":["a.png"]}]},{"title":"B","chapters":[{"title":"2","archive_url":"b.cbz"}]}]}`)
	result, err := parseJSONManifest("https://library.example/catalog/list", raw, map[string]string{"Authorization": "private-fixture"})
	if err != nil {
		t.Fatal(err)
	}
	data, _ := json.Marshal(result)
	if !strings.Contains(string(data), "https://library.example/catalog/a.png") ||
		!strings.Contains(string(data), "https://library.example/catalog/b.cbz") ||
		strings.Contains(string(data), "private-fixture") {
		t.Fatalf("invalid nested manifest: %s", data)
	}
}

func TestCatalogRedirectResolvesPublicationLinksAgainstFinalDocument(t *testing.T) {
	s := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/opds" {
			http.Redirect(w, r, "/shelves/index.json", http.StatusFound)
			return
		}
		w.Header().Set("Content-Type", "application/opds+json")
		_, _ = w.Write([]byte(`{"metadata":{"title":"Books"},"navigation":[{"title":"Shelf","href":"series","type":"application/opds+json"}],"publications":[{"metadata":{"title":"Book"},"links":[{"rel":"http://opds-spec.org/acquisition","href":"book.cbz","type":"application/vnd.comicbook+zip"}]}],"links":[{"rel":"next","href":"?page=2"}]}`))
	}))
	defer s.Close()
	result, err := (&Client{HTTP: s.Client()}).BrowseOPDSOrJSON(context.Background(), s.URL+"/opds", nil)
	if err != nil || len(result.Comics) != 1 || len(result.Chapters) != 1 || result.Comics[0].URL != s.URL+"/shelves/series" ||
		result.Chapters[0].ArchiveURL != s.URL+"/shelves/book.cbz" || result.NextURL != s.URL+"/shelves/index.json?page=2" {
		t.Fatalf("redirected OPDS 2: %+v err=%v", result, err)
	}
}
