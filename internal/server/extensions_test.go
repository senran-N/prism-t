package server

import (
	"archive/zip"
	"bytes"
	"encoding/json"
	"fmt"
	"image/png"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"golang.org/x/image/font/gofont/goregular"
	"prism-t/internal/source"
	"prism-t/internal/store"
)

func TestStudioFontImport(t *testing.T) {
	s, cfg, close := newSetupTestServer(t, "font-test")
	defer close()
	upload := func(data []byte, auth bool) *httptest.ResponseRecorder {
		var b bytes.Buffer
		m := multipart.NewWriter(&b)
		f, _ := m.CreateFormFile("font", "../../test.ttf")
		f.Write(data)
		m.Close()
		req := httptest.NewRequest("POST", "/api/v1/fonts", &b)
		req.Header.Set("Content-Type", m.FormDataContentType())
		if auth {
			req.Header.Set("X-Prism-Token", cfg.AdminToken)
		}
		w := httptest.NewRecorder()
		s.Handler().ServeHTTP(w, req)
		return w
	}
	if upload(goregular.TTF, false).Code != 401 || upload([]byte("text"), true).Code != 400 {
		t.Fatal("unsafe font accepted")
	}
	var font studioFont
	for range 2 {
		w := upload(goregular.TTF, true)
		if w.Code != 200 || json.Unmarshal(w.Body.Bytes(), &font) != nil || len(font.ID) != 64 || font.Name == "" {
			t.Fatal(w.Body.String())
		}
	}
	stored, e := os.ReadFile(filepath.Join(cfg.DataDir, "fonts", font.ID+".font"))
	if e != nil || !bytes.Equal(stored, goregular.TTF) {
		t.Fatal(e)
	}
	r := httptest.NewRequest("GET", "/api/v1/fonts", nil)
	r.Header.Set("X-Prism-Token", cfg.AdminToken)
	w := httptest.NewRecorder()
	s.Handler().ServeHTTP(w, r)
	var list []studioFont
	if json.Unmarshal(w.Body.Bytes(), &list) != nil || len(list) != 1 || list[0] != font {
		t.Fatal(w.Body.String())
	}
}

func TestJSSourceInstallSearchAndRead(t *testing.T) {
	s, cfg, close := newSetupTestServer(t, "plugin-test")
	defer close()
	original := makeSmallPNG(817, 1012)
	upstream := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Authorization") != "" {
			t.Error("admin headers leaked")
		}
		switch r.URL.Path {
		case "/api":
			fmt.Fprint(w, `{"book":"第 1 册"}`)
		case "/p.png":
			w.Write(original)
		default:
			http.NotFound(w, r)
		}
	}))
	defer upstream.Close()
	s.srcClient = &source.Client{HTTP: upstream.Client()}
	call := func(method, path, body string) *httptest.ResponseRecorder {
		req := httptest.NewRequest(method, "/api/v1/sources"+path, strings.NewReader(body))
		req.Header.Set("X-Prism-Token", cfg.AdminToken)
		w := httptest.NewRecorder()
		s.Handler().ServeHTTP(w, req)
		return w
	}
	script := "// @name JS 漫画\n// @profile manga_rtl\n// @origin " + upstream.URL + `
const source = {
 home(_,api) {return {comics:[{id:'b',title:api.json('/api').book,cover:'/p.png'}]};},
 search({query,offset}) {return {comics:[{id:'b',title:query+offset}],next_offset:offset+5};},
 chapters({id}) {return {chapters:[{id:id+'1', title:'第一话'}]};},
 pages({id}) {if(id!=='b1') throw Error('wrong chapter');return {pages:['/p.png']};}
};`
	if w := call("POST", "/plugins?inspect=1", script+"\nthrow Error('should not run');"); w.Code != 200 || !strings.Contains(w.Body.String(), upstream.URL) || strings.Contains(w.Body.String(), "const source") {
		t.Fatal(w.Code, w.Body.String())
	}
	if w := call("POST", "/plugins", script+"\ninvalid syntax!"); w.Code != 400 {
		t.Fatal(w.Code, w.Body.String())
	}
	w := call("POST", "/plugins", script)
	var saved store.ComicSource
	if w.Code != 200 || json.Unmarshal(w.Body.Bytes(), &saved) != nil || saved.Kind != "plugin" || strings.Contains(w.Body.String(), "const source") {
		t.Fatal(w.Code, w.Body.String())
	}
	id := saved.ID
	probe := func(action, item string) source.BrowseResult {
		w := call("POST", "/probe", fmt.Sprintf(`{"source_id":%d,"action":%q,"id":%q,"query":"测试","offset":2}`, id, action, item))
		var res source.BrowseResult
		if w.Code != 200 || json.Unmarshal(w.Body.Bytes(), &res) != nil {
			t.Fatal(w.Code, w.Body.String())
		}
		return res
	}
	if r := probe("search", ""); r.NextOffset != 7 || r.Comics[0].Title != "测试2" {
		t.Fatal(r)
	}
	book := probe("home", "").Comics[0]
	if book.Title != "第 1 册" || book.CoverURL != upstream.URL+"/p.png" {
		t.Fatal(book)
	}
	chapter := probe("chapters", book.ID).Chapters[0]
	page := probe("pages", chapter.ID).Pages[0]
	body, _ := json.Marshal(map[string]any{"page": page, "source_id": id})
	read := call("POST", "/read", string(body))
	im, e := png.DecodeConfig(read.Body)
	if read.Code != 200 || e != nil || im.Width != 817 || im.Height != 1012 {
		t.Fatal(read.Code, e, im)
	}
	if call("DELETE", fmt.Sprintf("/%d", id), "").Code != 200 {
		t.Fatal("delete")
	}
	if call("POST", "/probe", fmt.Sprintf(`{"source_id":%d}`, id)).Code != 404 {
		t.Fatal("deleted source is still active")
	}
}

