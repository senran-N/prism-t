package dom

import (
	"strings"
	"unicode"
	"unicode/utf8"

	"golang.org/x/text/unicode/norm"
)

// OCR can split a name across printed lines. Keep word boundaries in Latin
// text, while permitting line breaks between Japanese or Chinese characters.
func ContainsName(text, name string) bool {
	normalize := func(s string) string {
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
	text, name = normalize(text), normalize(name)
	if name == "" {
		return false
	}
	first, _ := utf8.DecodeRuneInString(name)
	last, _ := utf8.DecodeLastRuneInString(name)
	word := func(r rune) bool { return unicode.Is(unicode.Latin, r) || unicode.IsDigit(r) }
	for start := 0; start < len(text); {
		i := strings.Index(text[start:], name)
		if i < 0 {
			return false
		}
		i += start
		before, _ := utf8.DecodeLastRuneInString(text[:i])
		after, _ := utf8.DecodeRuneInString(text[i+len(name):])
		if !(word(first) && word(before)) && !(word(last) && word(after)) {
			return true
		}
		_, size := utf8.DecodeRuneInString(text[i:])
		start = i + size
	}
	return false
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
