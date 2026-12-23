package narrative

import (
	"context"
	"encoding/json"
	"fmt"
	"regexp"
	"slices"
	"sort"
	"strconv"
	"strings"
	"unicode"
	"unicode/utf8"

	"prism-t/internal/dom"
)

// Digits are source evidence, not a translation dictionary. Requiring their
// spelling to survive also protects chapter labels and repeated quantities.
var writtenDigits = regexp.MustCompile(`\p{Nd}+`)

// Repeated masking marks carry anonymous identity. These are source symbols,
// not names or dialogue mappings; their spelling and multiplicity must survive.
var anonymousMarks = regexp.MustCompile(`[×〇○●]{2,}`)

// Format placeholders such as {{var}}, {name}, %(key)s, %1$s, %s, %d must survive verbatim.
// Numeric percentages like "100%" or "50% off" are deliberately excluded.
var formatPlaceholders = regexp.MustCompile(`\{\{[A-Za-z_][A-Za-z0-9_.-]*\}\}|\{[A-Za-z_][A-Za-z0-9_.-]*\}|%\([A-Za-z_][A-Za-z0-9_.-]*\)[sdifqvx]|%(?:[1-9]\$)?[sdifqvx]\b`)

var captionOrdinal = regexp.MustCompile(`^([0-9]+)\s+(\p{Latin}.*)`)
var captionPreludes = regexp.MustCompile(`^(?:\([^\n()]+\)\s+)+`)
var brokenLatinWord = regexp.MustCompile(`(\p{Latin}+)[-‐]\s*$`)
var openingLatinWord = regexp.MustCompile(`^\p{Latin}+`)
var annotatedWordPrefix = regexp.MustCompile(`^\[\p{Latin}+\](\p{Latin}+)`)

