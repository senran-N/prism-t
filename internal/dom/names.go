package dom

import (
	"slices"
	"strings"
	"unicode"
	"unicode/utf8"

	"golang.org/x/text/unicode/norm"
)

// OCR can split a name across printed lines. Keep word boundaries in Latin
// text, while permitting line breaks between Japanese or Chinese characters.
func normalizeName(s string) string {
	var out strings.Builder
	var last rune
	space := false
	for _, r := range norm.NFKC.String(s) {
		if unicode.IsSpace(r) {
			space = true
			continue
		}
		if space && last != 0 && !(unicode.In(last, unicode.Han, unicode.Katakana, unicode.Hiragana) && unicode.In(r, unicode.Han, unicode.Katakana, unicode.Hiragana)) {
			out.WriteByte(' ')
		}
		out.WriteRune(r)
		last, space = r, false
	}
	return out.String()
}

func nameIndex(text, name string, start int) int {
	if name == "" {
		return -1
	}
	first, _ := utf8.DecodeRuneInString(name)
	last, _ := utf8.DecodeLastRuneInString(name)
	word := func(r rune) bool { return unicode.Is(unicode.Latin, r) || unicode.IsDigit(r) }
	for start < len(text) {
		i := strings.Index(text[start:], name)
		if i < 0 {
			return -1
		}
		i += start
		before, _ := utf8.DecodeLastRuneInString(text[:i])
		after, _ := utf8.DecodeRuneInString(text[i+len(name):])
		if !(word(first) && word(before)) && !(word(last) && word(after)) {
			return i
		}
		_, size := utf8.DecodeRuneInString(text[i:])
		start = i + size
	}
	return -1
}

// ContainsName checks one explicit mention without matching inside Latin words.
func ContainsName(text, name string) bool {
	return nameIndex(normalizeName(text), normalizeName(name), 0) >= 0
}

// NameOwners returns the text indices containing each candidate. Candidates
// are in precedence order (longest first). Reserve only matched spans, so an
// independent short name in the same bubble still has to be translated.
func NameOwners(texts, candidates []string) [][]int {
	owners := make([][]int, len(candidates))
	if len(candidates) == 0 {
		return owners
	}
	normalized := make([]string, len(texts))
	claimed := make([][]bool, len(texts))
	for i, text := range texts {
		normalized[i] = normalizeName(text)
	}
	for i, candidate := range candidates {
		name := normalizeName(candidate)
		for j, text := range normalized {
			found := false
			for start := 0; start < len(text); {
				pos := nameIndex(text, name, start)
				if pos < 0 {
					break
				}
				if claimed[j] == nil {
					claimed[j] = make([]bool, len(text))
				}
				span := claimed[j][pos : pos+len(name)]
				if slices.Contains(span, true) {
					_, size := utf8.DecodeRuneInString(text[pos:])
					start = pos + size
					continue
				}
				for k := range span {
					span[k] = true
				}
				found = true
				start = pos + len(name)
			}
			if found {
				owners[i] = append(owners[i], j)
			}
		}
	}
	return owners
}

// Editorial edits can delete or rename a mention. Keep evidence only where
// both the source mention and its agreed spelling still occur in that node.
func PrintedNames(nodes []TextNode, names []NameBinding) []NameBinding {
	if len(names) == 0 {
		return nil
	}
	byID := make(map[string]TextNode, len(nodes))
	for _, n := range nodes {
		byID[n.ID] = n
	}
	var out []NameBinding
	for _, name := range names {
		var owners []string
		for _, id := range name.Nodes {
			n := byID[id]
			if ContainsName(n.SourceText, name.Source) && ContainsName(n.TargetText, name.Target) {
				owners = append(owners, id)
			}
		}
		if len(owners) > 0 {
			name.Nodes = owners
			out = append(out, name)
		}
	}
	return out
}
