package narrative

import (
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"image"
	"image/color"
	"image/png"
	"log"
	"math"
	"slices"
	"strings"
	"time"
	"unicode"
	"unicode/utf8"

	"prism-t/internal/dom"
	"prism-t/internal/store"
)

// SourceNodeRequest deliberately contains no translation, character persona,
// target language or narrative draft. Recognition must inspect source pixels.
type SourceNodeRequest struct {
	ID                       string              `json:"id"`
	BBox                     []int               `json:"bbox"`
	SourceLines              [][]int             `json:"source_lines,omitempty"`
	SourceQuadrilaterals     [][][]float64       `json:"source_quadrilaterals,omitempty"`
	SourceReadings           []dom.SourceReading `json:"source_readings,omitempty"`
	Enclosure                [][]float64         `json:"enclosure,omitempty"`
	SourceTrailingMarkCount  int                 `json:"source_trailing_mark_count,omitempty"`
	SourceExclamationCount   int                 `json:"source_exclamation_count,omitempty"`
	NeighborExclamationCount int                 `json:"neighbor_exclamation_count,omitempty"`
	ProtectedCaptionOrdinal  bool                `json:"protected_caption_ordinal,omitempty"`
	outlineInk               string
	outlineROI               []int
}

func sourceNodeRequests(nodes []NodeTranslationRequest) []SourceNodeRequest {
	requests := make([]SourceNodeRequest, len(nodes))
	for i, n := range nodes {
		requests[i] = SourceNodeRequest{
			ID: n.ID, BBox: n.BBox, SourceLines: n.SourceLines, SourceQuadrilaterals: n.SourceQuadrilaterals,
			SourceReadings: n.SourceReadings, SourceTrailingMarkCount: n.SourceTrailingMarkCount,
			SourceExclamationCount:   n.SourceExclamationCount,
			NeighborExclamationCount: n.NeighborExclamationCount,
			ProtectedCaptionOrdinal:  n.ProtectedCaptionOrdinal,
		}
	}
	return requests
}

func sourceGlyphs(text string) string {
	return strings.Map(func(r rune) rune {
		if unicode.IsLetter(r) || unicode.IsNumber(r) {
			return unicode.ToLower(r)
		}
		return -1
	}, text)
}

// A lone OCR reading of one glyph can be part of an illustration contour.
// Read its original crop without the OCR suggestion or neighboring panels.
type artworkSourceCheckKey struct{}

func artworkSourceCandidates(nodes []dom.TextNode, drafts map[string]NodeTranslationResult) []SourceNodeRequest {
	var candidates []SourceNodeRequest
	for _, node := range nodes {
		draft, ok := drafts[node.ID]
		if !ok || (draft.IsText != nil && !*draft.IsText) || node.BubbleKind != "speech_oval" ||
			len(node.SourceLines) != 1 || len(node.BBox) != 4 ||
			len(node.RubyPairs) > 0 || node.SourceExclamationCount > 0 || containsString(node.Uncertainty.Reasons, "measured_hollow_ink") {
			continue
		}
		glyphReadings := 0
		for _, reading := range node.SourceReadings {
			size := utf8.RuneCountInString(sourceGlyphs(reading.Text))
			if reading.Truncated || size > 1 {
				glyphReadings = 0
				break
			}
			glyphReadings += size
		}
		if glyphReadings == 1 {
			candidates = append(candidates, SourceNodeRequest{ID: node.ID, BBox: node.BBox, SourceLines: node.SourceLines})
		}
	}
	return candidates
}

func uncorroboratedSourceRequests(nodes []dom.TextNode, requests []NodeTranslationRequest, drafts map[string]NodeTranslationResult) []SourceNodeRequest {
	counts := make(map[string]int)
	for _, draft := range drafts {
		glyphs := sourceGlyphs(draft.SourceText)
		if (draft.IsText == nil || *draft.IsText) && utf8.RuneCountInString(glyphs) >= 8 {
			counts[glyphs]++
		}
	}
	uncertain := make(map[string]bool, len(nodes))
	for _, node := range nodes {
		uncertain[node.ID] = containsString(node.Uncertainty.Reasons, "low_confidence_candidate")
	}
	var candidates []SourceNodeRequest
	for _, req := range requests {
		draft, present := drafts[req.ID]
		glyphs := sourceGlyphs(draft.SourceText)
		isCaptionWithReadings := req.BubbleSemantics == "narration_box" && len(req.SourceReadings) > 0
		// A short reading from one recognizer can turn a pen, buckle, or
		// clothing fold into an effect. When the recognizers disagree, a
		// matching draft can simply be repeating the same suggestion.
		isShortOpenEffect := req.BubbleSemantics == "floating_sfx" && len(req.SourceLines) == 1 &&
			len(req.SourceReadings) > 1 && utf8.RuneCountInString(glyphs) <= 2
		if !present || glyphs == "" || req.SourceTextLocked || (draft.IsText != nil && !*draft.IsText) ||
			(!uncertain[req.ID] && counts[glyphs] < 2 && !isCaptionWithReadings && !isShortOpenEffect) ||
			!sourceReadingsEmptyOrConflicting(req.SourceReadings) {
			continue
		}
		corroborated := false
		for _, reading := range req.SourceReadings {
			observed := sourceGlyphs(reading.Text)
			if observed == glyphs || (utf8.RuneCountInString(observed) >= 3 && strings.Contains(glyphs, observed)) {
				corroborated = true
				break
			}
		}
		if !corroborated || isShortOpenEffect {
			candidates = append(candidates, SourceNodeRequest{
				ID: req.ID, BBox: req.BBox, SourceLines: req.SourceLines, SourceQuadrilaterals: req.SourceQuadrilaterals,
			})
		}
	}
	return candidates
}

