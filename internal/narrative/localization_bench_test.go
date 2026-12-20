package narrative

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
)

// Measure local preparation and handling of a split page, including visual audit.
// No external endpoint, model inference, OCR or chapter planning is involved.
func BenchmarkSplitPageLocalization(b *testing.B) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Messages []struct{ Content json.RawMessage }
		}
		var parts []struct{ Text string }
		var input struct{ Nodes []struct{ Badge int } }
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			b.Error(err)
			return
		}
		if err := json.Unmarshal(req.Messages[1].Content, &parts); err != nil {
			b.Error(err)
			return
		}
		if err := json.Unmarshal([]byte(parts[0].Text), &input); err != nil {
			b.Error(err)
			return
		}
		var turns []map[string]any
		for _, n := range input.Nodes {
			turns = append(turns, map[string]any{"badge": n.Badge, "target_segments": []string{fmt.Sprintf("第%d句。", n.Badge)}})
		}
		body, _ := json.Marshal(map[string]any{"turns": turns})
		writeChatStream(w, string(body))
	}))
	defer server.Close()
	backend := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: b.TempDir()}
	compiler := NewCompilerWithBackend(config.Config{LLMVision: true, LLMVisionAudit: true, LLMBatchSize: 4}, backend)
	ctx := WithPageCompileOptions(context.Background(), PageCompileOptions{AlreadyPerceived: true, SkipChapterPlan: true})
	png := makeBlankVisionTestPNG(1400, 2000)
	b.ReportAllocs()
	for b.Loop() {
		page := dom.PageDOM{}
		for i := range 12 {
			page.Nodes = append(page.Nodes, dom.TextNode{ID: fmt.Sprintf("line-%d", i), ReadingOrder: i, BBox: []int{100 + 300*(i%4), 200 + 500*(i/4), 120, 180}, SourceText: fmt.Sprintf("Line %d.", i+1), BubbleKind: "speech_oval"})
		}
		if err := compiler.CompilePageTranslations(ctx, nil, 0, "", 0, "zh-CN", &page, png); err != nil {
			b.Fatal(err)
		}
	}
}
