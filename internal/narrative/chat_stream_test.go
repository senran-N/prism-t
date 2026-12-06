package narrative

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"reflect"
	"strings"
	"sync"
	"testing"
	"testing/iotest"

	"prism-t/internal/config"
)

func streamEvent(delta map[string]string, finish any) string {
	data, _ := json.Marshal(map[string]any{"choices": []any{map[string]any{
		"index": 0, "delta": delta, "finish_reason": finish,
	}}})
	return fmt.Sprintf("data: %s\r\n\r\n", data)
}

func TestChatStreamReassemblesNativeUnicodeWithoutReasoningOrTruncation(t *testing.T) {
	want := `{"source":"×××君、ッ！","target":"完整译文"}`
	stream := ": keepalive\r\n\r\n" +
		streamEvent(map[string]string{"reasoning_content": "not a source or translation"}, nil) +
		streamEvent(map[string]string{"content": want[:10]}, nil) +
		streamEvent(map[string]string{"content": want[10:]}, nil) +
		streamEvent(nil, "stop") + "data: {\"choices\":[]}\r\n\r\ndata: [DONE]\r\n\r\n"
	first := 0
	got, err := readChatCompletionStream(iotest.OneByteReader(strings.NewReader(stream)), func() { first++ })
	if err != nil || got.Content != want || got.FinishReason != "stop" || first != 1 {
		t.Fatalf("stream changed source bytes or mixed reasoning into answer: %+v, %v, first=%d", got, err, first)
	}
	// Dense-page JSON may exceed bufio.Scanner's default token size.
	large := strings.Repeat("字", 40000)
	got, err = readChatCompletionStream(strings.NewReader(streamEvent(map[string]string{"content": large}, "stop")+"data: [DONE]\n\n"), nil)
	if err != nil || got.Content != large {
		t.Fatalf("dense answer truncated: bytes=%d, %v", len(got.Content), err)
	}
}

func TestChatStreamNeverAcceptsPartialOrRefusedAnswers(t *testing.T) {
	answer := streamEvent(map[string]string{"content": `{"valid_json":true}`}, nil)
	for name, stream := range map[string]string{
		"eof_after_parseable_json": answer,
		"eof_after_stop":           answer + streamEvent(nil, "stop"),
		"done_without_stop":        answer + "data: [DONE]\n\n",
		"length":                   answer + streamEvent(nil, "length") + "data: [DONE]\n\n",
		"filter":                   answer + streamEvent(nil, "content_filter") + "data: [DONE]\n\n",
		"refusal":                  streamEvent(map[string]string{"refusal": "refused"}, "stop") + "data: [DONE]\n\n",
		"upstream":                 "data: {\"error\":{\"message\":\"overloaded\"}}\n\n",
		"malformed":                "data: not-json\n\n",
		"empty":                    streamEvent(nil, "stop") + "data: [DONE]\n\n",
		"content_after_stop":       answer + streamEvent(nil, "stop") + streamEvent(map[string]string{"content": "extra"}, nil) + "data: [DONE]\n\n",
	} {
		t.Run(name, func(t *testing.T) {
			if _, err := readChatCompletionStream(strings.NewReader(stream), nil); err == nil {
				t.Fatal("an incomplete/refused stream became an accepted answer")
			}
		})
	}
}

func TestTranslationShrinksBatchAndRetriesInterruptedStream(t *testing.T) {
	var mu sync.Mutex
	var counts []int
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var payload struct {
			Messages []struct{ Content string }
		}
		if err := json.NewDecoder(r.Body).Decode(&payload); err != nil || len(payload.Messages) != 2 {
			t.Errorf("bad request: %v", err)
			http.Error(w, "bad request", http.StatusBadRequest)
			return
		}
		var user struct {
			Nodes []struct {
				Badge int `json:"badge"`
			} `json:"nodes"`
		}
		if err := json.Unmarshal([]byte(payload.Messages[1].Content), &user); err != nil || len(user.Nodes) == 0 {
			t.Errorf("bad user payload: %v", err)
			http.Error(w, "bad user payload", http.StatusBadRequest)
			return
		}
		mu.Lock()
		counts = append(counts, len(user.Nodes))
		call := len(counts)
		mu.Unlock()
		if len(user.Nodes) > 1 {
			fmt.Fprint(w, streamEvent(map[string]string{"content": "{\"turns\":"}, "length"))
			return
		}
		if call == 2 {
			fmt.Fprint(w, streamEvent(map[string]string{"content": "{\"turns\":"}, nil))
			return
		}
		text := "第一句译文"
		if user.Nodes[0].Badge == 2 {
			text = "第二句译文"
		}
		writeChatStream(w, fmt.Sprintf(`{"turns":[{"badge":%d,"intent":"ok","target_segments":[%q],"rubies":[]}]}`, user.Nodes[0].Badge, text))
	}))
	defer server.Close()
	backend := &OpenAICompatibleBackend{baseURL: server.URL, httpClient: server.Client(), diagnosticsPath: t.TempDir()}
	compiler := NewCompilerWithBackend(config.Config{}, backend)
	reqs := []NodeTranslationRequest{{ID: "a", SourceText: "first"}, {ID: "b", SourceText: "second"}}
	scriptNodes := []ScriptNodeInput{
		{Index: 1, ID: "a", Role: "dialogue", SourceText: "first"},
		{Index: 2, ID: "b", Role: "dialogue", SourceText: "second"},
	}
	got, err := compiler.localizeScriptComplete(context.Background(), backend, "zh-CN", ScriptLocalizationInput{TargetLanguage: "zh-CN", PageScript: scriptNodes}, reqs, scriptNodes, nil)
	if err != nil || len(got) != 2 || got["a"].TargetText == "" || got["b"].TargetText == "" {
		t.Fatalf("failed to recover the whole translation: %+v, %v", got, err)
	}
	mu.Lock()
	defer mu.Unlock()
	if !reflect.DeepEqual(counts, []int{2, 1, 1, 1}) {
		t.Fatalf("unexpected request sizes: %v", counts)
	}
}