func (c *Compiler) rejectUncorroboratedVisualDrafts(ctx context.Context, nodes []dom.TextNode, requests []NodeTranslationRequest, drafts map[string]NodeTranslationResult) error {
	results, err := c.readIndependentSource(ctx, uncorroboratedSourceRequests(nodes, requests, drafts))
	if err != nil {
		return err
	}
	for _, result := range results {
		if !*result.IsText {
			drafts[result.ID] = NodeTranslationResult{ID: result.ID, IsText: result.IsText, Reason: result.Reason}
		}
	}
	return nil
}

func (c *Compiler) readIndependentSource(ctx context.Context, candidates []SourceNodeRequest) ([]dom.SourceTranscription, error) {
	batchSize := c.cfg.LLMBatchSize
	if batchSize <= 0 {
		batchSize = max(1, len(candidates))
	}
	var verified []dom.SourceTranscription
	for start := 0; start < len(candidates); start += batchSize {
		batch := candidates[start:min(start+batchSize, len(candidates))]
		results, err := c.backend.TranscribeNodes(ctx, batch)
		if err != nil {
			return nil, err
		}
		expected := make(map[string]SourceNodeRequest, len(batch))
		for _, req := range batch {
			expected[req.ID] = req
		}
		for _, result := range results {
			req, ok := expected[result.ID]
			if !ok {
				return nil, fmt.Errorf("unknown or duplicate source ID %q", result.ID)
			}
			if issue := sourceResultIssue(req, result); issue != "" {
				return nil, fmt.Errorf("%s: %s", result.ID, issue)
			}
			delete(expected, result.ID)
			if req.outlineInk != "" && len(req.SourceLines) > 1 {
				// These boxes are fragments of one physical column in
				// top-to-bottom order, not separate lines of dialogue.
				result.LineTexts = []string{strings.Join(result.LineTexts, "")}
				result.LineOrder = []int{0}
			}
			verified = append(verified, result)
		}
		if len(expected) != 0 {
			return nil, fmt.Errorf("source check omitted %d candidates", len(expected))
		}
	}
	return verified, nil
}

// The text box may capture only the end of a letter or part of a hollow
// sound effect. Check the enclosure at its original scale without either
// competing draft and assign any confirmed reading to the same node.
func enclosuresNeedingSourceReview(nodes []dom.TextNode, initial []NodeTranslationResult, final map[string]NodeTranslationResult) []SourceNodeRequest {
	first := make(map[string]NodeTranslationResult, len(initial))
	for _, result := range initial {
		first[result.ID] = result
	}
	var requests []SourceNodeRequest
	for _, node := range nodes {
		draft, ok := first[node.ID]
		review, present := final[node.ID]
		if !present || review.Reason == "decorative_body_art" ||
			len(node.BubblePolygon) < 3 || len(node.BBox) != 4 ||
			(node.BubbleKind != "speech_oval" && node.BubbleKind != "shout_spiky" && node.BubbleKind != "thought_cloud" && node.BubbleKind != "narration_box") {
			continue
		}
		hasDraft := ok && (draft.IsText == nil || *draft.IsText) && strings.TrimSpace(draft.SourceText) != ""
		finalGlyphs := sourceGlyphs(review.SourceText)
		hasReading, sharesGlyph := false, false
		for _, reading := range node.SourceReadings {
			if glyphs := sourceGlyphs(reading.Text); !reading.Truncated && glyphs != "" {
				hasReading = true
				sharesGlyph = sharesGlyph || strings.ContainsAny(finalGlyphs, glyphs)
			}
		}
		rejected := review.IsText != nil && !*review.IsText
		shortReadingMismatch := hasReading && !sharesGlyph && finalGlyphs != "" && utf8.RuneCountInString(finalGlyphs) <= 3
		measuredOutline := containsString(node.Uncertainty.Reasons, "measured_hollow_ink") &&
			node.Patches.SourceObservedInkPNGB64 != ""
		// The two visual passes share the same detector boxes. Agreement
		// on a fragment can still miss or misread the full printed mark.
		if !measuredOutline && !(rejected && (hasDraft || hasReading)) && !(!rejected && shortReadingMismatch) {
			continue
		}
		x0, y0 := node.BBox[0], node.BBox[1]
		x1, y1 := x0+node.BBox[2], y0+node.BBox[3]
		valid := true
		for _, point := range node.BubblePolygon {
			if len(point) != 2 {
				valid = false
				break
			}
			x0, y0 = min(x0, int(math.Floor(point[0]))), min(y0, int(math.Floor(point[1])))
			x1, y1 = max(x1, int(math.Ceil(point[0]))+1), max(y1, int(math.Ceil(point[1]))+1)
		}
		if !valid {
			continue
		}
		source := SourceNodeRequest{
			ID: node.ID, BBox: []int{x0, y0, x1 - x0, y1 - y0}, Enclosure: node.BubblePolygon,
			SourceTrailingMarkCount: node.SourceTrailingMarkCount, SourceExclamationCount: node.SourceExclamationCount,
		}
		if measuredOutline {
			source.outlineInk = node.Patches.SourceObservedInkPNGB64
			source.outlineROI = node.Patches.ROI
			if len(node.SourceReviewLines) > 1 {
				source.SourceLines = node.SourceReviewLines
				source.SourceReadings = node.SourceReviewReadings
			}
		}
		requests = append(requests, source)
	}
	return requests
}