// captionContinuations links a run of consecutive printed captions even when
// speech balloons are interleaved. The original transcription and boxes stay intact.
func captionContinuations(requests []NodeTranslationRequest) map[string]string {
	type strip struct {
		req    NodeTranslationRequest
		text   string
		ord    int
		credit bool
	}
	var strips []strip
	for _, req := range requests {
		requiredLines := 2
		if req.CaptionGroup != "" {
			requiredLines = 1
		}
		if req.Track != "primary" || (req.BubbleSemantics != "floating_sfx" && req.BubbleSemantics != "narration_box") ||
			len(req.BBox) != 4 || req.BBox[2] < 3*req.BBox[3] || len(req.SourceLines) < requiredLines ||
			(req.DraftIsText != nil && !*req.DraftIsText) {
			continue
		}
		horizontal := 0
		for _, line := range req.SourceLines {
			if len(line) == 4 && line[2] > line[3] {
				horizontal++
			}
		}
		if horizontal < requiredLines || horizontal*2 < len(req.SourceLines) {
			continue
		}
		txt := strings.TrimSpace(req.SourceText)
		if txt == "" {
			continue
		}
		body := captionPreludes.ReplaceAllString(txt, "")
		s := strip{req: req, text: body, credit: body != txt}
		if req.ProtectedCaptionOrdinal {
			s.ord, _ = strconv.Atoi(req.CaptionOrdinal)
		} else if groups := captionOrdinal.FindStringSubmatch(s.text); len(groups) != 0 {
			s.ord, _ = strconv.Atoi(groups[1])
			if s.ord > 0 {
				s.text = strings.TrimSpace(s.text[len(groups[1]):])
			}
		}
		strips = append(strips, s)
	}
	sort.SliceStable(strips, func(i, j int) bool { return strips[i].req.ReadingOrder < strips[j].req.ReadingOrder })
	edges := make([]bool, len(strips))
	sameRow := func(a, b []int) bool {
		overlap := min(a[1]+a[3], b[1]+b[3]) - max(a[1], b[1])
		return b[0] >= a[0]+a[2] && overlap*2 >= min(a[3], b[3])
	}
	for start := 0; start+2 < len(strips); {
		end := start + 1
		for end < len(strips) && strips[end-1].ord > 0 && strips[end].ord > strips[end-1].ord && strips[end].ord-strips[end-1].ord == 1 {
			end++
		}
		if end-start < 3 {
			start = end
			continue
		}
		if end < len(strips) && strips[end].ord == 0 && sameRow(strips[end-1].req.BBox, strips[end].req.BBox) {
			end++
		}
		for i := start + 1; i < end; i++ {
			edges[i] = true
		}
		start = end
	}
	// A visible word cut or a footer credit interrupting an aligned caption
	// provides an anchor when OCR drops decorative panel numbers.
	for i := 1; i < len(strips); i++ {
		before, after := strips[i-1], strips[i]
		a, b := before.req.BBox, after.req.BBox
		if (before.ord == 0) != (after.ord == 0) || b[1]+b[3] <= a[1] || b[1]-a[1] > max(a[2], b[2]) {
			continue
		}
		if brokenLatinWord.MatchString(before.text) {
			edges[i] = true
		}
		if after.credit && sameRow(a, b) {
			edges[i] = true
			if i > 1 && before.ord == 0 && strips[i-2].ord == 0 {
				p := strips[i-2].req.BBox
				if p[0] >= a[0]+a[2] && p[1]+p[3] <= a[1] && a[1]-p[1] <= b[2] {
					edges[i-1] = true
				}
			}
		}
	}
	neighbors := make([][]int, len(strips))
	groups := make(map[string][]int)
	for i := 1; i < len(edges); i++ {
		if edges[i] {
			neighbors[i] = append(neighbors[i], i-1)
		}
	}
	for i, s := range strips {
		if s.req.CaptionGroup != "" {
			groups[s.req.CaptionGroup] = append(groups[s.req.CaptionGroup], i)
		}
	}
	for _, members := range groups {
		sort.SliceStable(members, func(i, j int) bool {
			return strips[members[i]].req.BBox[0] < strips[members[j]].req.BBox[0]
		})
		for i := 1; i < len(members); i++ {
			prev, next := members[i-1], members[i]
			if sameRow(strips[prev].req.BBox, strips[next].req.BBox) && (prev != next-1 || !edges[next]) {
				neighbors[next] = append(neighbors[next], prev)
			}
		}
		// A row break can split a printed word. A separately detected credit
		// between the two rows carries no part of the narrative sentence.
		next := members[0]
		for prev := next - 1; prev >= 0; prev-- {
			before, after := strips[prev], strips[next]
			if strings.HasPrefix(before.text, "(") && strings.HasSuffix(before.text, ")") {
				continue
			}
			a, b := before.req.BBox, after.req.BBox
			if brokenLatinWord.MatchString(before.text) && a[0] >= b[0]+b[2] &&
				a[1]+a[3] <= b[1] && b[1]-a[1]-a[3] <= max(a[2], b[2]) &&
				(prev != next-1 || !edges[next]) {
				neighbors[next] = append(neighbors[next], prev)
			}
			break
		}
	}
	links := make(map[string]string)
	for i, candidates := range neighbors {
		for _, prev := range candidates {
			before, after := strips[prev], strips[i]
			last, _ := utf8.DecodeLastRuneInString(before.text)
			rightBody := after.text
			// A visual transcription can put its own guessed word prefix in
			// brackets. Use the independent line reading when it corroborates the
			// unbracketed glyphs at a confirmed caption boundary.
			if annotated := annotatedWordPrefix.FindStringSubmatch(rightBody); len(annotated) > 0 {
				for _, reading := range after.req.SourceReadings {
					firstWord := openingLatinWord.FindString(strings.TrimSpace(reading.Text))
					if !reading.Truncated && strings.EqualFold(firstWord, annotated[1]) {
						rightBody = rightBody[len(annotated[0])-len(annotated[1]):]
						break
					}
				}
			}
			first, _ := utf8.DecodeRuneInString(rightBody)
			if strings.ContainsRune(".!?…:;。！？", last) || !unicode.In(first, unicode.Latin) {
				continue
			}
			tail, head := strings.Fields(before.text), strings.Fields(rightBody)
			if len(tail) == 0 || len(head) == 0 {
				continue
			}
			left := strings.Join(tail[max(0, len(tail)-7):], " ")
			right := strings.Join(head[:min(7, len(head))], " ")
			boundary := fmt.Sprintf("Read caption %s into %s as one uninterrupted clause. Source across the boundary, with label numbers and detached credit removed: %q. Check whether the words across that break form an indivisible word, idiom, modifier or phrase. Translate that unit once with its meaning in the joined sentence.", before.req.ID, after.req.ID, left+" "+right)
			if parts := brokenLatinWord.FindStringSubmatch(left); len(parts) != 0 {
				word := parts[1] + openingLatinWord.FindString(right)
				boundary += fmt.Sprintf(" The printed line-end hyphen divides %q. Treat the reconstructed word as a single unit.", word)
			}
			if rightBody != after.text {
				boundary += " The bracketed prefix in the fixed transcription is an annotation. The independent line reading corroborates the unbracketed continuation shown here. For meaning, use this fragment with the previous caption, while returning the fixed transcription unchanged."
			}
			for _, id := range []string{before.req.ID, after.req.ID} {
				links[id] = strings.TrimSpace(links[id] + " " + boundary)
			}
		}
	}
	return links
}

