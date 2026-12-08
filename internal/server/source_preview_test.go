package server

import (
	"bytes"
	"encoding/json"
	"image"
	"image/color"
	"image/png"
	"net/http"
	"net/http/httptest"
	"testing"

	"prism-t/internal/store"
)

func TestSourcePreviewReadsTheRegisteredPageBeforeImport(t *testing.T) {
	s, cfg, cleanup := newSetupTestServer(t, "preview-test")
	defer cleanup()
	src := image.NewNRGBA(image.Rect(0, 0, 1024, 256))
	want := color.NRGBA{R: 32, G: 121, B: 203, A: 255}
	for y := 0; y < 256; y++ {
		for x := 0; x < 1024; x++ {
			src.SetNRGBA(x, y, want)
		}
	}
	var original bytes.Buffer
	if err := png.Encode(&original, src); err != nil {
		t.Fatal(err)
	}
	site := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Authorization") != "Bearer private-shelf" || r.Header.Get("Referer") != "https://reader.example/ch1" {
			http.Error(w, "catalog session required", 403)
			return
		}
		w.Header().Set("Content-Type", "image/png")
		w.Write(original.Bytes())
	}))
	defer site.Close()
	cs, err := s.store.CreateComicSource(t.Context(), store.ComicSource{Name: "books", Kind: "opds", BaseURL: site.URL, Headers: map[string]string{"Authorization": "Bearer private-shelf"}})
	if err != nil {
		t.Fatal(err)
	}
	data, _ := json.Marshal(map[string]any{"source_id": cs.ID, "page": map[string]any{"url": site.URL + "/image", "headers": map[string]string{"Referer": "https://reader.example/ch1"}}})
	call := func(token string) *httptest.ResponseRecorder {
		w := httptest.NewRecorder()
		r := httptest.NewRequest("POST", "/api/v1/sources/preview", bytes.NewReader(data))
		if token != "" {
			r.Header.Set("X-Prism-Token", token)
		}
		s.Handler().ServeHTTP(w, r)
		return w
	}
	if w := call(""); w.Code != 401 {
		t.Fatalf("unexpected status without token %d", w.Code)
	}
	w := call(cfg.AdminToken)
	if w.Code != 200 || w.Header().Get("Content-Type") != "image/png" {
		t.Fatalf("preview failed: %d %s", w.Code, w.Body.String())
	}
	im, err := png.Decode(w.Body)
	if err != nil {
		t.Fatal(err)
	}
	if im.Bounds().Size() != image.Pt(512, 128) || color.NRGBAModel.Convert(im.At(256, 64)) != want {
		t.Fatal("preview does not depict the selected page")
	}
}