func isolatedOutlinePNG(source image.Image, req SourceNodeRequest, band []int) (string, error) {
	roi := req.outlineROI
	if len(roi) != 4 || roi[2] <= 0 || roi[3] <= 0 {
		return "", fmt.Errorf("invalid measured outline ROI")
	}
	mask, err := png.Decode(base64.NewDecoder(base64.StdEncoding, strings.NewReader(req.outlineInk)))
	if err != nil {
		return "", err
	}
	if mask.Bounds().Dx() != roi[2] || mask.Bounds().Dy() != roi[3] {
		return "", fmt.Errorf("measured outline mask dimensions differ from ROI")
	}
	toPage := image.Pt(roi[0], roi[1]).Sub(mask.Bounds().Min)
	crop := mask.Bounds().Add(toPage).Intersect(source.Bounds())
	if len(band) == 4 {
		x, y, w, h := band[0], band[1], band[2], band[3]
		crop = crop.Intersect(image.Rect(x, y, x+w, y+h))
	}
	support := image.Rectangle{}
	for y := crop.Min.Y; y < crop.Max.Y; y++ {
		for x := crop.Min.X; x < crop.Max.X; x++ {
			if color.GrayModel.Convert(mask.At(x-toPage.X, y-toPage.Y)).(color.Gray).Y != 0 {
				support = support.Union(image.Rect(x, y, x+1, y+1))
			}
		}
	}
	if support.Empty() {
		return "", fmt.Errorf("measured outline mask has no ink")
	}
	isolated := image.NewGray(image.Rect(0, 0, support.Dx(), support.Dy()))
	for y := support.Min.Y; y < support.Max.Y; y++ {
		for x := support.Min.X; x < support.Max.X; x++ {
			ink := color.White
			if color.GrayModel.Convert(mask.At(x-toPage.X, y-toPage.Y)).(color.Gray).Y != 0 {
				isolated.Set(x-support.Min.X, y-support.Min.Y, source.At(x, y))
			} else {
				isolated.Set(x-support.Min.X, y-support.Min.Y, ink)
			}
		}
	}
	var pngBuffer strings.Builder
	encoder := base64.NewEncoder(base64.StdEncoding, &pngBuffer)
	if err := png.Encode(encoder, isolated); err != nil {
		return "", err
	}
	if err := encoder.Close(); err != nil {
		return "", err
	}
	return pngBuffer.String(), nil
}

func sourceResultIssue(request SourceNodeRequest, result dom.SourceTranscription) string {
	if result.ID != request.ID || result.IsText == nil {
		return "source identity and explicit is_text decision are required"
	}
	if len(result.LineTexts) != max(1, len(request.SourceLines)) {
		return "line_texts must contain exactly one entry for each supplied source line (one bbox entry when no lines exist)"
	}
	if len(result.LineOrder) != len(result.LineTexts) {
		return "line_order must list every source line index exactly once"
	}
	seen := make([]bool, len(result.LineTexts))
	for _, index := range result.LineOrder {
		if index < 0 || index >= len(seen) || seen[index] {
			return "line_order must be a permutation of source line indices"
		}
		seen[index] = true
	}
	text := strings.TrimSpace(strings.Join(result.LineTexts, "\n"))
	if request.SourceExclamationCount > 0 && (!*result.IsText || !isExactExclamationGroup(text, request.SourceExclamationCount)) {
		return fmt.Sprintf("the source contains %d independently measured exclamation marks, one per supplied stem and dot", request.SourceExclamationCount)
	}
	if count := request.NeighborExclamationCount; count > 0 && trailingExclamationCount(transcribedSource(result)) >= count {
		return fmt.Sprintf("the adjacent set of %d exclamation marks belongs to another source node", count)
	}
	if request.ProtectedCaptionOrdinal && *result.IsText {
		source := transcribedSource(result)
		if prefix := captionOrdinal.FindStringSubmatch(source); len(prefix) > 0 &&
			captionBodyStartsAfterOrdinal(request.SourceReadings, strings.TrimSpace(source[len(prefix[1]):])) {
			return "the decorative panel number is outside the owned lines and must be omitted; keep inline numbers inside the writing"
		}
	}
	if *result.IsText && text == "" {
		return "actual writing requires a nonempty transcription"
	}
	if !*result.IsText && (text != "" || strings.TrimSpace(result.Reason) == "") {
		return "non-writing requires empty line texts and a visual reason"
	}
	return ""
}