// The artwork already contains the decorative label. When the model folds
// it back into the writing, use line observations to distinguish it from a
// quantity printed in the body, then remove only the extra target occurrence.
func removeProtectedCaptionOrdinal(req NodeTranslationRequest, result NodeTranslationResult) NodeTranslationResult {
	if !req.ProtectedCaptionOrdinal {
		return result
	}
	label := req.CaptionOrdinal
	if label == "" && writtenDigits.FindString(result.CaptionOrdinal) == result.CaptionOrdinal {
		label = result.CaptionOrdinal
	}
	duplicatedSourcePrefix := false
	if !req.SourceTextLocked {
		source := strings.TrimSpace(result.SourceText)
		if prefix := captionOrdinal.FindStringSubmatch(source); len(prefix) > 0 {
			body := strings.TrimSpace(source[len(prefix[1]):])
			if captionBodyStartsAfterOrdinal(req.SourceReadings, body) {
				label = prefix[1]
				result.SourceText = body
				duplicatedSourcePrefix = true
			}
		}
	}
	result.CaptionOrdinal = label
	start := writtenDigits.FindStringIndex(result.TargetText)
	if label == "" || start == nil || start[0] != 0 || result.TargetText[:start[1]] != label {
		return result
	}
	body := result.SourceText
	if req.SourceTextLocked || body == "" {
		body = req.SourceText
	}
	count := func(s string) int {
		n := 0
		for _, digit := range writtenDigits.FindAllString(s, -1) {
			if digit == label {
				n++
			}
		}
		return n
	}
	bodyCount := count(body)
	if (bodyCount > 0 && !duplicatedSourcePrefix) || count(result.TargetText) != bodyCount+1 || strings.Join(result.TargetSegments, "") != result.TargetText {
		return result
	}
	suffix := result.TargetText[start[1]:]
	first, _ := utf8.DecodeRuneInString(suffix)
	if !unicode.IsSpace(first) && !unicode.IsLetter(first) {
		return result
	}
	target := strings.TrimLeftFunc(suffix, unicode.IsSpace)
	if target == "" {
		return result
	}
	segments := result.TargetSegments
	trimmed := len(result.TargetText) - len(target)
	for len(segments) > 0 && trimmed >= len(segments[0]) {
		trimmed -= len(segments[0])
		segments = segments[1:]
	}
	segments = slices.Clone(segments)
	segments[0] = segments[0][trimmed:]
	result.TargetText, result.TargetSegments = target, segments
	return result
}

func captionBodyStartsAfterOrdinal(readings []dom.SourceReading, body string) bool {
	words := strings.Fields(body)
	if len(words) < 2 {
		return false
	}
	anchor := sourceGlyphs(words[0] + words[1])
	first := -1
	matched := false
	for _, reading := range readings {
		if sourceGlyphs(reading.Text) != "" && (first < 0 || reading.LineIndex < first) {
			first = reading.LineIndex
		}
	}
	for _, reading := range readings {
		if reading.LineIndex != first {
			continue
		}
		observed := sourceGlyphs(reading.Text)
		if r, _ := utf8.DecodeRuneInString(observed); unicode.IsNumber(r) {
			return false
		}
		matched = matched || strings.HasPrefix(observed, anchor)
	}
	return matched
}

