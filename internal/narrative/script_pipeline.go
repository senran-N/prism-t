package narrative

import (
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"slices"
	"sort"
	"strings"
	"time"
	"unicode/utf8"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

// PerceivedNode captures visual Stage-1 observations for a single candidate region.
type PerceivedNode struct {
	ID             string `json:"id"`
	IsText         bool   `json:"is_text"`
	KeepOriginal   bool   `json:"keep_original,omitempty"`
	Role           string `json:"role"` // dialogue | thought | narration | sfx | sign | non_text
	SourceText     string `json:"source_text"`
	Speaker        string `json:"speaker"`
	SceneCue       string `json:"scene_cue"`
	Reason         string `json:"reason"`
	CaptionOrdinal string `json:"caption_ordinal,omitempty"`
}

// PagePerception is the ordered Stage-1 output for one page.
type PagePerception struct {
	Nodes        []PerceivedNode `json:"nodes"`
	ReadingOrder []string        `json:"reading_order,omitempty"`
}

// PageScriptSnapshot summarizes one Stage-1-perceived page for the Stage-2 chapter planner.
type PageScriptSnapshot struct {
	PageIndex int                    `json:"page_index"`
	Filename  string                 `json:"filename,omitempty"`
	Lines     []ChapterSnapshotEntry `json:"lines"`
}

type ChapterSnapshotEntry struct {
	ID         string `json:"id"`
	Panel      *int   `json:"panel,omitempty"`
	Role       string `json:"role"`
	Speaker    string `json:"speaker,omitempty"`
	SceneCue   string `json:"scene_cue,omitempty"`
	SourceText string `json:"source_text"`
}

type CharacterProfileBrief struct {
	NameRaw     string `json:"name_raw"`
	NameTarget  string `json:"name_target"`
	FirstPerson string `json:"first_person,omitempty"`
	SpeechStyle string `json:"speech_style,omitempty"`
}

type CharacterRelationBrief struct {
	FromName     string `json:"from_name"`
	ToName       string `json:"to_name"`
	Honorific    string `json:"honorific,omitempty"`
	RegisterNote string `json:"register_note,omitempty"`
}

type GlossaryBrief struct {
	Source string `json:"source"`
	Target string `json:"target"`
	Kind   string `json:"kind,omitempty"` // person | group | place | term
	Notes  string `json:"notes,omitempty"`
}

type ChapterPlanInput struct {
	TargetLanguage     string                   `json:"target_language"`
	TranslationStyle   string                   `json:"translation_style,omitempty"`
	TranslationContext string                   `json:"translation_context,omitempty"`
	ExistingSummary    string                   `json:"existing_summary,omitempty"`
	ExistingCharacters []CharacterProfileBrief  `json:"existing_characters,omitempty"`
	ExistingRelations  []CharacterRelationBrief `json:"existing_relations,omitempty"`
	ExistingGlossary   []GlossaryBrief          `json:"existing_glossary,omitempty"`
	Pages              []PageScriptSnapshot     `json:"pages"`
}

type ChapterPlan struct {
	Characters     []CharacterProfileBrief  `json:"characters"`
	Relations      []CharacterRelationBrief `json:"relations"`
	Glossary       []GlossaryBrief          `json:"glossary"`
	ChapterSummary string                   `json:"chapter_summary"`
}

// ScriptNodeInput is one ordered node sent into Stage-3 whole-page script localization.
type ScriptNodeInput struct {
	Index                   int                  `json:"badge"`
	ID                      string               `json:"-"`
	Panel                   *int                 `json:"panel,omitempty"`
	Role                    string               `json:"role"`
	Track                   string               `json:"track,omitempty"`
	Speaker                 string               `json:"speaker,omitempty"`
	Addressee               string               `json:"addressee,omitempty"`
	FirstPersonRule         string               `json:"first_person_rule,omitempty"`
	SpeechStyleRule         string               `json:"speech_style_rule,omitempty"`
	RelationHonorific       string               `json:"relation_honorific,omitempty"`
	SceneCue                string               `json:"scene_cue,omitempty"`
	SourceText              string               `json:"source_text"`
	RequiredNames           []dom.NameBinding    `json:"required_names,omitempty"`
	RubyPairs               []dom.RubyPair       `json:"ruby_pairs,omitempty"`
	Phonology               PhonologicalFeatures `json:"phonology,omitzero"`
	DiscourseHint           string               `json:"discourse_hint,omitempty"`
	CharBudgetMax           int                  `json:"char_budget_max,omitempty"`
	ProtectedCaptionOrdinal bool                 `json:"protected_caption_ordinal,omitempty"`
	CaptionOrdinal          string               `json:"caption_ordinal,omitempty"`
	DraftTranslation        string               `json:"draft_translation,omitempty"`
	Correction              string               `json:"correction,omitempty"`
}

type NextPagePreviewLine struct {
	Role       string `json:"role,omitempty"`
	Speaker    string `json:"speaker,omitempty"`
	SourceText string `json:"source_text"`
}

type ScriptLocalizationInput struct {
	SourceLanguage     string                   `json:"source_language,omitempty"`
	TargetLanguage     string                   `json:"target_language"`
	TranslationStyle   string                   `json:"translation_style,omitempty"`
	TranslationContext string                   `json:"translation_context,omitempty"`
	FormatProfile      string                   `json:"format_profile,omitempty"`
	ChapterSummary     string                   `json:"chapter_summary,omitempty"`
	Characters         []CharacterProfileBrief  `json:"characters,omitempty"`
	Relations          []CharacterRelationBrief `json:"relations,omitempty"`
	Glossary           []GlossaryBrief          `json:"glossary,omitempty"`
	PrecedingDialogue  []store.DialogueTurn     `json:"preceding_dialogue,omitempty"`
	NextPagePreview    []NextPagePreviewLine    `json:"next_page_preview,omitempty"`
	PageScript         []ScriptNodeInput        `json:"page_script,omitempty"`
	Nodes              []ScriptNodeInput        `json:"nodes"`
	AuditMode          bool                     `json:"-"`
	RepairMode         bool                     `json:"-"`
	overview           func() (string, error)
}

type ScriptTurnResult struct {
	ID             string            `json:"id"`
	TargetSegments []string          `json:"target_segments"`
	Rubies         []RubyTranslation `json:"rubies"`
}

// PageCompileOptions carries optional chapter-window state from the Orchestrator
// so batch chapter translation skips redundant per-page Stage-1/Stage-2 work and
// receives cross-page lookahead context.
type PageCompileOptions struct {
	// Preview uses chapter context without updating checkpoints, cast or glossary.
	Preview           bool
	AlreadyPerceived  bool
	SkipChapterPlan   bool
	TargetLang        string
	PrecedingDialogue []store.DialogueTurn
	NextPagePreview   []NextPagePreviewLine
}

type compileOptionsKey struct{}
type targetLangOverrideKey struct{}

// WithPageCompileOptions attaches chapter-window pipeline options to ctx.
func WithPageCompileOptions(ctx context.Context, opts PageCompileOptions) context.Context {
	return context.WithValue(ctx, compileOptionsKey{}, opts)
}

func pageCompileOptionsFromContext(ctx context.Context) PageCompileOptions {
	opts, _ := ctx.Value(compileOptionsKey{}).(PageCompileOptions)
	return opts
}

// BuildWindowPrecedingDialogue extracts trailing Stage-1 perceived dialogue lines
// from an immediately preceding page in the same concurrent chapter window so
// parallel Stage-3 localization preserves cross-page dialogue continuity.
func BuildWindowPrecedingDialogue(pageDOM *dom.PageDOM, maxTurns int) []store.DialogueTurn {
	if pageDOM == nil || len(pageDOM.Nodes) == 0 {
		return nil
	}
	if maxTurns <= 0 {
		maxTurns = 6
	}
	ordered := slices.Clone(pageDOM.Nodes)
	sort.SliceStable(ordered, func(i, j int) bool { return ordered[i].ReadingOrder < ordered[j].ReadingOrder })
	turns := make([]store.DialogueTurn, 0, len(ordered))
	for _, n := range ordered {
		if n.KeepOriginal {
			continue
		}
		src := strings.TrimSpace(n.SourceText)
		if src == "" {
			continue
		}
		role := effectiveVisualRole(n.BubbleKind, n.VisualRole)
		if role == "sfx" || role == "non_text" {
			continue
		}
		spk := strings.TrimSpace(n.SpeakerCue)
		if spk == "" {
			spk = strings.TrimSpace(n.SpeakerClusterID)
		}
		turns = append(turns, store.DialogueTurn{
			Speaker:    spk,
			SourceText: src,
			TargetText: strings.TrimSpace(n.TargetText),
		})
	}
	if len(turns) > maxTurns {
		turns = turns[len(turns)-maxTurns:]
	}
	return turns
}

// BuildNextPagePreview extracts the leading readable source lines of a perceived
// next page so Stage 3 can handle cross-page sentence continuations smoothly.
func BuildNextPagePreview(pageDOM *dom.PageDOM, maxLines int) []NextPagePreviewLine {
	if pageDOM == nil || len(pageDOM.Nodes) == 0 {
		return nil
	}
	if maxLines <= 0 {
		maxLines = 4
	}
	ordered := slices.Clone(pageDOM.Nodes)
	sort.SliceStable(ordered, func(i, j int) bool { return ordered[i].ReadingOrder < ordered[j].ReadingOrder })
	out := make([]NextPagePreviewLine, 0, min(maxLines, len(ordered)))
	for _, n := range ordered {
		if n.KeepOriginal {
			continue
		}
		src := strings.TrimSpace(n.SourceText)
		if src == "" {
			continue
		}
		role := effectiveVisualRole(n.BubbleKind, n.VisualRole)
		if role == "sfx" || role == "non_text" {
			continue
		}
		out = append(out, NextPagePreviewLine{
			Role:       role,
			Speaker:    strings.TrimSpace(n.SpeakerCue),
			SourceText: src,
		})
		if len(out) >= maxLines {
			break
		}
	}
	return out
}

func effectiveVisualRole(bubbleKind, visualRole string) string {
	switch strings.ToLower(strings.TrimSpace(visualRole)) {
	case "dialogue", "thought", "narration", "sfx", "sign", "non_text":
		return strings.ToLower(strings.TrimSpace(visualRole))
	}
	switch bubbleKind {
	case "speech_oval", "shout_spiky":
		return "dialogue"
	case "thought_cloud":
		return "thought"
	case "narration_box":
		return "narration"
	case "floating_sfx":
		return "sfx"
	case "diegetic_surface":
		return "sign"
	default:
		return "dialogue"
	}
}

// PerceivePageDOM runs Stage 1 (visual perception, transcription, false-positive
// rejection, role correction, speaker/scene cues, and visual reading-order repair)
// on pageDOM in place. Safe to call ahead of time across a multi-page chapter window.
func (c *Compiler) PerceivePageDOM(
	ctx context.Context,
	st *store.Store,
	workID int64,
	chapterTitle string,
	pageIndex int,
	pageDOM *dom.PageDOM,
	rawPNG []byte,
) error {
	c = c.snapshot()
	if c.backend == nil {
		return ErrNoTranslationBackend
	}
	if pageDOM == nil || len(pageDOM.Nodes) == 0 {
		return nil
	}

	if !c.cfg.LLMVision || len(rawPNG) == 0 {
		return nil
	}

	return c.perceivePageDOM(withPageImage(ctx, rawPNG), st, workID, chapterTitle, pageIndex, pageDOM, rawPNG)
}

func (c *Compiler) perceivePageDOM(
	ctx context.Context,
	st *store.Store,
	workID int64,
	chapterTitle string,
	pageIndex int,
	pageDOM *dom.PageDOM,
	rawPNG []byte,
) error {
	opts := pageCompileOptionsFromContext(ctx)
	if opts.Preview {
		st = nil // Transcription and perception checkpoints belong to the whole page.
	}
	targetLang := strings.TrimSpace(opts.TargetLang)
	if targetLang == "" {
		targetLang = strings.TrimSpace(pageDOM.TargetLang)
	}
	if targetLang == "" {
		targetLang = strings.TrimSpace(c.cfg.TargetLang)
	}
	if targetLang != "" {
		ctx = context.WithValue(ctx, targetLangOverrideKey{}, targetLang)
	}

	// Ensure nodes start sorted by current reading_order.
	sort.SliceStable(pageDOM.Nodes, func(i, j int) bool {
		return pageDOM.Nodes[i].ReadingOrder < pageDOM.Nodes[j].ReadingOrder
	})
	for i := range pageDOM.Nodes {
		if pageDOM.Nodes[i].KeepOriginal {
			continue
		}
		if strings.TrimSpace(pageDOM.Nodes[i].SourceText) == "" {
			pageDOM.Nodes[i].RecognitionPending = true
		}
	}

	requests := buildNodeTranslationRequests(pageDOM.Nodes, nil, nil, false, false)
	if len(requests) == 0 {
		return nil
	}

	// Run the independent transcription pass only for requested nodes. Keep
	// their positions so perception cannot overwrite their exact line records.
	var sourceNodes []NodeTranslationRequest
	var sourceIndices []int
	for i, r := range requests {
		limit := c.cfg.LLMSourceLineBatchSize
		if c.cfg.LLMSourcePrepass || (limit > 0 && len(r.SourceLines) > limit) {
			sourceIndices = append(sourceIndices, i)
			sourceNodes = append(sourceNodes, r)
		}
	}
	if len(sourceNodes) > 0 {
		if err := c.transcribePage(ctx, st, workID, chapterTitle, pageIndex, pageDOM, rawPNG, sourceNodes); err != nil {
			return fmt.Errorf("source transcription failed: %w", err)
		}
		for i, idx := range sourceIndices {
			requests[idx] = sourceNodes[i]
		}
	}
	// Check Stage-1 perception checkpoint in RecognitionProgress.
	perceptHash, err := perceptionContextHash(c.cfg, targetLang, pageDOM.FormatProfile, requests, rawPNG)
	if err != nil {
		return err
	}
	// Perception and source transcription have different inputs. Keep their
	// identities independent, including when only oversized nodes are locked.
	progress := pageDOM.RecognitionProgress
	var perception PagePerception
	if progress != nil && progress.PerceptionHash == perceptHash && json.Unmarshal(progress.Perception, &perception) == nil && validPerception(requests, perception.Nodes) {
		applyPerceptionToPageDOM(pageDOM, requests, perception)
		return nil
	}
	pCtx := context.WithValue(ctx, temperatureOverrideKey{}, 0.05)
	started := time.Now()
	perception, err = perceiveBatches(pCtx, c.backend, pageDOM.FormatProfile, requests, c.cfg.LLMBatchSize)
	if err != nil {
		return fmt.Errorf("stage-1 visual perception failed: %w", err)
	}
	log.Printf("[narrative] Stage-1 perceived %d nodes in %s", len(perception.Nodes), time.Since(started).Round(time.Millisecond))
	// Keep only source-only results for the current input. The other entries
	// below are observations, never inputs to a later source pass.
	next := &dom.RecognitionProgress{Results: make(map[string]json.RawMessage, len(requests))}
	if len(sourceIndices) > 0 {
		next.ContextHash = progress.ContextHash
		next.LineParts = progress.LineParts
		for _, idx := range sourceIndices {
			id := requests[idx].ID
			next.Results[id] = progress.Results[id]
		}
	}
	if err := savePerception(next, perceptHash, perception); err != nil {
		return err
	}
	pageDOM.RecognitionProgress = next
	if st != nil {
		if err := st.SaveRecognitionProgress(ctx, workID, chapterTitle, pageIndex, next); err != nil {
			return fmt.Errorf("save visual perception: %w", err)
		}
	}
	applyPerceptionToPageDOM(pageDOM, requests, perception)
	return nil
}

func validPerception(requests []NodeTranslationRequest, nodes []PerceivedNode) bool {
	return slices.EqualFunc(requests, nodes, func(req NodeTranslationRequest, node PerceivedNode) bool { return req.ID == node.ID })
}

func savePerception(progress *dom.RecognitionProgress, hash string, page PagePerception) error {
	encoded, err := json.Marshal(page)
	if err != nil {
		return err
	}
	// Source-only results retain every line and the provider's permutation.
	// Add inspectable transcripts only for nodes handled by perception alone.
	for _, pn := range page.Nodes {
		if _, exists := progress.Results[pn.ID]; exists {
			continue
		}
		text := strings.TrimSpace(pn.SourceText)
		isText := pn.IsText && pn.Role != "non_text" && text != ""
		lines := []string{}
		if isText {
			lines = strings.Split(text, "\n")
		}
		order := make([]int, len(lines))
		for j := range order {
			order[j] = j
		}
		result := dom.SourceTranscription{ID: pn.ID, IsText: &isText, LineTexts: lines, LineOrder: order, Reason: strings.TrimSpace(pn.Reason)}
		data, err := json.Marshal(result)
		if err != nil {
			return err
		}
		progress.Results[pn.ID] = data
	}
	progress.PerceptionHash = hash
	progress.Perception = encoded
	return nil
}

// Keep batch boundaries in layout order. Accept only a complete permutation
// within each batch so an invalid order cannot spoil other batches.
func batchReadingOrder(requests []NodeTranslationRequest, order []string) []string {
	if len(order) == len(requests) {
		remaining := make(map[string]bool, len(requests))
		for _, r := range requests {
			remaining[r.ID] = true
		}
		for _, id := range order {
			delete(remaining, id)
		}
		if len(remaining) == 0 {
			return order
		}
	}
	ids := make([]string, len(requests))
	for i, r := range requests {
		ids[i] = r.ID
	}
	return ids
}

func perceiveBatches(ctx context.Context, backend Backend, profile string, requests []NodeTranslationRequest, limit int) (PagePerception, error) {
	if limit <= 0 {
		limit = len(requests)
	}
	var page PagePerception
	for len(requests) > 0 {
		batch := requests[:min(limit, len(requests))]
		part, err := backend.PerceivePage(ctx, profile, batch)
		if err != nil {
			if len(batch) < 2 || ctx.Err() != nil || !errors.Is(err, errTranslationBatchLimit) {
				return PagePerception{}, err
			}
			limit = len(batch) / 2
			continue
		}
		if !validPerception(batch, part.Nodes) {
			return PagePerception{}, fmt.Errorf("stage-1 perception returned missing or misordered node IDs for %d requests", len(batch))
		}
		page.Nodes = append(page.Nodes, part.Nodes...)
		page.ReadingOrder = append(page.ReadingOrder, batchReadingOrder(batch, part.ReadingOrder)...)
		requests = requests[len(batch):]
	}
	return page, nil
}

func perceptionContextHash(cfg config.Config, targetLang, profile string, requests []NodeTranslationRequest, rawPNG []byte) (string, error) {
	payload, err := json.Marshal(struct {
		Profile         string
		TargetLang      string
		Requests        []NodeTranslationRequest
		Endpoint, Model string
		ReasoningEffort string
		PreserveArtText bool
		Image           [32]byte
		Implementation  [5][32]byte
	}{
		profile, targetLang, requests, cfg.LLMBaseURL, cfg.LLMModel, cfg.LLMReasoningEffort, cfg.PreserveArtText,
		sha256.Sum256(rawPNG),
		[5][32]byte{
			scriptPipelineDigest,
			compilerDigest,
			transcriptionDigest,
			visionDigest,
			dom.SurfaceTextFingerprint(),
		},
	})
	if err != nil {
		return "", err
	}
	return fmt.Sprintf("p1:%x", sha256.Sum256(payload)), nil
}

func applyPerceptionToPageDOM(pageDOM *dom.PageDOM, requests []NodeTranslationRequest, perception PagePerception) {
	reqByID := make(map[string]NodeTranslationRequest, len(requests))
	for _, r := range requests {
		reqByID[r.ID] = r
	}
	perByID := make(map[string]PerceivedNode, len(perception.Nodes))
	for _, p := range perception.Nodes {
		perByID[p.ID] = p
	}

	surviving := make([]dom.TextNode, 0, len(pageDOM.Nodes))
	for i := range pageDOM.Nodes {
		n := pageDOM.Nodes[i]
		if n.KeepOriginal {
			surviving = append(surviving, n)
			continue
		}
		p, ok := perByID[n.ID]
		if !ok {
			surviving = append(surviving, n)
			continue
		}
		req := reqByID[n.ID]
		// Respect measured exclamation groups: never drop independently measured exclamation marks.
		if req.SourceExclamationCount > 0 && !p.IsText {
			p.IsText = true
			p.Role = "sfx"
			p.SourceText = strings.Repeat("!", req.SourceExclamationCount)
		}
		if !p.IsText || p.Role == "non_text" || (!req.SourceTextLocked && strings.TrimSpace(p.SourceText) == "") {
			reason := strings.TrimSpace(p.Reason)
			if reason == "" {
				reason = "non_text_artwork"
			}
			pageDOM.RejectedRegions = append(pageDOM.RejectedRegions, dom.RejectedRegion{
				ID:                   n.ID,
				BBox:                 n.BBox,
				Reason:               reason,
				SourceLines:          n.SourceLines,
				SourceQuadrilaterals: n.SourceQuadrilaterals,
				SourceReadings:       n.SourceReadings,
			})
			continue
		}
		if p.KeepOriginal {
			reason := "keep_original"
			if r := strings.TrimSpace(p.Reason); r != "" {
				if r == "keep_original" || strings.HasPrefix(r, "keep_original:") {
					reason = r
				} else {
					reason = "keep_original:" + r
				}
			}
			pageDOM.RejectedRegions = append(pageDOM.RejectedRegions, dom.RejectedRegion{
				ID:                   n.ID,
				BBox:                 n.BBox,
				Reason:               reason,
				SourceLines:          n.SourceLines,
				SourceQuadrilaterals: n.SourceQuadrilaterals,
				SourceReadings:       n.SourceReadings,
			})
			continue
		}

		// Preserve locked transcription (mega-node or prepass) verbatim; otherwise adopt Stage-1 transcription.
		n.OCRText = n.SourceText
		if req.SourceTextLocked && strings.TrimSpace(req.SourceText) != "" {
			n.SourceText = req.SourceText
		} else {
			n.SourceText = strings.TrimSpace(p.SourceText)
		}
		if n.ProtectedCaptionOrdinal && strings.TrimSpace(p.CaptionOrdinal) != "" {
			n.CaptionOrdinal = strings.TrimSpace(p.CaptionOrdinal)
		}
		n.RecognitionPending = false
		n.SpeakerCue = strings.TrimSpace(p.Speaker)
		n.VisualContext = strings.TrimSpace(p.SceneCue)
		n.VisualRole = effectiveVisualRole(n.BubbleKind, p.Role)
		surviving = append(surviving, n)
	}

	// Scatter into the original non-artwork slots. Rejected regions have no
	// slot; a preset KeepOriginal node never participates in reordering.
	byID := make(map[string]int, len(surviving))
	for i, n := range surviving {
		if !n.KeepOriginal {
			byID[n.ID] = i
		}
	}
	if len(byID) > 1 {
		ordered := make([]dom.TextNode, 0, len(byID))
		for _, id := range perception.ReadingOrder {
			if i, ok := byID[id]; ok {
				ordered = append(ordered, surviving[i])
				delete(byID, id)
			}
		}
		if len(byID) == 0 {
			for i := range surviving {
				if !surviving[i].KeepOriginal {
					surviving[i] = ordered[0]
					ordered = ordered[1:]
				}
				surviving[i].ReadingOrder = i
			}
		}
	}
	pageDOM.Nodes = surviving
	pageDOM.Metrics.TotalNodes = len(surviving)
}

// PlanChapterWindow executes Stage 2 (chapter/window director pass) across 1..N
// perceived pages, establishing consistent character profiles, relations, glossary/names,
// and a rolling story summary persisted to SQLite without overwriting user edits.
func (c *Compiler) PlanChapterWindow(
	ctx context.Context,
	st *store.Store,
	workID int64,
	chapterTitle string,
	targetLang string,
	pages []PageScriptSnapshot,
) (ChapterPlan, error) {
	c = c.snapshot()
	if c.backend == nil {
		return ChapterPlan{}, ErrNoTranslationBackend
	}
	if len(pages) == 0 {
		return ChapterPlan{}, nil
	}
	if targetLang == "" {
		targetLang = c.cfg.TargetLang
	}

	// Skip planner if window has no meaningful non-SFX text to plan around.
	meaningfulLines := 0
	for _, pg := range pages {
		for _, line := range pg.Lines {
			if strings.TrimSpace(line.SourceText) != "" && line.Role != "sfx" {
				meaningfulLines++
			}
		}
	}
	if meaningfulLines == 0 {
		return ChapterPlan{}, nil
	}

	input := ChapterPlanInput{
		TargetLanguage:     targetLang,
		TranslationStyle:   effectiveStyleField(c.cfg.TranslationStyle),
		TranslationContext: strings.TrimSpace(c.cfg.TranslationContext),
		Pages:              pages,
	}
	if st != nil {
		if sum, err := st.GetChapterSummary(ctx, workID, chapterTitle); err == nil {
			input.ExistingSummary = sum
		}
		chars, err := st.ListCharacters(ctx, workID)
		if err == nil {
			charByID := make(map[int64]store.Character, len(chars))
			for _, ch := range chars {
				charByID[ch.ID] = ch
				if strings.TrimSpace(ch.NameRaw) == "" && strings.HasPrefix(ch.NameTarget, "角色#") {
					continue
				}
				input.ExistingCharacters = append(input.ExistingCharacters, CharacterProfileBrief{
					NameRaw:     ch.NameRaw,
					NameTarget:  ch.NameTarget,
					FirstPerson: ch.FirstPerson,
					SpeechStyle: ch.SpeechStyle,
				})
			}
			if rels, rErr := st.ListRelations(ctx, workID); rErr == nil {
				for _, rel := range rels {
					fromC, ok1 := charByID[rel.FromCharID]
					toC, ok2 := charByID[rel.ToCharID]
					if ok1 && ok2 {
						input.ExistingRelations = append(input.ExistingRelations, CharacterRelationBrief{
							FromName:     fromC.NameTarget,
							ToName:       toC.NameTarget,
							Honorific:    rel.HonorificTarget,
							RegisterNote: rel.RegisterNote,
						})
					}
				}
			}
		}
		seenTerm := make(map[string]bool)
		if allG, gErr := st.ListGlossary(ctx, workID); gErr == nil {
			for _, g := range allG {
				if g.SourceTerm != "" && g.TargetTerm != "" {
					seenTerm[g.SourceTerm] = true
					input.ExistingGlossary = append(input.ExistingGlossary, GlossaryBrief{
						Source: g.SourceTerm,
						Target: g.TargetTerm,
						Notes:  g.Notes,
					})
				}
			}
		}
		earliestPage := pages[0].PageIndex
		for _, pg := range pages[1:] {
			if pg.PageIndex < earliestPage {
				earliestPage = pg.PageIndex
			}
		}
		if prevNames, nErr := st.PreviousNameSpellings(ctx, workID, chapterTitle, earliestPage, targetLang); nErr == nil {
			for _, pn := range prevNames {
				if pn.Source != "" && pn.Target != "" && !seenTerm[pn.Source] {
					seenTerm[pn.Source] = true
					input.ExistingGlossary = append(input.ExistingGlossary, GlossaryBrief{
						Source: pn.Source,
						Target: pn.Target,
						Kind:   "person",
					})
				}
			}
		}
	}

	planCtx := context.WithValue(ctx, temperatureOverrideKey{}, 0.15)
	started := time.Now()
	log.Printf("[narrative] Stage-2 planning chapter context across %d page(s) (%d lines)", len(pages), meaningfulLines)
	plan, err := c.backend.PlanChapter(planCtx, targetLang, input)
	if err != nil {
		return ChapterPlan{}, fmt.Errorf("stage-2 chapter planning failed: %w", err)
	}
	log.Printf("[narrative] Stage-2 planned %d characters, %d relations, %d glossary terms in %s",
		len(plan.Characters), len(plan.Relations), len(plan.Glossary), time.Since(started).Round(time.Millisecond))

	if st != nil {
		if err := persistChapterPlan(ctx, st, workID, chapterTitle, plan); err != nil {
			return plan, fmt.Errorf("persist chapter plan: %w", err)
		}
	}
	return plan, nil
}

func persistChapterPlan(ctx context.Context, st *store.Store, workID int64, chapterTitle string, plan ChapterPlan) error {
	charByName := make(map[string]store.Character)
	if existing, err := st.ListCharacters(ctx, workID); err == nil {
		for _, ch := range existing {
			if ch.NameRaw != "" {
				charByName[strings.ToLower(strings.TrimSpace(ch.NameRaw))] = ch
			}
			if ch.NameTarget != "" {
				charByName[strings.ToLower(strings.TrimSpace(ch.NameTarget))] = ch
			}
		}
	}

	for _, ch := range plan.Characters {
		raw := strings.TrimSpace(ch.NameRaw)
		tgt := strings.TrimSpace(ch.NameTarget)
		if raw == "" && tgt == "" {
			continue
		}
		saved, err := st.UpsertCharacterByName(ctx, workID, raw, tgt, ch.FirstPerson, ch.SpeechStyle)
		if err != nil {
			return err
		}
		if saved.ID > 0 {
			if saved.NameRaw != "" {
				charByName[strings.ToLower(strings.TrimSpace(saved.NameRaw))] = saved
			}
			if saved.NameTarget != "" {
				charByName[strings.ToLower(strings.TrimSpace(saved.NameTarget))] = saved
			}
			if raw != "" && saved.NameTarget != "" && raw != saved.NameTarget {
				_ = st.InsertAutoGlossaryTermIfAbsent(ctx, store.GlossaryTerm{
					WorkID:     workID,
					SourceTerm: raw,
					TargetTerm: saved.NameTarget,
					Notes:      "auto_character",
				})
			}
		}
	}

	for _, rel := range plan.Relations {
		fromC, ok1 := charByName[strings.ToLower(strings.TrimSpace(rel.FromName))]
		toC, ok2 := charByName[strings.ToLower(strings.TrimSpace(rel.ToName))]
		if !ok1 || !ok2 {
			continue
		}
		_ = st.UpsertRelationIfAbsent(ctx, store.CharacterRelation{
			WorkID:          workID,
			FromCharID:      fromC.ID,
			ToCharID:        toC.ID,
			HonorificTarget: rel.Honorific,
			RegisterNote:    rel.RegisterNote,
		})
	}

	for _, term := range plan.Glossary {
		src := strings.TrimSpace(term.Source)
		tgt := strings.TrimSpace(term.Target)
		if src == "" || tgt == "" {
			continue
		}
		note := strings.TrimSpace(term.Notes)
		if term.Kind != "" && note == "" {
			note = "auto_" + term.Kind
		}
		_ = st.InsertAutoGlossaryTermIfAbsent(ctx, store.GlossaryTerm{
			WorkID:     workID,
			SourceTerm: src,
			TargetTerm: tgt,
			Notes:      note,
		})
	}

	if summary := strings.TrimSpace(plan.ChapterSummary); summary != "" {
		if err := st.UpsertChapterSummary(ctx, workID, chapterTitle, summary); err != nil {
			return err
		}
	}
	return nil
}

// BuildPageScriptSnapshot builds a compact Stage-2 input snapshot from a perceived PageDOM.
func BuildPageScriptSnapshot(pageIndex int, filename string, pageDOM *dom.PageDOM) PageScriptSnapshot {
	snap := PageScriptSnapshot{PageIndex: pageIndex, Filename: filename}
	if pageDOM == nil {
		return snap
	}
	ordered := slices.Clone(pageDOM.Nodes)
	sort.SliceStable(ordered, func(i, j int) bool { return ordered[i].ReadingOrder < ordered[j].ReadingOrder })
	for _, n := range ordered {
		if n.KeepOriginal {
			continue
		}
		src := strings.TrimSpace(n.SourceText)
		if src == "" {
			continue
		}
		snap.Lines = append(snap.Lines, ChapterSnapshotEntry{
			ID:         n.ID,
			Panel:      n.PanelIndex,
			Role:       effectiveVisualRole(n.BubbleKind, n.VisualRole),
			Speaker:    strings.TrimSpace(n.SpeakerCue),
			SceneCue:   strings.TrimSpace(n.VisualContext),
			SourceText: src,
		})
	}
	return snap
}

// compilePageScriptPipeline runs the streamlined 3-stage pipeline for one page.
func (c *Compiler) compilePageScriptPipeline(
	ctx context.Context,
	st *store.Store,
	workID int64,
	chapterTitle string,
	pageIndex int,
	targetLang string,
	pageDOM *dom.PageDOM,
	rawPNG []byte,

) error {
	opts := pageCompileOptionsFromContext(ctx)

	// Stage 1: Visual Perception & Transcription (unless already executed in chapter window).
	if c.cfg.LLMVision && len(rawPNG) > 0 && !opts.AlreadyPerceived {
		pOpts := opts
		if pOpts.TargetLang == "" {
			pOpts.TargetLang = targetLang
		}
		if err := c.perceivePageDOM(WithPageCompileOptions(ctx, pOpts), st, workID, chapterTitle, pageIndex, pageDOM, rawPNG); err != nil {
			return err
		}
	}
	if len(pageDOM.Nodes) == 0 {
		pageDOM.TargetLang = targetLang
		pageDOM.Metrics.TotalNodes = 0
		pageDOM.Metrics.NeedsReviewNodes = 0
		pageDOM.TranslationProgress = nil
		return nil
	}

	// Ensure nodes remain sorted in reading_order.
	sort.SliceStable(pageDOM.Nodes, func(i, j int) bool {
		return pageDOM.Nodes[i].ReadingOrder < pageDOM.Nodes[j].ReadingOrder
	})

	// Stage 2: Incremental Chapter Planner when not already run across a multi-page window.
	if !opts.SkipChapterPlan && !opts.Preview {
		snap := BuildPageScriptSnapshot(pageIndex, "", pageDOM)
		if _, err := c.PlanChapterWindow(ctx, st, workID, chapterTitle, targetLang, []PageScriptSnapshot{snap}); err != nil {
			return err
		}
	}

	// Ground visual speaker clusters & load freshly updated characters, relations, glossary, summary, and dialogue history.
	clusterToChar := make(map[string]store.Character)
	charByClusterKey := make(map[string]store.Character)
	var existingChars []store.Character
	charByID := make(map[int64]store.Character)
	var allGlossary []store.GlossaryTerm
	var relations []store.CharacterRelation
	var chapterSummary string
	var priorTurns []store.DialogueTurn
	var prevNames []dom.NameBinding
	if st != nil {
		var err error
		existingChars, err = st.ListCharacters(ctx, workID)
		if err != nil {
			return fmt.Errorf("list characters: %w", err)
		}
		for _, ec := range existingChars {
			charByClusterKey[ec.ClusterKey] = ec
			charByID[ec.ID] = ec
		}
		for i := range pageDOM.Nodes {
			n := &pageDOM.Nodes[i]
			if n.KeepOriginal {
				continue
			}
			if !opts.Preview && n.SpeakerAppearanceB64 != "" {
				if cached, ok := clusterToChar[n.SpeakerClusterID]; ok && n.SpeakerClusterID != "" {
					n.SpeakerClusterID = cached.ClusterKey
				} else {
					matched, mErr := st.MatchOrRegisterSpeaker(ctx, workID, n.SpeakerAppearanceB64)
					if mErr != nil {
						return fmt.Errorf("match/register speaker: %w", mErr)
					}
					clusterToChar[n.SpeakerClusterID] = matched
					charByClusterKey[matched.ClusterKey] = matched
					charByID[matched.ID] = matched
					n.SpeakerClusterID = matched.ClusterKey
				}
			}
		}
		allGlossary, err = st.ListGlossary(ctx, workID)
		if err != nil {
			return fmt.Errorf("load glossary: %w", err)
		}
		relations, err = st.ListRelations(ctx, workID)
		if err != nil {
			return fmt.Errorf("load character relations: %w", err)
		}
		chapterSummary, err = st.GetChapterSummary(ctx, workID, chapterTitle)
		if err != nil {
			return fmt.Errorf("load chapter summary: %w", err)
		}
		priorTurns, err = loadPrecedingDialogue(ctx, st, workID, chapterTitle, pageIndex, pageDOM.Nodes)
		if err != nil {
			return fmt.Errorf("load prior dialogue: %w", err)
		}
		prevNames, err = st.PreviousNameSpellings(ctx, workID, chapterTitle, pageIndex, targetLang)
		if err != nil {
			return fmt.Errorf("load previous name spellings: %w", err)
		}
	}
	if len(opts.PrecedingDialogue) > 0 {
		seen := make(map[string]bool, len(priorTurns))
		for _, t := range priorTurns {
			seen[strings.TrimSpace(t.SourceText)] = true
		}
		for _, t := range opts.PrecedingDialogue {
			if src := strings.TrimSpace(t.SourceText); src != "" && !seen[src] {
				seen[src] = true
				priorTurns = append(priorTurns, t)
			}
		}
	}

	relMap := buildRelationMap(relations)
	requests := buildNodeTranslationRequests(pageDOM.Nodes, charByClusterKey, relMap, true, false)
	if len(requests) == 0 {
		pageDOM.TargetLang = targetLang
		pageDOM.TranslationProgress = nil
		return nil
	}
	annotateDiscourseTopology(requests)

	// Build grounded per-page NameBindings from work glossary + established previous spellings.
	pageNames := deriveGroundedPageNameBindings(pageDOM.Nodes, allGlossary, prevNames)
	bindNames(requests, pageNames)
	matchedGlossary := filterGlossaryForPage(allGlossary, pageDOM.Nodes)

	// Build cast/relation/glossary briefs for Stage 3 prompt payload.
	castBriefs := make([]CharacterProfileBrief, 0, len(existingChars))
	for _, ch := range existingChars {
		if strings.TrimSpace(ch.NameRaw) == "" && strings.HasPrefix(ch.NameTarget, "角色#") {
			continue
		}
		castBriefs = append(castBriefs, CharacterProfileBrief{
			NameRaw:     ch.NameRaw,
			NameTarget:  ch.NameTarget,
			FirstPerson: ch.FirstPerson,
			SpeechStyle: ch.SpeechStyle,
		})
	}
	relBriefs := make([]CharacterRelationBrief, 0, len(relations))
	for _, rel := range relations {
		fromC, ok1 := charByID[rel.FromCharID]
		toC, ok2 := charByID[rel.ToCharID]
		if ok1 && ok2 {
			relBriefs = append(relBriefs, CharacterRelationBrief{
				FromName:     fromC.NameTarget,
				ToName:       toC.NameTarget,
				Honorific:    rel.HonorificTarget,
				RegisterNote: rel.RegisterNote,
			})
		}
	}
	glossBriefs := make([]GlossaryBrief, 0, len(matchedGlossary)+len(pageNames))
	seenGloss := make(map[string]bool)
	for _, g := range matchedGlossary {
		if g.SourceTerm != "" && g.TargetTerm != "" && !seenGloss[g.SourceTerm] {
			seenGloss[g.SourceTerm] = true
			glossBriefs = append(glossBriefs, GlossaryBrief{
				Source: g.SourceTerm,
				Target: g.TargetTerm,
				Notes:  g.Notes,
			})
		}
	}
	for _, nb := range pageNames {
		if nb.Source != "" && nb.Target != "" && !seenGloss[nb.Source] {
			seenGloss[nb.Source] = true
			glossBriefs = append(glossBriefs, GlossaryBrief{
				Source: nb.Source,
				Target: nb.Target,
				Kind:   nb.Kind,
			})
		}
	}

	domByID := make(map[string]dom.TextNode, len(pageDOM.Nodes))
	for _, n := range pageDOM.Nodes {
		domByID[n.ID] = n
	}

	scriptNodes := buildScriptNodeInputs(requests, domByID)

	detected := DetectPageSourceLanguage(pageDOM.Nodes)
	detectedCode := ""
	if detected.Code != "" && detected.Code != "und" {
		detectedCode = detected.Code
		pageDOM.SourceLang = detectedCode
	}

	baseInput := ScriptLocalizationInput{
		SourceLanguage:     detectedCode,
		TargetLanguage:     targetLang,
		TranslationStyle:   effectiveStyleField(c.cfg.TranslationStyle),
		TranslationContext: strings.TrimSpace(c.cfg.TranslationContext),
		FormatProfile:      pageDOM.FormatProfile,
		ChapterSummary:     chapterSummary,
		Characters:         castBriefs,
		Relations:          relBriefs,
		Glossary:           glossBriefs,
		PrecedingDialogue:  priorTurns,
		NextPagePreview:    opts.NextPagePreview,
		PageScript:         scriptNodes,
	}

	if c.cfg.LLMVision && len(rawPNG) > 0 {
		baseInput.overview = pageOverview(ctx, requests)
	}
	// Include internal IDs, crop geometry and validation evidence, which are
	// deliberately absent from the model's script. Batch size can change on resume.
	stage3HashBytes, err := json.Marshal(struct {
		Script                           ScriptLocalizationInput
		Requests                         []NodeTranslationRequest
		Endpoint, Model, ReasoningEffort string
		Vision                           bool
		Image                            [32]byte
		Implementation                   [6][32]byte
	}{
		Script: baseInput, Requests: requests,
		Endpoint: c.cfg.LLMBaseURL, Model: c.cfg.LLMModel, ReasoningEffort: c.cfg.LLMReasoningEffort,
		Vision: c.cfg.LLMVision, Image: sha256.Sum256(rawPNG),
		Implementation: [6][32]byte{
			localizationDigest, visionDigest,
			scriptPipelineDigest, compilerDigest,
			fidelityDigest, dom.SurfaceTextFingerprint(),
		},
	})
	if err != nil {
		return err
	}
	stage3Hash := fmt.Sprintf("s3:%x", sha256.Sum256(stage3HashBytes))
	if pageDOM.TranslationProgress == nil || pageDOM.TranslationProgress.ContextHash != stage3Hash {
		pageDOM.TranslationProgress = &dom.TranslationProgress{
			ContextHash: stage3Hash,
			Results:     make(map[string]json.RawMessage),
		}
	}
	checkpoint := &translationCheckpoint{
		progress: pageDOM.TranslationProgress,
		save: func() error {
			if st == nil || opts.Preview {
				return nil
			}
			return st.SaveTranslationProgress(ctx, workID, chapterTitle, pageIndex, pageDOM.TranslationProgress)
		},
	}

	resByID, err := c.localizeScriptComplete(ctx, c.backend, targetLang, baseInput, requests, scriptNodes, checkpoint)
	if err != nil {
		return fmt.Errorf("stage-3 script localization failed: %w", err)
	}

	// Optional whole-page polish audit when explicitly enabled by user.
	if c.cfg.LLMVisionAudit {
		auditNodes := scriptContext(scriptNodes, resByID)
		auditInput := baseInput
		auditInput.PageScript = auditNodes
		auditInput.AuditMode = true
		audited, aErr := c.localizeScriptComplete(ctx, c.backend, targetLang, auditInput, requests, auditNodes, nil)
		if aErr != nil {
			return fmt.Errorf("stage-3 audit polish failed: %w", aErr)
		}
		for id, res := range audited {
			resByID[id] = res
		}
	}

	// Preserve linked numbered caption continuity for Western comics when present.
	pageDraft := buildPostPassPageDraft(requests, resByID)
	if captionReqs := linkedCaptionRequests(pageDraft); len(captionReqs) > 0 {
		captionNodes := selectScriptNodes(scriptNodes, captionReqs)
		capInput := baseInput
		capInput.PageScript = scriptContext(scriptNodes, resByID)
		capInput.RepairMode = true
		fixed, cErr := c.localizeScriptComplete(ctx, c.backend, targetLang, capInput, captionReqs, captionNodes, nil)
		if cErr != nil {
			return fmt.Errorf("linked caption review failed: %w", cErr)
		}
		for id, res := range fixed {
			resByID[id] = res
		}
	}

	// Finalize PageDOM nodes cleanly.
	pageDOM.NameBindings = pageNames
	pageDOM.TargetLang = targetLang
	needsReviewCount := 0
	verifiedNodes := make([]dom.TextNode, 0, len(pageDOM.Nodes))
	for i := range pageDOM.Nodes {
		n := &pageDOM.Nodes[i]
		if res, ok := resByID[n.ID]; ok {
			n.TargetText = strings.TrimSpace(res.TargetText)
			n.TargetSegments = res.TargetSegments
			if res.CaptionOrdinal != "" {
				n.CaptionOrdinal = res.CaptionOrdinal
			}
			if isUnchangedSurfaceText(n.BubbleKind, n.VisualRole, n.SourceText, n.TargetText, targetLang) ||
				(n.SourceExclamationCount > 0 && isExactExclamationGroup(n.SourceText, n.SourceExclamationCount) && isExactExclamationGroup(n.TargetText, n.SourceExclamationCount)) {
				pageDOM.RejectedRegions = append(pageDOM.RejectedRegions, dom.RejectedRegion{
					ID:                   n.ID,
					BBox:                 n.BBox,
					Reason:               "unchanged_surface_text",
					SourceLines:          n.SourceLines,
					SourceQuadrilaterals: n.SourceQuadrilaterals,
					SourceReadings:       n.SourceReadings,
				})
				continue
			}
			n.TargetRubyPairs = alignTargetRubies(n.TargetText, res.Rubies)
			if !opts.Preview && len(n.RubyPairs) == 1 && len(res.Rubies) == 1 && st != nil {
				srcBase := strings.TrimSpace(n.RubyPairs[0].Base)
				tgtBase := strings.TrimSpace(res.Rubies[0].TargetBase)
				if utf8.RuneCountInString(srcBase) >= 2 && tgtBase != "" {
					_ = st.InsertAutoGlossaryTermIfAbsent(ctx, store.GlossaryTerm{
						WorkID:       workID,
						SourceTerm:   srcBase,
						TargetTerm:   tgtBase,
						RubyOverride: strings.TrimSpace(res.Rubies[0].TargetRuby),
						Notes:        "auto_ruby_pair",
					})
				}
			}
			if n.CharBudgetMax > 0 && utf8.RuneCountInString(n.TargetText) > n.CharBudgetMax {
				n.Uncertainty.NeedsReview = true
				if n.Uncertainty.Score < 0.7 {
					n.Uncertainty.Score = 0.7
				}
				if !containsString(n.Uncertainty.Reasons, "budget_overflow") {
					n.Uncertainty.Reasons = append(n.Uncertainty.Reasons, "budget_overflow")
				}
			}
		}
		if n.Uncertainty.NeedsReview {
			needsReviewCount++
		}
		verifiedNodes = append(verifiedNodes, *n)
	}
	pageDOM.Nodes = verifiedNodes
	pageDOM.Metrics.TotalNodes = len(verifiedNodes)
	pageDOM.Metrics.NeedsReviewNodes = needsReviewCount
	pageDOM.TranslationProgress = nil
	return nil
}

func buildSingleScriptNodeInput(index int, req NodeTranslationRequest, domNode dom.TextNode) ScriptNodeInput {
	speaker := strings.TrimSpace(req.Speaker)
	if speaker == "" || strings.HasPrefix(speaker, "角色#") {
		if cue := strings.TrimSpace(domNode.SpeakerCue); cue != "" {
			speaker = cue
		}
	}
	return ScriptNodeInput{
		Index:                   index,
		ID:                      req.ID,
		Panel:                   req.PanelIndex,
		Role:                    effectiveVisualRole(req.BubbleSemantics, domNode.VisualRole),
		Track:                   req.Track,
		Speaker:                 speaker,
		Addressee:               req.Addressee,
		FirstPersonRule:         req.FirstPersonRule,
		SpeechStyleRule:         req.SpeechStyleRule,
		RelationHonorific:       req.RelationHonorific,
		SceneCue:                strings.TrimSpace(domNode.VisualContext),
		SourceText:              req.SourceText,
		RequiredNames:           req.Names,
		RubyPairs:               req.RubyPairs,
		Phonology:               req.Phonology,
		DiscourseHint:           req.DiscourseHint,
		CharBudgetMax:           req.CharBudgetMax,
		ProtectedCaptionOrdinal: req.ProtectedCaptionOrdinal,
		CaptionOrdinal:          req.CaptionOrdinal,
		DraftTranslation:        req.DraftTranslation,
		Correction:              req.Correction,
	}
}

func buildScriptNodeInputs(requests []NodeTranslationRequest, domByID map[string]dom.TextNode) []ScriptNodeInput {
	out := make([]ScriptNodeInput, len(requests))
	for i, req := range requests {
		out[i] = buildSingleScriptNodeInput(i+1, req, domByID[req.ID])
	}
	return out
}

// Caption review and compression select a subset, but their badges must
// still refer to the same lines in the page script.
func selectScriptNodes(page []ScriptNodeInput, requests []NodeTranslationRequest) []ScriptNodeInput {
	byID := make(map[string]ScriptNodeInput, len(page))
	for _, sn := range page {
		byID[sn.ID] = sn
	}
	selected := make([]ScriptNodeInput, 0, len(requests))
	for _, req := range requests {
		sn := byID[req.ID]
		sn.DraftTranslation = req.DraftTranslation
		sn.Correction = req.Correction
		sn.DiscourseHint = req.DiscourseHint
		selected = append(selected, sn)
	}
	return selected
}

func deriveGroundedPageNameBindings(nodes []dom.TextNode, glossary []store.GlossaryTerm, prevNames []dom.NameBinding) []dom.NameBinding {
	canonical := make(map[string]string)
	kindBySource := make(map[string]string)
	for _, pn := range prevNames {
		if s, t := strings.TrimSpace(pn.Source), strings.TrimSpace(pn.Target); s != "" && t != "" {
			canonical[s] = t
			if pn.Kind != "" {
				kindBySource[s] = pn.Kind
			}
		}
	}
	// Work glossary overrides historical page spellings.
	for _, g := range glossary {
		if s, t := strings.TrimSpace(g.SourceTerm), strings.TrimSpace(g.TargetTerm); s != "" && t != "" {
			canonical[s] = t
			if strings.HasPrefix(g.Notes, "auto_") {
				k := strings.TrimPrefix(g.Notes, "auto_")
				if k == "character" {
					k = "person"
				}
				if k == "person" || k == "group" || k == "place" {
					kindBySource[s] = k
				}
			}
		}
	}

	if len(canonical) == 0 {
		return nil
	}
	sources := make([]string, 0, len(canonical))
	for source := range canonical {
		if utf8.RuneCountInString(source) >= 2 {
			sources = append(sources, source)
		}
	}
	sort.Slice(sources, func(i, j int) bool {
		li, lj := utf8.RuneCountInString(sources[i]), utf8.RuneCountInString(sources[j])
		if li != lj {
			return li > lj
		}
		return sources[i] < sources[j]
	})
	texts := make([]string, len(nodes))
	for i, n := range nodes {
		if !n.KeepOriginal && effectiveVisualRole(n.BubbleKind, n.VisualRole) != "sfx" {
			texts[i] = n.SourceText
		}
	}
	var bindings []dom.NameBinding
	for i, indices := range dom.NameOwners(texts, sources) {
		if len(indices) == 0 {
			continue
		}
		src := sources[i]
		ownerIDs := make([]string, len(indices))
		for j, idx := range indices {
			ownerIDs[j] = nodes[idx].ID
		}
		kind := kindBySource[src]
		if kind == "" {
			kind = "person"
		}
		bindings = append(bindings, dom.NameBinding{
			Source: src,
			Target: canonical[src],
			Nodes:  ownerIDs,
			Kind:   kind,
		})
	}
	return bindings
}

func (b *OpenAICompatibleBackend) PerceivePage(
	ctx context.Context,
	formatProfile string,
	nodes []NodeTranslationRequest,
) (PagePerception, error) {
	source, err := decodePageImage(ctx)
	if err != nil {
		return PagePerception{}, fmt.Errorf("decode page image: %w", err)
	}
	overviewJPEG, err := buildSceneOverviewJPEG(source, nodes)
	if err != nil {
		return PagePerception{}, fmt.Errorf("build scene overview: %w", err)
	}
	sheetJPEG, tiles, err := buildNodeCropSheetJPEG(source, nodes)
	if err != nil {
		return PagePerception{}, fmt.Errorf("build node crop sheet: %w", err)
	}
	tilesJSON, err := json.Marshal(tiles)
	if err != nil {
		return PagePerception{}, err
	}

	type wirePerceiveNode struct {
		Index                      int                 `json:"index"`
		ID                         string              `json:"id"`
		Panel                      *int                `json:"panel,omitempty"`
		BBox                       []int               `json:"bbox"`
		DetectedKind               string              `json:"detected_kind"`
		SourceTextLocked           bool                `json:"source_text_locked,omitempty"`
		SourceText                 string              `json:"source_text,omitempty"`
		SourceReadings             []dom.SourceReading `json:"source_readings,omitempty"`
		ProtectedCaptionOrdinal    bool                `json:"protected_caption_ordinal,omitempty"`
		SourceTrailingMarkCount    int                 `json:"source_trailing_mark_count,omitempty"`
		SourceExclamationCount     int                 `json:"source_exclamation_count,omitempty"`
		NeighborExclamationCount   int                 `json:"neighbor_exclamation_count,omitempty"`
		ReviewOutlinedContinuation bool                `json:"review_outlined_continuation,omitempty"`
	}
	wireNodes := make([]wirePerceiveNode, len(nodes))
	ids := make([]string, len(nodes))
	hasProtectedOrdinal := false
	for i, n := range nodes {
		ids[i] = n.ID
		hasProtectedOrdinal = hasProtectedOrdinal || n.ProtectedCaptionOrdinal
		wn := wirePerceiveNode{
			Index:                      i + 1,
			ID:                         n.ID,
			Panel:                      n.PanelIndex,
			BBox:                       n.BBox,
			DetectedKind:               n.BubbleSemantics,
			SourceTextLocked:           n.SourceTextLocked,
			SourceReadings:             n.SourceReadings,
			ProtectedCaptionOrdinal:    n.ProtectedCaptionOrdinal,
			SourceTrailingMarkCount:    n.SourceTrailingMarkCount,
			SourceExclamationCount:     n.SourceExclamationCount,
			NeighborExclamationCount:   n.NeighborExclamationCount,
			ReviewOutlinedContinuation: n.ReviewOutlinedContinuation,
		}
		if n.SourceTextLocked {
			wn.SourceText = n.SourceText
		}
		wireNodes[i] = wn
	}

	targetLang := b.targetLang
	if override, ok := ctx.Value(targetLangOverrideKey{}).(string); ok && strings.TrimSpace(override) != "" {
		targetLang = strings.TrimSpace(override)
	}
	payloadJSON, err := json.Marshal(map[string]any{
		"format_profile":    formatProfile,
		"target_lang":       targetLang,
		"preserve_art_text": b.preserveArtText,
		"nodes":             wireNodes,
	})
	if err != nil {
		return PagePerception{}, err
	}

	text := map[string]string{"type": "string"}
	nodeProps := map[string]any{
		"id":            map[string]any{"type": "string", "enum": ids},
		"is_text":       map[string]string{"type": "boolean"},
		"keep_original": map[string]string{"type": "boolean"},
		"role":          map[string]any{"type": "string", "enum": []string{"dialogue", "thought", "narration", "sfx", "sign", "non_text"}},
		"source_text":   text,
		"speaker":       text,
		"scene_cue":     text,
		"reason":        text,
	}
	nodeReq := []string{"id", "is_text", "keep_original", "role", "source_text", "speaker", "scene_cue", "reason"}
	if hasProtectedOrdinal {
		nodeProps["caption_ordinal"] = text
		nodeReq = append(nodeReq, "caption_ordinal")
	}

	rootProps := map[string]any{
		"nodes": map[string]any{
			"type":     "array",
			"minItems": len(nodes),
			"maxItems": len(nodes),
			"items": map[string]any{
				"type":                 "object",
				"additionalProperties": false,
				"properties":           nodeProps,
				"required":             nodeReq,
			},
		},
		"reading_order": map[string]any{
			"type":     "array",
			"minItems": len(nodes),
			"maxItems": len(nodes),
			"items":    map[string]any{"type": "string", "enum": ids},
		},
	}
	format := map[string]any{
		"type": "json_schema",
		"json_schema": map[string]any{
			"name":   "comic_page_perception",
			"strict": true,
			"schema": map[string]any{
				"type":                 "object",
				"additionalProperties": false,
				"properties":           rootProps,
				"required":             []string{"nodes", "reading_order"},
			},
		},
	}

	var sb strings.Builder
	sb.WriteString("你是漫画视觉转录与场景解析员。你的职责仅限于：精准辨认原图文字、剔除误检伪框、校正气泡语义类型、记录画面动作线索与真实分格阅读顺序。严禁翻译成其他语言。\n")
	sb.WriteString("输入包含两张图：(1) 标注 #1..#N 外置标号的整页原图，用于判断分格边界、阅读顺序、说话人与人物动作表情；(2) 高清字形联系表（小框带 1px 红框标定精确区域），用于逐字辨认笔画。\n")
	sb.WriteString("规则：\n")
	sb.WriteString("1. nodes 数组必须按输入顺序逐一返回每个节点，id 与输入完全一致。\n")
	sb.WriteString("2. 严格区分真实文字与画面误检：若红框内只是人物头发线条、眼睛嘴巴、衣褶纽扣、网点纹理、边框线条、纯装饰图案，或漫画分格之外的页面边缘浏览器状态栏/网址悬浮提示/阅读器 UI 控件/网站水印，即使 source_readings 有本地 OCR 误读，也必须判 is_text:false、keep_original:false、role:\"non_text\"、source_text:\"\"，并在 reason 说明看到的非文字图案或界面元素；绝不借用相邻气泡的文字。\n")
	if b.preserveArtText {
		sb.WriteString("   此外 preserve_art_text 已开启：角色皮肤纹身、衣服印花、装备编号、贴在身体上的装饰印章若非对白/旁白/音效，判 is_text:false、keep_original:false、reason:\"decorative_body_art\"。\n")
	}
	sb.WriteString("3. 判定 keep_original（是否保留原图字形不擦除重排）：常规需要翻译的对白、独白、旁白、拟声词一律设 keep_original:false。仅当画面上的真实文字对照 target_lang 无需擦除重排时——如面向中文目标（zh-*）的纯可读汉字/数字话数栏标或角落章节题字（如“第13話”“序章”“最終回”）、纯数字/符号/印章、或装饰性商标/徽标——设 is_text:true、keep_original:true，并在 reason 简述保留原因。\n")
	sb.WriteString("4. 精确转录原文（source_text）：日漫竖排多列必须严格按从右到左、列内从上到下拼读；忠实保留小假名、长音、促音、否定词尾、标点、数字和匿名伏字（如 ××）。若 source_text_locked:true，必须逐字节原样复制已锁定的 source_text。若 protected_caption_ordinal:true，将装饰性大序号记入 caption_ordinal，不混入正文。source_readings 仅供参考，以图像真实字形为准。\n")
	sb.WriteString("5. 视觉校正 role（不要盲信 detected_kind）：带指向尾尖的对白气泡、或角色开口说的话（哪怕气泡贴边呈方形或无边框）一律标 dialogue，绝不把有说话尾尖的气泡误标为 thought；无尾尖/云朵状内心独白才标 thought；叙述/时间地点说明框标 narration；拟声词/拟态手写效果字标 sfx；画面内招牌/标语/屏幕字标 sign。\n")
	sb.WriteString("6. speaker 与 scene_cue（均用简短中文）：根据气泡尾尖指向严格区分同一格内不同说话人（如“右侧方头男子”与“左侧方头男子”不可混写成同一人），音效留空；scene_cue 用一句话点明影响理解该句的关键画面动作、手势或表情（如“摆手示意拒绝”“指着台上人物”“起身离席”），无特殊动作可简写或留空。\n")
	sb.WriteString("7. reading_order：返回包含全部节点 id 各一次的数组，严格按漫画真实分格阅读顺序排列（manga_rtl 为格间从右到左、从上到下；comic_ltr/webtoon_vertical 为从左到右、从上到下）。特别注意并排的多列竖分格：先读完右格内上下全部气泡，再进入左格！\n")

	userContent := []map[string]any{
		{"type": "text", "text": string(payloadJSON)},
		{"type": "text", "text": "Annotated page overview (#1..#N match input nodes in order):"},
		{"type": "image_url", "image_url": map[string]string{"url": "data:image/jpeg;base64," + base64.StdEncoding.EncodeToString(overviewJPEG), "detail": "high"}},
		{"type": "text", "text": "High-resolution glyph crop contact sheet (headers #1..#N <id>; red 1px exterior frame marks exact small box): Tiles: " + string(tilesJSON)},
		{"type": "image_url", "image_url": map[string]string{"url": "data:image/jpeg;base64," + base64.StdEncoding.EncodeToString(sheetJPEG), "detail": "high"}},
	}

	raw, err := b.completeJSON(ctx, sb.String(), userContent, format, nodes)
	if err != nil {
		return PagePerception{}, err
	}
	var out PagePerception
	if err := json.Unmarshal([]byte(extractJSONObject(raw)), &out); err != nil {
		return PagePerception{}, fmt.Errorf("invalid Stage-1 perception JSON: %w", err)
	}
	if len(out.Nodes) != len(nodes) {
		return PagePerception{}, fmt.Errorf("stage-1 perception returned %d of %d nodes", len(out.Nodes), len(nodes))
	}
	for i := range out.Nodes {
		if out.Nodes[i].ID != nodes[i].ID {
			return PagePerception{}, fmt.Errorf("stage-1 node %d ID mismatch: want %q, got %q", i, nodes[i].ID, out.Nodes[i].ID)
		}
	}
	return out, nil
}

func (b *OpenAICompatibleBackend) PlanChapter(
	ctx context.Context,
	targetLang string,
	input ChapterPlanInput,
) (ChapterPlan, error) {
	payloadJSON, err := json.Marshal(input)
	if err != nil {
		return ChapterPlan{}, err
	}
	text := map[string]string{"type": "string"}
	charSchema := map[string]any{
		"type": "object", "additionalProperties": false,
		"properties": map[string]any{
			"name_raw":     text,
			"name_target":  text,
			"first_person": text,
			"speech_style": text,
		},
		"required": []string{"name_raw", "name_target", "first_person", "speech_style"},
	}
	relSchema := map[string]any{
		"type": "object", "additionalProperties": false,
		"properties": map[string]any{
			"from_name":     text,
			"to_name":       text,
			"honorific":     text,
			"register_note": text,
		},
		"required": []string{"from_name", "to_name", "honorific", "register_note"},
	}
	glossSchema := map[string]any{
		"type": "object", "additionalProperties": false,
		"properties": map[string]any{
			"source": text,
			"target": text,
			"kind":   map[string]any{"type": "string", "enum": []string{"person", "group", "place", "term"}},
			"notes":  text,
		},
		"required": []string{"source", "target", "kind", "notes"},
	}
	format := map[string]any{
		"type": "json_schema",
		"json_schema": map[string]any{
			"name":   "comic_chapter_director_plan",
			"strict": true,
			"schema": map[string]any{
				"type":                 "object",
				"additionalProperties": false,
				"properties": map[string]any{
					"characters":      map[string]any{"type": "array", "items": charSchema},
					"relations":       map[string]any{"type": "array", "items": relSchema},
					"glossary":        map[string]any{"type": "array", "items": glossSchema},
					"chapter_summary": text,
				},
				"required": []string{"characters", "relations", "glossary", "chapter_summary"},
			},
		},
	}

	var prompt string
	if isChineseTargetLang(targetLang) {
		prompt = `你是漫画汉化组的总校对与剧本统筹。通读本批连续页面的原台词、说话人线索与画面动作，为整话建立统一的人物档案、称谓关系、专有名词译名表与剧情摘要。
规则：
1. 严格沿用 existing_characters 与 existing_glossary 中已确立的译名，绝不擅自改写已有定名。
2. 覆盖全部明确出现的人名（含纯汉字姓名、假名/外文姓名、全名与简称）、战队/公会名、地名、特定头衔或世界观专有术语。外文/片假名人名必须保留完整音译或通行中文译法，绝不截断丢姓；战队/组合名中若包含有明确含义的普通名词（如动物、元素、常见词的片假名或汉字），应按中文意译自然译出而非机械音译；不要把“A与B的公会”这类临时并列短语注册成单一组织名，而是分别登记 A 和 B。
3. characters 中提炼有明确个性或名字的角色：给出 name_raw（原文名）、name_target（统一中文译名）、first_person（自称习惯，如“我/本大爷/在下”，无特殊可留空）与 speech_style（简短语气风格，如“傲慢轻蔑”“礼貌恭敬的司仪”“随性吐槽”）。
4. relations 记录明确的说话人→受话人称谓与语气关系（使用双方统一的 name_target）。
5. glossary 收录本批需要严格统一的专有名词（人名、组织、地名、关键术语），排除普通日常词和拟声词。
6. chapter_summary 用 2~4 句简洁准确的中文整合 existing_summary 与本批新剧情，点明当前场景、核心事件与人物关系。`
		prompt += fmt.Sprintf("\n请使用%s（%s）及该地区惯用语，原文名与已确认译名保持原样。", chineseWritingSystem(targetLang), targetLang)
	} else {
		prompt = fmt.Sprintf(`You are the lead localization editor planning consistent translation into %s across these comic pages.
Respect all established spellings in existing_characters and existing_glossary.
1. Extract named characters (name_raw, target name, first_person habit, brief speech_style).
2. Extract explicit directed speaker->addressee honorific/register relations using target names.
3. Extract proper names (people, teams/guilds, places, recurring terms) into glossary; exclude common words and sound effects.
4. Write a concise 2-4 sentence rolling chapter_summary merging existing_summary with the new events.`, targetLang)
	}
	if dir := styleDirective(input.TranslationStyle, targetLang); dir != "" {
		prompt += "\n" + dir
	}
	if ctxDir := contextDirective(input.TranslationContext, targetLang); ctxDir != "" {
		prompt += "\n" + ctxDir
	}

	raw, err := b.completeJSON(ctx, prompt, string(payloadJSON), format, input.Pages)
	if err != nil {
		return ChapterPlan{}, err
	}
	var plan ChapterPlan
	if err := json.Unmarshal([]byte(extractJSONObject(raw)), &plan); err != nil {
		return ChapterPlan{}, fmt.Errorf("invalid Stage-2 chapter plan JSON: %w", err)
	}
	return plan, nil
}

func effectiveStyleField(style string) string {
	norm, err := NormalizeTranslationStyle(style)
	if err != nil || norm == "natural" {
		return ""
	}
	return norm
}