func transcribedSource(result dom.SourceTranscription) string {
	lines := make([]string, len(result.LineOrder))
	for i, index := range result.LineOrder {
		lines[i] = result.LineTexts[index]
	}
	return strings.TrimSpace(strings.Join(lines, "\n"))
}

// Boxes may include padding from a neighboring column. Require distinct
// center lines and a shared horizontal band at least one column width tall.
// Stacked fragments, ruby and multi-row layouts keep the visual reading order.
func mangaColumnOrder(profile string, node NodeTranslationRequest) []int {
	lines := node.SourceLines
	if profile != "manga_rtl" || len(lines) < 2 || len(node.RubyPairs) != 0 || node.ReviewOutlinedContinuation {
		return nil
	}
	switch node.BubbleSemantics {
	case "speech_oval", "shout_spiky", "thought_cloud", "narration_box":
	default:
		return nil
	}
	order := make([]int, len(lines))
	top, bottom, minWidth := math.MinInt, math.MaxInt, math.MaxInt
	for i, box := range lines {
		if len(box) != 4 || box[2] <= 0 || box[3] <= box[2] {
			return nil
		}
		top, bottom = max(top, box[1]), min(bottom, box[1]+box[3])
		minWidth = min(minWidth, box[2])
		order[i] = i
	}
	if bottom-top < minWidth {
		return nil
	}
	slices.SortFunc(order, func(a, b int) int { return lines[b][0] - lines[a][0] })
	for i := 1; i < len(order); i++ {
		right, left := lines[order[i-1]], lines[order[i]]
		if 2*left[0]+left[2] >= 2*right[0] || 2*right[0]+right[2] <= 2*(left[0]+left[2]) {
			return nil
		}
	}
	return order
}

// Nested line crops claim the same ink twice. For a single enclosed block
// the transcriber can read the original crop as one paragraph instead.
func hasNestedSourceLines(lines [][]int) bool {
	var boxes []image.Rectangle
	for _, line := range lines {
		if len(line) != 4 || line[2] <= 0 || line[3] <= 0 {
			continue
		}
		box := image.Rect(line[0], line[1], line[0]+line[2], line[1]+line[3])
		for _, other := range boxes {
			// Identical detector boxes can represent separate balloon lobes.
			if box != other && (box.In(other) || other.In(box)) {
				return true
			}
		}
		boxes = append(boxes, box)
	}
	return false
}

func (c *Compiler) transcribeMegaNodes(ctx context.Context, st *store.Store, workID int64, chapter string, index int, page *dom.PageDOM, raw []byte, requests []NodeTranslationRequest) error {
	limit := c.cfg.LLMSourceLineBatchSize
	if limit <= 0 {
		return nil
	}
	var megaIndices []int
	var megaRequests []NodeTranslationRequest
	for i, req := range requests {
		if len(req.SourceLines) > limit {
			megaIndices = append(megaIndices, i)
			megaRequests = append(megaRequests, req)
		}
	}
	if len(megaRequests) == 0 {
		return nil
	}
	if err := c.transcribePage(ctx, st, workID, chapter, index, page, raw, megaRequests); err != nil {
		return err
	}
	for j, origIdx := range megaIndices {
		requests[origIdx] = megaRequests[j]
	}
	return nil
}