func translationFidelityIssue(request NodeTranslationRequest, result NodeTranslationResult, vision bool) string {
	return translationFidelityIssueForLang(request, result, vision, "")
}

func isStandaloneSpokenDigit(source string, start, end int) bool {
	if end-start != 1 {
		return false
	}
	ch := source[start]
	if ch < '1' || ch > '9' {
		return false
	}
	// Protect structured prefixes/codes/times/dates/ratios like "7 - ", "16:45", "16/4", "1.5"
	if start > 0 {
		prev, _ := utf8.DecodeLastRuneInString(source[:start])
		if prev == ':' || prev == '/' || prev == '-' || prev == '.' || prev == '#' || prev == '№' {
			return false
		}
	}
	if end < len(source) {
		next, _ := utf8.DecodeRuneInString(source[end:])
		if next == ':' || next == '/' || next == '-' || next == '.' || next == '%' {
			return false
		}
		// Chapter/panel ordinal heading like "7 - Title" or "7 — Title"
		rest := strings.TrimLeftFunc(source[end:], unicode.IsSpace)
		if start == 0 && (strings.HasPrefix(rest, "-") || strings.HasPrefix(rest, "—") || strings.HasPrefix(rest, "–")) {
			return false
		}
	}
	return true
}

func chineseNumeralMatches(digit string, target string) int {
	var runes []rune
	switch digit {
	case "1":
		runes = []rune{'一', '壹'}
	case "2":
		runes = []rune{'二', '两', '兩', '贰'}
	case "3":
		runes = []rune{'三', '叁'}
	case "4":
		runes = []rune{'四', '肆'}
	case "5":
		runes = []rune{'五', '伍'}
	case "6":
		runes = []rune{'六', '陆'}
	case "7":
		runes = []rune{'七', '柒'}
	case "8":
		runes = []rune{'八', '捌'}
	case "9":
		runes = []rune{'九', '玖'}
	default:
		return 0
	}
	count := 0
	for _, r := range target {
		for _, want := range runes {
			if r == want {
				count++
				break
			}
		}
	}
	return count
}

func containsUntranslatedKana(targetLang, targetText string) bool {
	if !isChineseTargetLang(targetLang) {
		return false
	}
	for _, r := range targetText {
		if unicode.In(r, unicode.Hiragana, unicode.Katakana) {
			return true
		}
	}
	return false
}

