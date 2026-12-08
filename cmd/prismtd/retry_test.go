package main

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"image"
	"image/color"
	"image/png"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"reflect"
	"testing"

	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/store"
)

func TestRetryWorkKeepsNarrativeOrderAndEveryExport(t *testing.T) {
	dbPath := filepath.Join(t.TempDir(), "work.db")
	st, err := store.Open(dbPath)
	if err != nil {
		t.Fatal(err)
	}
	ctx := context.Background()
	work, err := st.EnsureWork(ctx, "order", "en", "zh-CN", "comic_ltr")
	if err != nil {
		t.Fatal(err)
	}
	// Creation/completion order differs from chapter and page narrative order.
	for _, p := range []struct {
		chapter, name string
		index, value  int
	}{
		{"Chapter 2", "001.png", 0, 3},
		{"Chapter 1", "002.png", 1, 2},
		{"Chapter 1", "001.png", 0, 1},
	} {
		im := image.NewNRGBA(image.Rect(0, 0, 1, 1))
		im.SetNRGBA(0, 0, color.NRGBA{R: uint8(p.value), A: 255})
		var b bytes.Buffer
		png.Encode(&b, im)
		_, err = st.SavePage(ctx, work.ID, p.chapter, p.index, p.name, p.name, dom.PageDOM{Width: 1, Height: 1}, b.Bytes(), b.Bytes(), "translated")
		if err != nil {
			t.Fatal(err)
		}
	}
	st.Close()
	var order []uint8
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/health" {
			json.NewEncoder(w).Encode(map[string]string{"status": "ok"})
			return
		}
		if r.URL.Path != "/v1/render" {
			t.Error("completed translations must not contact the model or repeat analysis")
			http.Error(w, "unexpected request", 500)
			return
		}
		var request engine.RenderRequest
		json.NewDecoder(r.Body).Decode(&request)
		raw, _ := base64.StdEncoding.DecodeString(request.RawImagePNGB64)
		im, err := png.Decode(bytes.NewReader(raw))
		if err != nil {
			t.Error(err)
			return
		}
		red, _, _, _ := im.At(0, 0).RGBA()
		order = append(order, uint8(red/257))
		json.NewEncoder(w).Encode(engine.RenderResponse{DOM: request.DOM, CompositePNGB64: request.RawImagePNGB64})
	}))
	defer server.Close()
	t.Setenv("PRISM_T_ENGINE_URL", server.URL)
	settingsDir := t.TempDir()
	t.Setenv("PRISM_T_DATA_DIR", settingsDir)
	t.Setenv("PRISM_T_LLM_BASE_URL", "")
	t.Setenv("PRISM_T_LLM_API_KEY", "")
	if err := os.WriteFile(filepath.Join(settingsDir, "settings.json"),
		[]byte(`{"llm_base_url":"`+server.URL+`","llm_api_key":"test"}`), 0o600); err != nil {
		t.Fatal(err)
	}
	out := t.TempDir()
	if err := runRetry([]string{"--work-id", "1", "--db", dbPath, "--out", out, "--psd"}); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(order, []uint8{1, 2, 3}) {
		t.Fatalf("wrong narrative order: %v", order)
	}
	for _, name := range []string{"000001_001.png", "000001_001.psd", "000002_002.png", "000002_002.psd", "000003_001.png", "000003_001.psd"} {
		if _, err := os.Stat(filepath.Join(out, name)); err != nil {
			t.Fatalf("missing export %s: %v", name, err)
		}
	}
}

func TestRetryRequiresExactlyOneStoredScope(t *testing.T) {
	for _, args := range [][]string{{"--out", "unused"}, {"--page-id", "1", "--work-id", "1", "--out", "unused"}} {
		if err := runRetry(args); err == nil {
			t.Fatal("ambiguous or absent retry scope was accepted")
		}
	}
}

