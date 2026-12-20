package source

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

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
