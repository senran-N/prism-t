package narrative

import (
	"strings"
	"testing"
)

func TestTranslationStyleNormalizationAndDirectives(t *testing.T) {
	if got, err := NormalizeTranslationStyle(""); err != nil || got != "natural" {
		t.Fatalf("empty style should default to natural, got %q %v", got, err)
	}
	for _, preset := range BuiltinTranslationStyles() {
		norm, err := NormalizeTranslationStyle(strings.ToUpper(preset.ID))
		if err != nil || norm != preset.ID {
			t.Fatalf("preset %q failed normalization: %q %v", preset.ID, norm, err)
		}
		if preset.ID != "natural" {
			if dir := styleDirective(preset.ID, "zh-CN"); dir == "" {
				t.Fatalf("missing Chinese directive for %q", preset.ID)
			}
			if dir := styleDirective(preset.ID, "en"); dir == "" {
				t.Fatalf("missing English directive for %q", preset.ID)
			}
		}
	}
	if _, err := NormalizeTranslationStyle("pirate"); err == nil {
		t.Fatal("expected error for unsupported style")
	}
}

func TestLocalizationPromptIncludesStyleContextAndSourceLang(t *testing.T) {
	zhPrompt := localizationPrompt("zh-CN", ScriptLocalizationInput{
		SourceLanguage:     "ko",
		TargetLanguage:     "zh-CN",
		TranslationStyle:   "concise",
		TranslationContext: "武侠奇幻，保留招式意境",
	})
	for _, want := range []string{"检测到的源语言：ko", "精炼紧凑", "武侠奇幻，保留招式意境"} {
		if !strings.Contains(zhPrompt, want) {
			t.Fatalf("zh prompt missing %q:\n%s", want, zhPrompt)
		}
	}

	enPrompt := localizationPrompt("en", ScriptLocalizationInput{
		SourceLanguage:     "ja",
		TargetLanguage:     "en",
		TranslationStyle:   "literary",
		TranslationContext: "Historical samurai drama",
	})
	for _, want := range []string{"Detected source language: ja", "Translation style (literary)", "Historical samurai drama"} {
		if !strings.Contains(enPrompt, want) {
			t.Fatalf("en prompt missing %q:\n%s", want, enPrompt)
		}
	}
}

func TestPlaceholderPreservationFidelity(t *testing.T) {
	if issue := placeholderPreservationIssue("Hello {name}, you have %d new items in {{folder}}.", "你好 {name}，你在 {{folder}} 有 %d 条新消息。"); issue != "" {
		t.Fatalf("valid placeholders flagged: %s", issue)
	}
	if issue := placeholderPreservationIssue("Save 100% today! 50% off!", "今天立省 100%！五折 50% 优惠！"); issue != "" {
		t.Fatalf("percentages should not be treated as printf placeholders: %s", issue)
	}
	if issue := placeholderPreservationIssue("Welcome, {username}!", "欢迎回来！"); issue == "" || !strings.Contains(issue, "{username}") {
		t.Fatalf("expected missing placeholder error, got %q", issue)
	}
	if issue := placeholderPreservationIssue("Count: %d", "数量：%s"); issue == "" || !strings.Contains(issue, "%d") {
		t.Fatalf("expected mismatched printf placeholder error, got %q", issue)
	}
}