// Save successful source batches independently of translation. An upstream
// interruption must not force a second, potentially different reading of them.
func (c *Compiler) transcribePage(ctx context.Context, st *store.Store, workID int64, chapter string, index int, page *dom.PageDOM, raw []byte, requests []NodeTranslationRequest) error {
	sources := sourceNodeRequests(requests)
	for i, node := range requests {
		if page.FormatProfile == "manga_rtl" && (node.BubbleSemantics == "speech_oval" || node.BubbleSemantics == "shout_spiky") &&
			len(node.RubyPairs) == 0 && !node.ReviewOutlinedContinuation && node.SourceExclamationCount == 0 &&
			c.cfg.LLMSourceLineBatchSize >= len(node.SourceLines) && hasNestedSourceLines(node.SourceLines) {
			sources[i].SourceLines, sources[i].SourceReadings, sources[i].SourceQuadrilaterals = nil, nil, nil
		}
	}
	contextBytes, err := json.Marshal(struct {
		Sources         []SourceNodeRequest
		Endpoint, Model string
		ReasoningEffort string
		LineBatchSize   int
		Image           [32]byte
		Implementation  [3][32]byte
	}{sources, c.cfg.LLMBaseURL, c.cfg.LLMModel, c.cfg.LLMReasoningEffort, c.cfg.LLMSourceLineBatchSize, sha256.Sum256(raw), [3][32]byte{sha256.Sum256(compilerImplementation), sha256.Sum256(transcriptionImplementation), sha256.Sum256(visionImplementation)}})
	if err != nil {
		return err
	}
	hash := fmt.Sprintf("%x", sha256.Sum256(contextBytes))
	if page.RecognitionProgress == nil || page.RecognitionProgress.ContextHash != hash {
		page.RecognitionProgress = &dom.RecognitionProgress{ContextHash: hash, Results: make(map[string]json.RawMessage), LineParts: make(map[string]map[int]dom.SourceTranscription)}
	}
	progress := page.RecognitionProgress
	results := make(map[string]dom.SourceTranscription, len(sources))
	var pending []SourceNodeRequest
	for _, request := range sources {
		if saved := progress.Results[request.ID]; len(saved) > 0 {
			var result dom.SourceTranscription
			if err := json.Unmarshal(saved, &result); err != nil {
				return err
			}
			if issue := sourceResultIssue(request, result); issue != "" {
				return fmt.Errorf("stored source %s: %s", request.ID, issue)
			}
			results[request.ID] = result
		} else {
			if c.cfg.LLMSourceLineBatchSize > 0 && len(request.SourceLines) > c.cfg.LLMSourceLineBatchSize {
				result, err := c.transcribePartitionedSource(ctx, request, progress, func() error {
					return st.SaveRecognitionProgress(ctx, workID, chapter, index, progress)
				})
				if err != nil {
					return err
				}
				results[request.ID] = result
			} else {
				pending = append(pending, request)
			}
		}
	}
	limit := c.cfg.LLMBatchSize
	if limit <= 0 {
		limit = max(1, len(pending))
	}
	for start := 0; start < len(pending); start += limit {
		batch := pending[start:min(start+limit, len(pending))]
		started := time.Now()
		log.Printf("[narrative] transcribing %d source nodes", len(batch))
		observed, err := c.backend.TranscribeNodes(ctx, batch)
		if err != nil {
			return err
		}
		expected := make(map[string]SourceNodeRequest, len(batch))
		for _, request := range batch {
			expected[request.ID] = request
		}
		seen := make(map[string]bool)
		for _, result := range observed {
			request, known := expected[result.ID]
			if !known || seen[result.ID] {
				return fmt.Errorf("source transcription returned unknown or duplicate node %q", result.ID)
			}
			seen[result.ID] = true
			if issue := sourceResultIssue(request, result); issue != "" {
				return fmt.Errorf("source transcription %s: %s", result.ID, issue)
			}
			results[result.ID] = result
			encoded, err := json.Marshal(result)
			if err != nil {
				return err
			}
			progress.Results[result.ID] = encoded
		}
		if err := st.SaveRecognitionProgress(ctx, workID, chapter, index, progress); err != nil {
			return err
		}
		if len(seen) != len(batch) {
			return fmt.Errorf("source transcription omitted %d nodes", len(batch)-len(seen))
		}
		log.Printf("[narrative] transcribed %d source nodes in %s", len(batch), time.Since(started).Round(time.Millisecond))
	}
	for i := range requests {
		result := results[requests[i].ID]
		if *result.IsText {
			// Retain the provider's permutation in the recognition checkpoint.
			// The locked source used for translation follows unambiguous ink geometry.
			if order := mangaColumnOrder(page.FormatProfile, requests[i]); order != nil && len(order) == len(result.LineTexts) {
				result.LineOrder = order
			}
			requests[i].SourceText = transcribedSource(result)
			requests[i].SourceTextLocked = true
			requests[i].Phonology = ExtractPhonologicalFeatures(requests[i].SourceText)
		}
	}
	return nil
}

func sourceLinePart(source SourceNodeRequest, start, end int) (SourceNodeRequest, error) {
	part := SourceNodeRequest{ID: fmt.Sprintf("%s/lines/%d", source.ID, start), BBox: source.BBox,
		SourceLines: source.SourceLines[start:end]}
	if end == len(source.SourceLines) {
		part.SourceTrailingMarkCount = source.SourceTrailingMarkCount
		part.NeighborExclamationCount = source.NeighborExclamationCount
	}
	if source.SourceExclamationCount == len(source.SourceLines) {
		part.SourceExclamationCount = end - start
	}
	if len(source.SourceQuadrilaterals) > 0 {
		if len(source.SourceQuadrilaterals) != len(source.SourceLines) {
			return part, fmt.Errorf("source %s quadrilaterals do not match owned lines", source.ID)
		}
		part.SourceQuadrilaterals = source.SourceQuadrilaterals[start:end]
	}
	for _, reading := range source.SourceReadings {
		if reading.LineIndex >= start && reading.LineIndex < end {
			reading.LineIndex -= start
			part.SourceReadings = append(part.SourceReadings, reading)
		}
	}
	return part, nil
}