func TestStreamFailureLogReflectsRecoveredPages(t *testing.T) {
	root := t.TempDir()
	in, out := filepath.Join(root, "input"), filepath.Join(root, "output")
	if err := os.Mkdir(in, 0o755); err != nil {
		t.Fatal(err)
	}
	var raster bytes.Buffer
	if err := png.Encode(&raster, image.NewRGBA(image.Rect(0, 0, 2, 2))); err != nil {
		t.Fatal(err)
	}
	first, second := filepath.Join(in, "001.png"), filepath.Join(in, "002.png")
	if err := os.WriteFile(first, raster.Bytes(), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(second, []byte("invalid PNG"), 0o644); err != nil {
		t.Fatal(err)
	}
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/health":
			json.NewEncoder(w).Encode(map[string]string{"status": "ok"})
		case "/v1/analyze":
			json.NewEncoder(w).Encode(engine.AnalyzeResponse{
				DOM:                dom.PageDOM{Width: 2, Height: 2, FormatProfile: "comic_ltr"},
				CleanPreviewPNGB64: base64.StdEncoding.EncodeToString(raster.Bytes()),
			})
		default:
			t.Errorf("unexpected request: %s", r.URL.Path)
			http.Error(w, "unexpected request", http.StatusInternalServerError)
		}
	}))
	defer server.Close()
	args := []string{"--in", in, "--out", out, "--db", filepath.Join(root, "work.db"), "--engine-url", server.URL, "--profile", "comic_ltr", "--resume", "--continue-on-error", "--analyze-only"}
	if err := runTranslate(args); err == nil {
		t.Fatal("corrupt input did not fail the batch")
	}
	logPath := filepath.Join(out, "_failed_pages.jsonl")
	logData, err := os.ReadFile(logPath)
	var failure struct {
		Filename string `json:"filename"`
		Index    int    `json:"index"`
	}
	if err != nil || json.Unmarshal(logData, &failure) != nil || failure.Filename != "002.png" || failure.Index != 1 {
		t.Fatalf("unexpected first-run failure log: %q, %v", logData, err)
	}
	if err := os.WriteFile(second, raster.Bytes(), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := runTranslate(args); err != nil {
		t.Fatalf("resume after repairing the input: %v", err)
	}
	if logData, err := os.ReadFile(logPath); err != nil || len(logData) != 0 {
		t.Fatalf("successful resume retained stale failures: %q, %v", logData, err)
	}
	for _, name := range []string{"001.png", "002.png"} {
		if png, err := os.ReadFile(filepath.Join(out, name)); err != nil || !bytes.Equal(png, raster.Bytes()) {
			t.Fatalf("missing completed output %s: %v", name, err)
		}
	}
}

func TestExportDoesNotReplaceArchiveWhenAPageIsPending(t *testing.T) {
	ctx := context.Background()
	root := t.TempDir()
	dbPath := filepath.Join(root, "pending.db")
	st, err := store.Open(dbPath)
	if err != nil {
		t.Fatal(err)
	}
	work, err := st.EnsureWork(ctx, "pending", "ja", "zh-CN", "manga_rtl")
	if err != nil {
		t.Fatal(err)
	}
	if _, err = st.SavePage(ctx, work.ID, "1", 0, "001.png", "pending", dom.PageDOM{}, []byte{1}, []byte{2}, "translation_pending"); err != nil {
		t.Fatal(err)
	}
	if err := st.Close(); err != nil {
		t.Fatal(err)
	}
	destination := filepath.Join(root, "work.cbz")
	previous := []byte("previous export")
	if err := os.WriteFile(destination, previous, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := runExport([]string{"--work-id", "1", "--db", dbPath, "--out", destination}); err == nil {
		t.Fatal("pending analysis preview was archived as a translated page")
	}
	data, err := os.ReadFile(destination)
	if err != nil || !bytes.Equal(data, previous) {
		t.Fatalf("existing output was altered: %q, %v", data, err)
	}
}
