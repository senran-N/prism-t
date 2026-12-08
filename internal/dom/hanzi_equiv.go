package dom

import (
	"crypto/sha256"
	_ "embed"
	"slices"
	"strings"
	"sync"
	"unicode"
	"unicode/utf8"

	"golang.org/x/text/cases"
	"golang.org/x/text/unicode/norm"
)

//go:embed hanzi_variants.txt
var hanziVariantsData string

//go:embed hanzi_equiv.go
var surfaceImplementation string

var surfaceFingerprint = sha256.Sum256([]byte(surfaceImplementation + hanziVariantsData))

func SurfaceTextFingerprint() [32]byte { return surfaceFingerprint }

var (
	hanziVariantsOnce sync.Once
	hanziVariants     map[rune]rune
)

func loadHanziVariants() map[rune]rune {
	hanziVariantsOnce.Do(func() {
		raw := make(map[rune]rune, 3000)
		for _, line := range strings.Split(hanziVariantsData, "\n") {
			line = strings.TrimSpace(line)
			if line == "" {
				continue
			}
			r1, s1 := utf8.DecodeRuneInString(line)
			if s1 == 0 || r1 == utf8.RuneError {
				continue
			}
			rest := line[s1:]
			r2, s2 := utf8.DecodeRuneInString(rest)
			if s2 == 0 || r2 == utf8.RuneError || len(rest) != s2 {
				continue
			}
			if r1 != r2 {
				raw[r1] = r2
			}
		}
		// Resolve transitive single-character chains (e.g. Traditional -> Shinjitai -> Simplified).
		resolved := make(map[rune]rune, len(raw))
		for k, v := range raw {
			cur := v
			for step := 0; step < 4; step++ {
				next, ok := raw[cur]
				if !ok || next == cur || next == k {
					break
				}
				cur = next
			}
			resolved[k] = cur
		}
		hanziVariants = resolved
	})
	return hanziVariants
}

func foldCompactNFKC(s string) string {
	nfkc := norm.NFKC.String(s)
	var b strings.Builder
	b.Grow(len(nfkc))
	for _, r := range nfkc {
		if unicode.IsSpace(r) {
			continue
		}
		b.WriteRune(r)
	}
	return cases.Fold().String(b.String())
}

// foldHanziScript applies NFKC normalization, strips whitespace, lowercases, and folds
// single Traditional/Shinjitai Hanzi codepoints to their canonical Simplified equivalents.
func foldHanziScript(s string) string {
	variants := loadHanziVariants()
	nfkc := norm.NFKC.String(s)
	var b strings.Builder
	b.Grow(len(nfkc))
	for _, r := range nfkc {
		if unicode.IsSpace(r) {
			continue
		}
		r = unicode.ToLower(r)
		if mapped, ok := variants[r]; ok {
			r = mapped
		}
		b.WriteRune(r)
	}
	return b.String()
}

func containsKana(s string) bool {
	for _, r := range s {
		if unicode.In(r, unicode.Hiragana, unicode.Katakana) {
			return true
		}
	}
	return false
}

// isHanziScriptEquivalent reports whether source and target are identical up to
// NFKC normalization, whitespace/case folding, and single-character Traditional/Shinjitai
// to Simplified Hanzi equivalence for Chinese target languages, with zero kana in source.
func isHanziScriptEquivalent(source, target, targetLang string) bool {
	if !strings.HasPrefix(strings.ToLower(strings.TrimSpace(targetLang)), "zh") {
		return false
	}
	if containsKana(source) || containsKana(norm.NFKC.String(source)) {
		return false
	}
	src := foldHanziScript(source)
	tgt := foldHanziScript(target)
	if src == "" || tgt == "" {
		return false
	}
	return src == tgt
}

func EquivalentSurfaceText(source, target, targetLang string) bool {
	src, dst := foldCompactNFKC(source), foldCompactNFKC(target)
	return src != "" && dst != "" && (src == dst || isHanziScriptEquivalent(source, target, targetLang))
}

// UsesRenderLayers reads the render result. Older saved pages predate that field.
func (n *TextNode) UsesRenderLayers(targetLang string) bool {
	if n.KeepOriginal {
		return false
	}
	if n.Patches.RenderApplied != nil {
		return *n.Patches.RenderApplied
	}
	if len(n.SourceBBox) == 4 && !slices.Equal(n.SourceBBox, n.BBox) {
		return true
	}
	role := strings.ToLower(strings.TrimSpace(n.VisualRole))
	surface := n.BubbleKind == "floating_sfx" || n.BubbleKind == "diegetic_surface" || role == "sign" || role == "header"
	return !surface || !EquivalentSurfaceText(n.SourceText, n.TargetText, targetLang)
}