// Read all owned lines in bounded inference tasks, checkpoint each real part,
// then ask only for global reading order. Ordering cannot rewrite any glyphs.
func (c *Compiler) transcribePartitionedSource(ctx context.Context, request SourceNodeRequest, progress *dom.RecognitionProgress, save func() error) (dom.SourceTranscription, error) {
	if progress.LineParts == nil {
		progress.LineParts = make(map[string]map[int]dom.SourceTranscription)
	}
	parts := progress.LineParts[request.ID]
	if parts == nil {
		parts = make(map[int]dom.SourceTranscription)
		progress.LineParts[request.ID] = parts
	}
	isText := false
	result := dom.SourceTranscription{ID: request.ID, IsText: &isText, LineTexts: make([]string, len(request.SourceLines))}
	var reasons []string
	for start := 0; start < len(request.SourceLines); start += c.cfg.LLMSourceLineBatchSize {
		end := min(start+c.cfg.LLMSourceLineBatchSize, len(request.SourceLines))
		part, err := sourceLinePart(request, start, end)
		if err != nil {
			return result, err
		}
		observed, saved := parts[start]
		if !saved {
			log.Printf("[narrative] transcribing source %s lines [%d,%d) of %d", request.ID, start, end, len(request.SourceLines))
			response, err := c.backend.TranscribeNodes(ctx, []SourceNodeRequest{part})
			if err != nil {
				return result, fmt.Errorf("source %s lines [%d,%d): %w", request.ID, start, end, err)
			}
			if len(response) != 1 {
				return result, fmt.Errorf("source %s part returned %d nodes, expected one", request.ID, len(response))
			}
			observed = response[0]
		}
		if issue := sourceResultIssue(part, observed); issue != "" {
			return result, fmt.Errorf("source %s lines [%d,%d): %s", request.ID, start, end, issue)
		}
		if !saved {
			parts[start] = observed
			if err := save(); err != nil {
				return result, err
			}
		}
		copy(result.LineTexts[start:end], observed.LineTexts)
		isText = isText || *observed.IsText
		if observed.Reason != "" {
			reasons = append(reasons, fmt.Sprintf("lines [%d,%d): %s", start, end, observed.Reason))
		}
	}
	log.Printf("[narrative] ordering all %d locked source lines for %s", len(result.LineTexts), request.ID)
	order, err := c.backend.OrderSourceLines(ctx, request, result.LineTexts)
	if err != nil {
		return result, fmt.Errorf("source %s global order: %w", request.ID, err)
	}
	if order.ID != request.ID {
		return result, fmt.Errorf("source order returned wrong node ID %s", order.ID)
	}
	result.LineOrder = order.LineOrder
	result.Reason = strings.Join(append(reasons, order.Reason), "\n")
	if issue := sourceResultIssue(request, result); issue != "" {
		return result, fmt.Errorf("assembled source %s: %s", request.ID, issue)
	}
	encoded, err := json.Marshal(result)
	if err != nil {
		return result, err
	}
	progress.Results[request.ID] = encoded
	if err := save(); err != nil {
		return result, err
	}
	return result, nil
}

type SourceLineOrder struct {
	ID        string `json:"id"`
	LineOrder []int  `json:"line_order"`
	Reason    string `json:"reason"`
}

func (b *OpenAICompatibleBackend) OrderSourceLines(ctx context.Context, request SourceNodeRequest, lineTexts []string) (SourceLineOrder, error) {
	raw, ok := ctx.Value(pageImageKey{}).([]byte)
	if !ok || len(raw) == 0 {
		return SourceLineOrder{}, errors.New("source ordering requires original page pixels")
	}
	source, err := decodePageImage(ctx, raw)
	if err != nil {
		return SourceLineOrder{}, err
	}
	geometry := []NodeTranslationRequest{{ID: request.ID, BBox: request.BBox, SourceLines: request.SourceLines}}
	overviewJPEG, err := buildSceneOverviewJPEG(source, geometry)
	if err != nil {
		return SourceLineOrder{}, err
	}
	payload, err := json.Marshal(map[string]any{"node": request, "locked_line_texts": lineTexts})
	if err != nil {
		return SourceLineOrder{}, err
	}
	content := []map[string]any{
		{"type": "text", "text": string(payload)},
		{"type": "image_url", "image_url": map[string]string{"url": "data:image/jpeg;base64," + base64.StdEncoding.EncodeToString(overviewJPEG), "detail": "auto"}},
	}
	crops, err := nodeImageEvidenceFromImage(source, geometry)
	if err != nil {
		return SourceLineOrder{}, err
	}
	content = append(content, crops...)
	count := len(lineTexts)
	format := map[string]any{"type": "json_schema", "json_schema": map[string]any{
		"name": "comic_source_reading_order", "strict": true,
		"schema": map[string]any{"type": "object", "additionalProperties": false,
			"required": []string{"id", "line_order", "reason"},
			"properties": map[string]any{
				"id":         map[string]any{"type": "string", "enum": []string{request.ID}},
				"line_order": map[string]any{"type": "array", "items": map[string]any{"type": "integer", "minimum": 0, "maximum": count - 1}, "minItems": count, "maxItems": count},
				"reason":     map[string]string{"type": "string"},
			},
		},
	}}
	prompt := `Determine only the global visual reading order of the supplied comic source lines. Source glyphs were independently transcribed in bounded groups, with original indices preserved. Do not translate, transcribe again, rewrite, omit or generate any line text. Use the complete source crop to resolve paragraph groups, titles, captions, columns and insets. Atlas packing and the detector's index order are not reading order. Return a permutation of EVERY zero-based source line_index, including empty/art-only/duplicate entries. locked_line_texts are immutable observations, not a new transcription task. Ground the order in actual page geometry and visible writing, preserving paragraph continuity. The reason should briefly explain the spatial grouping.`
	response, err := b.completeJSON(ctx, prompt, content, format, request)
	if err != nil {
		return SourceLineOrder{}, err
	}
	var result SourceLineOrder
	err = json.Unmarshal([]byte(extractJSONObject(response)), &result)
	return result, err
}