func TestReaderBooksLazyNaturalOrderAndClose(t *testing.T) {
	s, cfg, finish := newSetupTestServer(t, "reader-test")
	defer finish()
	var buf bytes.Buffer
	z := zip.NewWriter(&buf)
	for _, item := range []struct {
		name  string
		width int
	}{{"10.png", 10}, {"2.png", 2}, {".hidden.png", 42}} {
		f, e := z.Create(item.name)
		if e != nil {
			t.Fatal(e)
		}
		f.Write(makeSmallPNG(item.width, 30))
	}
	if err := z.Close(); err != nil {
		t.Fatal(err)
	}
	upstream := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.Write(buf.Bytes()) }))
	defer upstream.Close()
	s.srcClient = &source.Client{HTTP: upstream.Client()}
	const path = "/api/v1/reader/books"
	do := func(r *http.Request) *httptest.ResponseRecorder {
		r.Header.Set("X-Prism-Token", cfg.AdminToken)
		w := httptest.NewRecorder()
		s.Handler().ServeHTTP(w, r)
		return w
	}
	for _, remote := range []bool{false, true} {
		var req *http.Request
		if remote {
			req = httptest.NewRequest("POST", path, strings.NewReader(fmt.Sprintf(`{"archive_url":%q}`, upstream.URL+"/archive.cbz")))
		} else {
			var body bytes.Buffer
			m := multipart.NewWriter(&body)
			p, _ := m.CreateFormFile("files", "abc.cbz")
			p.Write(buf.Bytes())
			m.Close()
			req = httptest.NewRequest("POST", path, &body)
			req.Header.Set("Content-Type", m.FormDataContentType())
		}
		w := do(req)
		var meta struct {
			ID, Digest string
			Count      int
		}
		if w.Code != 200 || json.Unmarshal(w.Body.Bytes(), &meta) != nil || meta.Count != 2 || len(meta.Digest) != 64 || meta.ID == "" {
			t.Fatal(w.Code, w.Body.String())
		}
		base := path + "/" + meta.ID
		for i, width := range []int{2, 10} {
			res := do(httptest.NewRequest("GET", fmt.Sprintf("%s/%d", base, i), nil))
			im, e := png.DecodeConfig(res.Body)
			if res.Code != 200 || e != nil || im.Width != width {
				t.Fatal(res.Code, e, im)
			}
		}
		if do(httptest.NewRequest("DELETE", base, nil)).Code != 204 || do(httptest.NewRequest("GET", base+"/0", nil)).Code != 404 || s.books.bytes != 0 {
			t.Fatal("book not released")
		}
	}
}