func translationFidelityIssueForLang(request NodeTranslationRequest, result NodeTranslationResult, vision bool, targetLang string) string {
	if count := request.SourceExclamationCount; count > 0 {
		source := request.SourceText
		if vision && !request.SourceTextLocked && result.SourceText != "" {
			source = result.SourceText
		}
		if (result.IsText != nil && !*result.IsText) || !isExactExclamationGroup(source, count) || !isExactExclamationGroup(result.TargetText, count) {
			return fmt.Sprintf("this standalone group has %d outlined vertical stems each with a separate aligned dot; transcribe and retain exactly %d exclamation marks without added words", count, count)
		}
	}
	if request.SourceTextLocked {
		if (result.IsText == nil || *result.IsText) && result.SourceText != request.SourceText {
			return fmt.Sprintf("source_text is locked by the independent source-only transcription; return it byte-for-byte unchanged: %q", request.SourceText)
		}
		if result.IsText != nil && !*result.IsText {
			return ""
		}
	}
	if strings.TrimSpace(result.TargetText) != result.TargetText {
		return "target_text must not have leading or trailing whitespace"
	}
	if len(result.TargetSegments) == 0 || strings.Join(result.TargetSegments, "") != result.TargetText {
		return "target_segments must be a nonempty exact partition of target_text; preserve all spaces and punctuation"
	}
	for _, segment := range result.TargetSegments {
		if segment == "" {
			return "target_segments cannot contain empty units"
		}
	}
	source := request.SourceText
	if vision && !request.SourceTextLocked && result.SourceText != "" {
		source = result.SourceText
	}
	if request.ReviewOutlinedContinuation {
		sourceShouts := trailingExclamationCount(source)
		targetShouts := trailingExclamationCount(result.TargetText)
		if group := request.NeighborExclamationCount; group > 0 && (sourceShouts >= group || targetShouts >= group) {
			return fmt.Sprintf("the %d exclamation marks at the bottom belong to a separate indexed node; omit them from this node's transcription and translation. Keep this node's own text and other printed punctuation", group)
		}
		if (sourceShouts > 1 || targetShouts > 1) && sourceShouts != targetShouts {
			return fmt.Sprintf("the reviewed source ends with %d exclamation marks and the draft ends with %d; carry repeated punctuation only when printed in this node's owned line. An adjacent indexed punctuation node is separate; source=%q, draft=%q", sourceShouts, targetShouts, source, result.TargetText)
		}
	}
	if request.BubbleSemantics == "floating_sfx" {
		pulses := ExtractPhonologicalFeatures(source).RepeatedPulses
		if pulses > 0 && utf8.RuneCountInString(sourceGlyphs(result.TargetText)) < pulses {
			return fmt.Sprintf("the source has %d separate sound pulses; preserve each pulse in the localized sound and keep audible beats distinct from punctuation; source=%q, draft=%q", pulses, source, result.TargetText)
		}
		if pulses > 0 && request.SourceTrailingMarkCount >= 3 &&
			((!request.SourceTextLocked && trailingDotCount(source) != request.SourceTrailingMarkCount) || trailingDotCount(result.TargetText) < 3) {
			return fmt.Sprintf("the repeated sound has %d separate trailing dots measured on its own printed track; transcribe the trailing ellipsis with that exact dot count in source_text (one … denotes three dots), and use the target language's customary ellipsis. Keep the audible beats as well; source=%q, draft=%q", request.SourceTrailingMarkCount, source, result.TargetText)
		}
	}
	if containsUntranslatedKana(targetLang, result.TargetText) {
		return fmt.Sprintf("Chinese translation must not leave untranslated Japanese kana in target_segments; source=%q, draft=%q", source, result.TargetText)
	}
	allowChineseSpokenNumerals := isChineseTargetLang(targetLang)
	for _, evidence := range []struct {
		pattern *regexp.Regexp
		label   string
		digits  bool
	}{{writtenDigits, "written digit runs", true}, {anonymousMarks, "anonymous masking-symbol runs", false}} {
		balance := make(map[string]int)
		spokenEligible := make(map[string]int)
		for _, loc := range evidence.pattern.FindAllStringIndex(source, -1) {
			token := source[loc[0]:loc[1]]
			balance[token]++
			if evidence.digits && allowChineseSpokenNumerals && isStandaloneSpokenDigit(source, loc[0], loc[1]) {
				spokenEligible[token]++
			}
		}
		for _, token := range evidence.pattern.FindAllString(result.TargetText, -1) {
			balance[token]--
		}
		var missing, extra []string
		for token, count := range balance {
			if count > 0 {
				if evidence.digits && allowChineseSpokenNumerals && spokenEligible[token] >= count {
					extraChinese := chineseNumeralMatches(token, result.TargetText) - chineseNumeralMatches(token, source)
					if extraChinese >= count {
						continue
					}
				}
				for i := 0; i < count; i++ {
					missing = append(missing, token)
				}
			} else if count < 0 {
				for i := 0; i < -count; i++ {
					extra = append(extra, token)
				}
			}
		}
		if len(missing) > 0 || len(extra) > 0 {
			sort.Strings(missing)
			sort.Strings(extra)
			return fmt.Sprintf("%s must match the source exactly, including repetitions (missing=%q, extra=%q; keep source digits and symbols verbatim rather than dropping or altering quantities); source=%q, draft=%q", evidence.label, missing, extra, source, result.TargetText)
		}
	}
	if placeholderErr := placeholderPreservationIssue(source, result.TargetText); placeholderErr != "" {
		return placeholderErr
	}
	return ""
}