type keyedSources map[string]dom.SourceTranscription

func (s *keyedSources) UnmarshalJSON(raw []byte) error {
	results, err := decodeKeyedObject(raw, "sources", func(result dom.SourceTranscription) string { return result.ID })
	*s = results
	return err
}

func (b *OpenAICompatibleBackend) TranscribeNodes(ctx context.Context, requests []SourceNodeRequest) ([]dom.SourceTranscription, error) {
	raw, ok := ctx.Value(pageImageKey{}).([]byte)
	if !ok || len(raw) == 0 {
		return nil, errors.New("visual transcription requires original page pixels")
	}
	source, err := decodePageImage(ctx, raw)
	if err != nil {
		return nil, err
	}
	geometry := make([]NodeTranslationRequest, len(requests))
	for i, r := range requests {
		geometry[i] = NodeTranslationRequest{ID: r.ID, BBox: r.BBox, SourceLines: r.SourceLines}
	}
	payload, err := json.Marshal(map[string]any{"nodes": requests})
	if err != nil {
		return nil, err
	}
	content := []map[string]any{{"type": "text", "text": string(payload)}}
	artworkCheck, _ := ctx.Value(artworkSourceCheckKey{}).(bool)
	if !artworkCheck {
		overviewJPEG, err := buildSceneOverviewJPEG(source, geometry)
		if err != nil {
			return nil, err
		}
		content = append(content, map[string]any{"type": "image_url", "image_url": map[string]string{"url": "data:image/jpeg;base64," + base64.StdEncoding.EncodeToString(overviewJPEG), "detail": "auto"}})
	}
	crops, err := nodeImageEvidenceFromImage(source, geometry)
	if err != nil {
		return nil, err
	}
	content = append(content, crops...)
	prompt := `You are a source-only comic transcription operator. Read visible glyphs, never translate, explain, complete a story, or rewrite wording into fluent prose.
Return the sources object keyed by every supplied node ID, each with matching id, explicit is_text, line_texts, line_order and reason.
line_texts has exactly one entry per zero-based source line_index, in the supplied order; if no source_lines exist, return one entry for the bbox. Empty entries are allowed for regions without writing. A false is_text requires all entries empty and a visual reason. Any writing including labels, numbers, small notes and sound effects counts as text.
The detector's line_index order can be wrong. Keep line_texts indexed by the original supplied index so evidence remains traceable. Separately return line_order: a permutation of all these indices in the actual visual reading order (top to bottom for horizontal rows and for fragments of the same vertical column, right to left between Japanese columns). Resolve paragraph groups from the complete crop. Do not reorder line_texts themselves. Include indices of empty duplicate/art-only entries too; they contain no glyphs to translate.
source_lines and source_quadrilaterals define owned writing. bbox includes context: do not transcribe neighboring nodes. For overlapping owned crops record each visible glyph once, leaving duplicate-only entries empty. Inspect the complete crop to distinguish separate columns and punctuation from illustration. If protected_caption_ordinal is true, the separate decorative panel number is outside the owned writing. Omit it and keep inline digits in the caption body.
source_readings are fallible independent OCR observations, not an answer key. Resolve disagreements using the native line pixels. Null confidence is unreported probability, not certainty; truncated means the observation is incomplete. Do not copy an OCR hallucination from a decorative mark. Preserve visible punctuation, anonymous symbols, small kana, digits and exact negation. Never add conventional endings, implied laughter, names, or explanatory words absent from the image. Do not silently drop difficult visible writing. This pass has no target language or translation draft.`
	if artworkCheck {
		prompt += " Check whether the strokes in each owned line form a printed glyph or continue the surrounding drawing. Use the wider crop to trace those contours. Count isolated legible characters, punctuation and sound effects as writing. If only illustration or texture is visible return is_text:false. Identify the visible evidence in reason."
	}
	for _, request := range requests {
		if request.outlineInk == "" {
			continue
		}
		isolated, err := isolatedOutlinePNG(source, request, nil)
		if err != nil {
			return nil, fmt.Errorf("node %s outline crop: %w", request.ID, err)
		}
		content = append(content,
			map[string]any{"type": "text", "text": "Auxiliary view of measured original ink for " + request.ID + ". White elsewhere suppresses nearby illustration. Compare with the unmodified crop. Read one visible glyph at a time and count detached punctuation. Do not infer a glyph or a repetition from the scene."},
			map[string]any{"type": "image_url", "image_url": map[string]string{"url": "data:image/png;base64," + isolated, "detail": "high"}},
		)
		if len(request.SourceLines) > 1 {
			for index, band := range request.SourceLines {
				isolated, err := isolatedOutlinePNG(source, request, band)
				if err != nil {
					return nil, fmt.Errorf("node %s outline fragment %d: %w", request.ID, index, err)
				}
				content = append(content,
					map[string]any{"type": "text", "text": fmt.Sprintf("Measured fragment %d for %s in top-to-bottom order. Read only the marks in this crop into line_texts[%d]. A fragment may contain a small kana or more than one printed mark.", index, request.ID, index)},
					map[string]any{"type": "image_url", "image_url": map[string]string{"url": "data:image/png;base64," + isolated, "detail": "high"}},
				)
			}
		}
	}
	for _, request := range requests {
		if len(request.Enclosure) > 0 {
			prompt += " For a node with an enclosure, its estimated polygon vertices are in page coordinates. Follow the printed outline in the native crop; the estimated polygon may cut around dark glyphs touching its edge. Read all writing belonging to the original enclosure, including tiny or large hollow lettering. Distinguish the lettering from nearby artwork. If measured fragments are supplied, read each isolated fragment into its indexed entry without shifting strokes between boxes. Without fragments, put the enclosure's text in its single line_texts entry. Omit adjacent writing."
			break
		}
	}
	for _, request := range requests {
		if request.SourceTrailingMarkCount >= 3 {
			prompt += " A source_trailing_mark_count is an observed group of trailing dots on this node. Inspect its line crop and preserve the exact visible dot count. One … denotes three dots."
			break
		}
	}
	for _, request := range requests {
		if request.SourceExclamationCount > 0 {
			prompt += " A positive source_exclamation_count counts measured outlined stems with detached aligned dots. Inspect every crop and preserve those exclamation marks exactly once, one per owned line."
			break
		}
	}
	for _, request := range requests {
		if request.NeighborExclamationCount > 0 {
			prompt += " A positive neighbor_exclamation_count refers to marks aligned below the crop that belong to a different indexed node. Omit them from this transcription."
			break
		}
	}
	response, err := b.completeJSON(ctx, prompt, content, sourceResponseFormat(requests), requests)
	if err != nil {
		return nil, err
	}
	var batch struct {
		Sources *keyedSources `json:"sources"`
	}
	if err := json.Unmarshal([]byte(extractJSONObject(response)), &batch); err != nil {
		return nil, fmt.Errorf("invalid source JSON: %w", err)
	}
	if batch.Sources == nil {
		return nil, errors.New("required sources object is missing or null")
	}
	results := make([]dom.SourceTranscription, 0, len(*batch.Sources))
	for _, result := range *batch.Sources {
		results = append(results, result)
	}
	return results, nil
}

