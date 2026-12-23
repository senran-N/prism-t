package narrative

import (
	"testing"

	"prism-t/internal/dom"
)

func TestDetectSourceLanguage(t *testing.T) {
	cases := []struct {
		name     string
		text     string
		wantCode string
		minConf  float64
	}{
		{"japanese_mixed", "お前、本当にそれでいいのか！？", "ja", 0.85},
		{"japanese_katakana_sfx", "ドゴォォォン！！", "ja", 0.85},
		{"korean_webtoon", "잠깐만요, 여기서 뭐 하시는 거예요?", "ko", 0.85},
		{"chinese_simplified", "这件事情绝对不能让他们知道。", "zh-Hans", 0.80},
		{"chinese_traditional", "這件事情絕對不能讓他們知道。", "zh-Hant", 0.80},
		{"english_comic", "Wait a second, you are not going to believe what happened here!", "en", 0.70},
		{"spanish", "¿Por qué no me dijiste que estaban aquí todos los días?", "es", 0.75},
		{"french", "Mais qu'est-ce que vous faites ici dans cette maison ?", "fr", 0.75},
		{"german", "Das ist nicht möglich, wir müssen sofort zurück!", "de", 0.75},
		{"portuguese", "Não posso acreditar que você fez isso também!", "pt", 0.75},
		{"russian", "Подожди, что здесь вообще происходит?", "ru", 0.80},
		{"arabic", "انتظر لحظة، ماذا يحدث هنا؟", "ar", 0.80},
		{"thai", "เดี๋ยวก่อน ที่นี่เกิดอะไรขึ้นกันแน่", "th", 0.85},
		{"vietnamese", "Khoan đã, chuyện gì đang xảy ra ở đây vậy?", "vi", 0.80},
		{"empty", "   ", "und", 0.0},
		{"punctuation_only", "!!! ??? 12345", "und", 0.0},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got := DetectSourceLanguage(tc.text)
			if got.Code != tc.wantCode {
				t.Fatalf("DetectSourceLanguage(%q) = %+v, want code %q", tc.text, got, tc.wantCode)
			}
			if got.Confidence < tc.minConf {
				t.Fatalf("DetectSourceLanguage(%q) confidence=%.2f < %.2f", tc.text, got.Confidence, tc.minConf)
			}
		})
	}
}

func TestDetectPageSourceLanguageSkipsKeepOriginal(t *testing.T) {
	nodes := []dom.TextNode{
		{ID: "n1", SourceText: "UNIT 01", KeepOriginal: true},
		{ID: "n2", SourceText: "おい、待てよ！"},
		{ID: "n3", SourceText: "逃がすか！"},
	}
	got := DetectPageSourceLanguage(nodes)
	if got.Code != "ja" {
		t.Fatalf("expected ja, got %+v", got)
	}
}
