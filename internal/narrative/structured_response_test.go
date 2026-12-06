package narrative

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func writeChatStream(w http.ResponseWriter, content string) {
	w.Header().Set("Content-Type", "text/event-stream")
	chunk, _ := json.Marshal(map[string]any{"choices": []any{map[string]any{
		"index": 0, "delta": map[string]string{"content": content}, "finish_reason": "stop",
	}}})
	fmt.Fprintf(w, "data: %s\n\ndata: [DONE]\n\n", chunk)
}

func TestBackendRequestsExactStructuredContract(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var request struct {
			Stream         bool            `json:"stream"`
			Messages       json.RawMessage `json:"messages"`
			ResponseFormat struct {
				Type       string `json:"type"`
				JSONSchema struct {
					Name   string         `json:"name"`
					Strict bool           `json:"strict"`
					Schema map[string]any `json:"schema"`
				} `json:"json_schema"`
			} `json:"response_format"`
		}
		if err := json.NewDecoder(r.Body).Decode(&request); err != nil {
			t.Error(err)
		}
		format := request.ResponseFormat
		if !request.Stream {
			t.Error("structured completions must stream without weakening the schema")
		}
		if format.Type != "json_schema" || !format.JSONSchema.Strict || format.JSONSchema.Name != "comic_page_script_localization" {
			t.Errorf("unexpected response_format: %+v", format)
		}
		turns := format.JSONSchema.Schema["properties"].(map[string]any)["turns"].(map[string]any)
		if turns["type"] != "array" || turns["minItems"].(float64) != 1 || turns["maxItems"].(float64) != 1 {
			t.Errorf("schema must require ordered array matching exact batch length: %+v", turns)
		}
		fields := turns["items"].(map[string]any)["properties"].(map[string]any)
		if fields["target_segments"].(map[string]any)["type"] != "array" {
			t.Error("missing semantic line breaking contract")
		}
		if fields["target_text"] != nil {
			t.Error("redundant independently generated target_text returned to the wire contract")
		}
		writeChatStream(w, `{"turns":[{"badge":1,"intent":"语气自然","target_segments":["完整","\n译文"],"rubies":[]}]}`)
	}))
	defer server.Close()
	backend := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
	result, err := backend.LocalizeScript(context.Background(), "zh-CN", ScriptLocalizationInput{
		TargetLanguage: "zh-CN",
		Nodes:          []ScriptNodeInput{{Index: 1, ID: "requested", Role: "dialogue", SourceText: "source"}},
	})
	if err != nil || len(result) != 1 || strings.Join(result[0].TargetSegments, "") != "完整\n译文" || result[0].ID != "requested" {
		t.Fatalf("actual response was not decoded: %+v, %v", result, err)
	}
}

func TestWrongResponseEnvelopeAndDuplicateBadgeAreContractErrors(t *testing.T) {
	for _, body := range []string{
		`{"nodes":[{"id":"requested","target_text":"译文"}]}`,
		`{"turns":[{"badge":99,"intent":"wrong","target_segments":["译文"],"rubies":[]}]}`,
	} {
		server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
			writeChatStream(w, body)
		}))
		backend := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
		_, err := backend.LocalizeScript(context.Background(), "zh-CN", ScriptLocalizationInput{
			TargetLanguage: "zh-CN",
			Nodes:          []ScriptNodeInput{{Index: 1, ID: "requested", Role: "dialogue", SourceText: "source"}},
		})
		server.Close()
		if err == nil {
			t.Fatalf("invalid payload must fail explicitly: %s", body)
		}
	}
}