// placeholderPreservationIssue verifies that format placeholders ({name}, {{var}}, %s, %d, etc.)
// present in source appear with identical multiplicity in target.
func placeholderPreservationIssue(source, target string) string {
	srcTokens := formatPlaceholders.FindAllString(source, -1)
	if len(srcTokens) == 0 {
		return ""
	}
	balance := make(map[string]int, len(srcTokens))
	for _, tok := range srcTokens {
		balance[tok]++
	}
	for _, tok := range formatPlaceholders.FindAllString(target, -1) {
		balance[tok]--
	}
	var missing, extra []string
	for tok, count := range balance {
		for i := 0; i < count; i++ {
			missing = append(missing, tok)
		}
		for i := 0; i < -count; i++ {
			extra = append(extra, tok)
		}
	}
	if len(missing) == 0 && len(extra) == 0 {
		return ""
	}
	sort.Strings(missing)
	sort.Strings(extra)
	return fmt.Sprintf("format placeholders must be preserved verbatim (missing=%q, extra=%q); source=%q, draft=%q", missing, extra, source, target)
}

func trailingDotCount(text string) int {
	dots := 0
	for _, r := range strings.TrimSpace(text) {
		switch r {
		case '.', '．':
			dots++
		case '…', '⋯', '︙':
			dots += 3
		case '‥', '︰':
			dots += 2
		default:
			dots = 0
		}
	}
	return dots
}

func trailingExclamationCount(text string) int {
	count := 0
	for _, r := range strings.TrimSpace(text) {
		switch r {
		case '!', '！':
			count++
		case '‼':
			count += 2
		default:
			count = 0
		}
	}
	return count
}

func isExactExclamationGroup(text string, count int) bool {
	compact := compactTextNoSpace(text)
	return strings.Trim(compact, "!！‼") == "" && trailingExclamationCount(compact) == count
}

func isChineseTargetLang(lang string) bool {
	return strings.HasPrefix(strings.ToLower(strings.TrimSpace(lang)), "zh")
}

// normalizeChineseEllipses collapses nonstandard '…'+ runs (1, 3+, or split across segments)
// to standard Chinese double-ellipsis "……" without disturbing concatenation invariants,
// digits, or anonymous masking marks.
func normalizeChineseEllipses(targetText string, segments []string) (string, []string) {
	if len(segments) == 0 {
		if !strings.ContainsRune(targetText, '…') {
			return targetText, segments
		}
		var b strings.Builder
		b.Grow(len(targetText))
		inEllipsis := false
		for _, r := range targetText {
			if r == '…' {
				if !inEllipsis {
					b.WriteString("……")
					inEllipsis = true
				}
				continue
			}
			inEllipsis = false
			b.WriteRune(r)
		}
		return b.String(), segments
	}

	hasEllipsis := strings.ContainsRune(targetText, '…')
	if !hasEllipsis {
		for _, seg := range segments {
			if strings.ContainsRune(seg, '…') {
				hasEllipsis = true
				break
			}
		}
	}
	if !hasEllipsis {
		return targetText, segments
	}

	cleanSegments := make([]string, 0, len(segments))
	inEllipsis := false
	for _, seg := range segments {
		var b strings.Builder
		b.Grow(len(seg))
		for _, r := range seg {
			if r == '…' {
				if !inEllipsis {
					b.WriteString("……")
					inEllipsis = true
				}
				continue
			}
			inEllipsis = false
			b.WriteRune(r)
		}
		if b.Len() > 0 {
			cleanSegments = append(cleanSegments, b.String())
		}
	}
	if len(cleanSegments) == 0 {
		return targetText, segments
	}
	return strings.Join(cleanSegments, ""), cleanSegments
}