func sourceResponseFormat(requests []SourceNodeRequest) map[string]any {
	properties := make(map[string]any, len(requests))
	ids := make([]string, len(requests))
	for i, r := range requests {
		ids[i] = r.ID
		count := max(1, len(r.SourceLines))
		properties[r.ID] = map[string]any{
			"type": "object", "additionalProperties": false,
			"required": []string{"id", "is_text", "line_texts", "line_order", "reason"},
			"properties": map[string]any{
				"id":         map[string]any{"type": "string", "enum": []string{r.ID}},
				"is_text":    map[string]string{"type": "boolean"},
				"reason":     map[string]string{"type": "string"},
				"line_texts": map[string]any{"type": "array", "items": map[string]string{"type": "string"}, "minItems": count, "maxItems": count},
				"line_order": map[string]any{"type": "array", "items": map[string]any{"type": "integer", "minimum": 0, "maximum": count - 1}, "minItems": count, "maxItems": count},
			},
		}
	}
	return map[string]any{"type": "json_schema", "json_schema": map[string]any{
		"name": "comic_source_transcription", "strict": true,
		"schema": map[string]any{"type": "object", "additionalProperties": false, "required": []string{"sources"},
			"properties": map[string]any{"sources": map[string]any{"type": "object", "additionalProperties": false, "required": ids, "properties": properties}},
		},
	}}
}
