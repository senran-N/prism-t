package dom

import "testing"

func TestHanziScriptEquivalence(t *testing.T) {
	// Verify isHanziScriptEquivalent rejects any source containing Hiragana or Katakana (including halfwidth).
	for _, tc := range []struct {
		source, target, lang string
		want                 bool
	}{
		{"第13話", "第13话", "zh-CN", true},
		{"第１３話", "第13话", "zh-TW", true},
		{"最終回", "最终回", "zh-CN", true},
		{"第2巻", "第2卷", "zh-CN", true},
		{"俺は", "俺は", "zh-CN", false},
		{"ｱｲ", "アイ", "zh-CN", false},
		{"第13話", "第13话", "en-US", false},
		{"", "", "zh-CN", false},
	} {
		if got := isHanziScriptEquivalent(tc.source, tc.target, tc.lang); got != tc.want {
			t.Fatalf("isHanziScriptEquivalent(%q, %q, %q) = %v, want %v", tc.source, tc.target, tc.lang, got, tc.want)
		}
	}
}