// annotateDiscourseTopology derives purely punctuation-based structural hints (mixed
// spoken-clause vs parenthetical monologue, plus cross-node unclosed quotes/parentheses).
func annotateDiscourseTopology(requests []NodeTranslationRequest) {
	if len(requests) == 0 {
		return
	}
	order := make([]int, len(requests))
	for i := range order {
		order[i] = i
		requests[i].DiscourseHint = ""
	}
	sort.SliceStable(order, func(a, b int) bool {
		return requests[order[a]].ReadingOrder < requests[order[b]].ReadingOrder
	})

	type openMarker struct {
		reqIdx int
		ch     rune
	}
	matchOpener := map[rune]rune{
		'」': '「',
		'』': '『',
		'）': '（',
	}
	var openStack []openMarker
	mixedHints := make([]bool, len(requests))
	opensCross := make([]bool, len(requests))
	closesCross := make([]bool, len(requests))
	clauseContinues := make([]bool, len(requests))
	clauseFromPrev := make([]bool, len(requests))

	for pos, idx := range order {
		src := discourseSourceText(requests[idx])
		trimmedSrc := strings.TrimSpace(src)
		if trimmedSrc == "" {
			continue
		}
		// Detect explicit mid-sentence clause continuation across consecutive primary nodes
		// (e.g. a node ending in a trailing comma '、'/'，' whose predicate lands in the next node).
		if requests[idx].Track != "aside" && pos+1 < len(order) {
			nextIdx := order[pos+1]
			nextSrc := strings.TrimSpace(discourseSourceText(requests[nextIdx]))
			if requests[nextIdx].Track != "aside" && nextSrc != "" {
				var lastRune rune
				for _, r := range trimmedSrc {
					lastRune = r
				}
				if lastRune == '、' || lastRune == '，' || lastRune == ',' {
					clauseContinues[idx] = true
					clauseFromPrev[nextIdx] = true
				}
			}
		}
		parenDepth := 0
		hasInside := false
		hasOutside := false
		for _, r := range src {
			switch r {
			case '（', '(':
				parenDepth++
			case '）', ')':
				if parenDepth > 0 {
					parenDepth--
				}
			default:
				if !unicode.IsSpace(r) {
					if parenDepth > 0 {
						hasInside = true
					} else {
						hasOutside = true
					}
				}
			}
			switch r {
			case '「', '『', '（':
				openStack = append(openStack, openMarker{reqIdx: idx, ch: r})
			case '」', '』', '）':
				want := matchOpener[r]
				for k := len(openStack) - 1; k >= 0; k-- {
					if openStack[k].ch == want {
						if openStack[k].reqIdx != idx {
							opensCross[openStack[k].reqIdx] = true
							closesCross[idx] = true
						}
						openStack = openStack[:k]
						break
					}
				}
			}
		}
		if hasInside && hasOutside {
			mixedHints[idx] = true
		}
	}

	for i := range requests {
		var parts []string
		if mixedHints[i] {
			parts = append(parts, "mixed_outer_and_parenthetical_monologue")
		}
		if opensCross[i] {
			parts = append(parts, "unclosed_quote_or_paren_continues_to_next")
		}
		if closesCross[i] {
			parts = append(parts, "closes_quote_or_paren_from_prev")
		}
		if clauseContinues[i] {
			parts = append(parts, "clause_continues_to_next")
		}
		if clauseFromPrev[i] {
			parts = append(parts, "continues_clause_from_prev")
		}
		requests[i].DiscourseHint = strings.Join(parts, "; ")
	}
}

func discourseSourceText(req NodeTranslationRequest) string {
	if strings.TrimSpace(req.SourceText) != "" || len(req.SourceReadings) == 0 {
		return req.SourceText
	}
	readings := append([]dom.SourceReading(nil), req.SourceReadings...)
	sort.SliceStable(readings, func(i, j int) bool {
		return readings[i].LineIndex < readings[j].LineIndex
	})
	seenLine := make(map[int]bool, len(readings))
	var parts []string
	for _, r := range readings {
		if seenLine[r.LineIndex] {
			continue
		}
		txt := strings.TrimSpace(r.Text)
		if txt == "" {
			continue
		}
		seenLine[r.LineIndex] = true
		parts = append(parts, txt)
	}
	return strings.Join(parts, "")
}

// CompressionCandidate holds the three texts needed to judge a lettering edit.
// The editor doesn't see the layout budget, so a tight bubble can't excuse lost meaning.
type CompressionCandidate struct {
	ID        string `json:"id"`
	Source    string `json:"source"`
	Draft     string `json:"full_translation"`
	Candidate string `json:"shorter_translation"`
}

func bindNames(requests []NodeTranslationRequest, names []dom.NameBinding) {
	for i := range requests {
		r := &requests[i]
		r.Names = nil
		r.Referents = nil
		for _, n := range names {
			local := dom.NameBinding{Source: n.Source, Target: n.Target, Kind: n.Kind}
			if slices.Contains(n.Nodes, r.ID) {
				r.Names = append(r.Names, local)
			} else if slices.Contains(n.References, r.ID) {
				r.Referents = append(r.Referents, local)
			}
		}
	}
}

func nameIssue(req NodeTranslationRequest, target string) string {
	for _, n := range req.Names {
		if !dom.ContainsName(target, n.Target) {
			return fmt.Sprintf("The source explicitly names %q. Use the full established spelling %q in this speaker's translated line; retain the title, surrounding meaning and literal quantities.", n.Source, n.Target)
		}
	}
	return ""
}

func (b *OpenAICompatibleBackend) ReviewCompression(ctx context.Context, lang string, candidates []CompressionCandidate) (map[string]bool, error) {
	ids := make([]string, 0, len(candidates))
	properties := make(map[string]any, len(candidates))
	textField := map[string]string{"type": "string"}
	verdict := map[string]any{
		"type": "object", "additionalProperties": false, "required": []string{"full_meaning", "short_meaning", "explanation", "verdict"},
		"properties": map[string]any{"full_meaning": textField, "short_meaning": textField, "explanation": textField,
			"verdict": map[string]any{"type": "string", "enum": []string{"equivalent", "loss", "uncertain"}}},
	}
	for _, c := range candidates {
		ids = append(ids, c.ID)
		properties[c.ID] = verdict
	}
	format := map[string]any{"type": "json_schema", "json_schema": map[string]any{
		"name": "compression_fidelity", "strict": true, "schema": map[string]any{
			"type": "object", "properties": properties, "required": ids, "additionalProperties": false,
		},
	}}
	payload, err := json.Marshal(candidates)
	if err != nil {
		return nil, err
	}
	prompt := fmt.Sprintf("As a bilingual copy editor, check whether replacing each full %s translation by its shorter version loses anything expressed by the original. In full_meaning and short_meaning independently paraphrase what each target line actually says in the SOURCE language. State the concrete predicate, participants, qualifications, and speech act; do not fill in an unsaid fact using the other line. Then test reverse entailment: could the shorter line be true in a situation where the specific original action or intention did not occur? If so, describe that difference and return loss. Generalizing a specific action, substituting a plausible different action, converting a polite request into a brusque fragment, or dropping a source detail fails even if both lines suit this scene. Natural contractions and grammatical ellipsis are equivalent when the same event and register remain recoverable. Explain your verdict in one sentence, including why any omissions are recoverable when equivalent. Use uncertain when the evidence does not decide.", lang)
	raw, err := b.completeJSON(ctx, prompt, string(payload), format, candidates)
	if err != nil {
		return nil, err
	}
	var verdicts map[string]struct {
		FullMeaning  string `json:"full_meaning"`
		ShortMeaning string `json:"short_meaning"`
		Explanation  string `json:"explanation"`
		Verdict      string `json:"verdict"`
	}
	if err := json.Unmarshal([]byte(extractJSONObject(raw)), &verdicts); err != nil {
		return nil, err
	}
	approved := make(map[string]bool, len(ids))
	for _, id := range ids {
		v, ok := verdicts[id]
		if !ok || len(verdicts) != len(ids) || strings.TrimSpace(v.FullMeaning) == "" || strings.TrimSpace(v.ShortMeaning) == "" || strings.TrimSpace(v.Explanation) == "" {
			return nil, fmt.Errorf("incomplete compression review for %q", id)
		}
		approved[id] = v.Verdict == "equivalent"
	}
	return approved, nil
}
