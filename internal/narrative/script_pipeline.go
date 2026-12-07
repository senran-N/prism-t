package narrative

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"image"
	"log"
	"slices"
	"sort"
	"strings"
	"time"
	"unicode"
	"unicode/utf8"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

// ScriptPipelineBackend is kept as a type alias to Backend.
type ScriptPipelineBackend = Backend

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
	Index                   int                  `json:"index"`
	ID                      string               `json:"id"`
	Panel                   *int                 `json:"panel,omitempty"`
	Role                    string               `json:"role"`
	Track                   string               `json:"track"`
	Speaker                 string               `json:"speaker,omitempty"`
	Addressee               string               `json:"addressee,omitempty"`
	FirstPersonRule         string               `json:"first_person_rule,omitempty"`
	SpeechStyleRule         string               `json:"speech_style_rule,omitempty"`
	RelationHonorific       string               `json:"relation_honorific,omitempty"`
	SceneCue                string               `json:"scene_cue,omitempty"`
	SourceText              string               `json:"source_text"`
	RequiredNames           []dom.NameBinding    `json:"required_names,omitempty"`
	RubyPairs               []dom.RubyPair       `json:"ruby_pairs,omitempty"`
	Phonology               PhonologicalFeatures `json:"phonology,omitempty"`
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
	TargetLanguage    string                   `json:"target_language"`
	FormatProfile     string                   `json:"format_profile,omitempty"`
	ChapterSummary    string                   `json:"chapter_summary,omitempty"`
	Characters        []CharacterProfileBrief  `json:"characters,omitempty"`
	Relations         []CharacterRelationBrief `json:"relations,omitempty"`
	Glossary          []GlossaryBrief          `json:"glossary,omitempty"`
	PrecedingDialogue []store.DialogueTurn     `json:"preceding_dialogue,omitempty"`
	NextPagePreview   []NextPagePreviewLine    `json:"next_page_preview,omitempty"`
	PageScript        []ScriptNodeInput        `json:"page_script,omitempty"`
	Nodes             []ScriptNodeInput        `json:"nodes"`
	AuditMode         bool                     `json:"-"`
	RepairMode        bool                     `json:"-"`
}

type ScriptTurnResult struct {
	ID             string            `json:"id"`
	Intent         string            `json:"intent"`
	TargetSegments []string          `json:"target_segments"`
	Rubies         []RubyTranslation `json:"rubies"`
}

// PageCompileOptions carries optional chapter-window state from the Orchestrator
// so batch chapter translation skips redundant per-page Stage-1/Stage-2 work and
// receives cross-page lookahead context.
type PageCompileOptions struct {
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

// SupportsScriptPipeline reports whether the compiler's backend supports the
// 3-stage perception -> chapter planner -> ordered script localization architecture.
func (c *Compiler) SupportsScriptPipeline() bool {
	c = c.snapshot()
	return c.backend != nil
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
	pipelineBackend := c.backend
	if !c.cfg.LLMVision || len(rawPNG) == 0 {
		return nil
	}

	targetLang := strings.TrimSpace(pageCompileOptionsFromContext(ctx).TargetLang)
	if targetLang == "" {
		targetLang = strings.TrimSpace(pageDOM.TargetLang)
	}
	if targetLang == "" {
		targetLang = strings.TrimSpace(c.cfg.TargetLang)
	}
	if targetLang != "" {
		ctx = context.WithValue(ctx, targetLangOverrideKey{}, targetLang)
	}

	ctx = context.WithValue(ctx, pageImageKey{}, rawPNG)
	if decoded, _, decErr := image.Decode(bytes.NewReader(rawPNG)); decErr == nil {
		ctx = context.WithValue(ctx, parsedPageImageKey{}, decoded)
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

	// Preserve partitioned transcription for mega-nodes (>LLMSourceLineBatchSize lines)
	// or explicit source-only prepass mode.
	if c.cfg.LLMSourcePrepass {
		if err := c.transcribePage(ctx, st, workID, chapterTitle, pageIndex, pageDOM, rawPNG, requests); err != nil {
			return fmt.Errorf("source transcription failed: %w", err)
		}
	} else {
		if err := c.transcribeMegaNodes(ctx, st, workID, chapterTitle, pageIndex, pageDOM, rawPNG, requests); err != nil {
			return fmt.Errorf("mega-node source transcription failed: %w", err)
		}
	}

	// Check Stage-1 perception checkpoint in RecognitionProgress.
	perceptHash, err := perceptionContextHash(c.cfg, targetLang, pageDOM.FormatProfile, requests, rawPNG)
	if err != nil {
		return err
	}
	var perception PagePerception
	cached := false
	if pageDOM.RecognitionProgress != nil && pageDOM.RecognitionProgress.ContextHash == perceptHash && len(pageDOM.RecognitionProgress.Perception) > 0 {
		if json.Unmarshal(pageDOM.RecognitionProgress.Perception, &perception) == nil && len(perception.Nodes) == len(requests) {
			cached = true
			log.Printf("[narrative] resumed Stage-1 perception for %d nodes", len(requests))
		}
	}

	if !cached {
		pCtx := context.WithValue(ctx, temperatureOverrideKey{}, 0.05)
		// Run in bounded batches if page exceeds LLMBatchSize.
		limit := c.cfg.LLMBatchSize
		if limit <= 0 || limit >= len(requests) {
			started := time.Now()
			log.Printf("[narrative] Stage-1 perceiving %d nodes", len(requests))
			perception, err = perceiveCompleteWithBatchFallback(pCtx, pipelineBackend, pageDOM.FormatProfile, requests)
			if err != nil {
				return fmt.Errorf("stage-1 visual perception failed: %w", err)
			}
			log.Printf("[narrative] Stage-1 perceived %d nodes in %s", len(perception.Nodes), time.Since(started).Round(time.Millisecond))
		} else {
			for start := 0; start < len(requests); start += limit {
				batch := requests[start:min(start+limit, len(requests))]
				sub, bErr := perceiveCompleteWithBatchFallback(pCtx, pipelineBackend, pageDOM.FormatProfile, batch)
				if bErr != nil {
					return fmt.Errorf("stage-1 visual perception batch failed: %w", bErr)
				}
				perception.Nodes = append(perception.Nodes, sub.Nodes...)
			}
		}
		// Persist Stage-1 checkpoint independently of translation so restarts never re-run OCR,
		// keeping RecognitionProgress.Results strictly compatible with dom.SourceTranscription.
		// When LLMSourcePrepass already owns RecognitionProgress, keep its source-only checkpoint intact.
		if !c.cfg.LLMSourcePrepass {
			if encoded, mErr := json.Marshal(perception); mErr == nil {
				if pageDOM.RecognitionProgress == nil || pageDOM.RecognitionProgress.ContextHash != perceptHash {
					pageDOM.RecognitionProgress = &dom.RecognitionProgress{
						ContextHash: perceptHash,
						Results:     make(map[string]json.RawMessage, len(perception.Nodes)),
					}
				}
				pageDOM.RecognitionProgress.Perception = encoded
				for _, pn := range perception.Nodes {
					isTxt := pn.IsText && pn.Role != "non_text" && strings.TrimSpace(pn.SourceText) != ""
					lines := []string{}
					lineOrder := []int{}
					if isTxt {
						lines = strings.Split(strings.TrimSpace(pn.SourceText), "\n")
						lineOrder = make([]int, len(lines))
						for li := range lines {
							lineOrder[li] = li
						}
					}
					stEntry := dom.SourceTranscription{
						ID:        pn.ID,
						IsText:    &isTxt,
						LineTexts: lines,
						LineOrder: lineOrder,
						Reason:    strings.TrimSpace(pn.Reason),
					}
					if rawEntry, rErr := json.Marshal(stEntry); rErr == nil {
						pageDOM.RecognitionProgress.Results[pn.ID] = rawEntry
					}
				}
				if st != nil {
					_ = st.SaveRecognitionProgress(ctx, workID, chapterTitle, pageIndex, pageDOM.RecognitionProgress)
				}
			}
		}
	}

	applyPerceptionToPageDOM(pageDOM, requests, perception)
	return nil
}

func perceiveCompleteWithBatchFallback(
	ctx context.Context,
	backend ScriptPipelineBackend,
	formatProfile string,
	requests []NodeTranslationRequest,
) (PagePerception, error) {
	if len(requests) == 0 {
		return PagePerception{}, nil
	}
	res, err := backend.PerceivePage(ctx, formatProfile, requests)
	if err == nil {
		return res, nil
	}
	if len(requests) < 2 || ctx.Err() != nil || !errors.Is(err, errTranslationBatchLimit) {
		return PagePerception{}, err
	}
	mid := len(requests) / 2
	left, err := perceiveCompleteWithBatchFallback(ctx, backend, formatProfile, requests[:mid])
	if err != nil {
		return PagePerception{}, err
	}
	right, err := perceiveCompleteWithBatchFallback(ctx, backend, formatProfile, requests[mid:])
	if err != nil {
		return PagePerception{}, err
	}
	return PagePerception{
		Nodes: append(left.Nodes, right.Nodes...),
	}, nil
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
		Implementation  [6][32]byte
	}{
		profile, targetLang, requests, cfg.LLMBaseURL, cfg.LLMModel, cfg.LLMReasoningEffort, cfg.PreserveArtText,
		sha256.Sum256(rawPNG),
		[6][32]byte{
			sha256.Sum256(scriptPipelineImplementation),
			sha256.Sum256(compilerImplementation),
			sha256.Sum256(transcriptionImplementation),
			sha256.Sum256(visionImplementation),
			sha256.Sum256(hanziEquivImplementation),
			sha256.Sum256([]byte(hanziVariantsData)),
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

	// Apply VLM visual reading_order correction if it forms a valid permutation
	// covering every perceived surviving node ID.
	if len(perception.ReadingOrder) > 0 && len(surviving) > 1 {
		rankByID := make(map[string]int, len(perception.ReadingOrder))
		valid := true
		for _, id := range perception.ReadingOrder {
			if _, dup := rankByID[id]; dup {
				valid = false
				break
			}
			rankByID[id] = len(rankByID)
		}
		if valid {
			allCovered := true
			var perceivedSlots []int
			for idx, n := range surviving {
				if n.KeepOriginal {
					continue
				}
				if _, ok := rankByID[n.ID]; !ok {
					allCovered = false
					break
				}
				perceivedSlots = append(perceivedSlots, idx)
			}
			if allCovered && len(perceivedSlots) > 1 {
				reordered := make([]dom.TextNode, len(perceivedSlots))
				for i, slot := range perceivedSlots {
					reordered[i] = surviving[slot]
				}
				sort.SliceStable(reordered, func(i, j int) bool {
					return rankByID[reordered[i].ID] < rankByID[reordered[j].ID]
				})
				for i, slot := range perceivedSlots {
					surviving[slot] = reordered[i]
				}
				for rank := range surviving {
					surviving[rank].ReadingOrder = rank
				}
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
	pipelineBackend, ok := c.backend.(ScriptPipelineBackend)
	if !ok || len(pages) == 0 {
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
		TargetLanguage: targetLang,
		Pages:          pages,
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
	plan, err := pipelineBackend.PlanChapter(planCtx, targetLang, input)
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
	pipelineBackend ScriptPipelineBackend,
) error {
	opts := pageCompileOptionsFromContext(ctx)

	// Stage 1: Visual Perception & Transcription (unless already executed in chapter window).
	if c.cfg.LLMVision && len(rawPNG) > 0 && !opts.AlreadyPerceived {
		pOpts := opts
		if pOpts.TargetLang == "" {
			pOpts.TargetLang = targetLang
		}
		if err := c.PerceivePageDOM(WithPageCompileOptions(ctx, pOpts), st, workID, chapterTitle, pageIndex, pageDOM, rawPNG); err != nil {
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
	isManualProbe := len(pageDOM.Nodes) == 1 && pageDOM.Nodes[0].ID == "manual_probe"
	if !opts.SkipChapterPlan && !isManualProbe {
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
			if n.SpeakerAppearanceB64 != "" {
				if cached, ok := clusterToChar[n.SpeakerClusterID]; ok {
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

	// Stage 3: Ordered Whole-Page Script Localization & Polish.
	if c.cfg.LLMVision && len(rawPNG) > 0 {
		ctx = context.WithValue(ctx, pageImageKey{}, rawPNG)
		if decoded, _, decErr := image.Decode(bytes.NewReader(rawPNG)); decErr == nil {
			ctx = context.WithValue(ctx, parsedPageImageKey{}, decoded)
		}
	}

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

	// Setup Stage-3 checkpoint keyed by exact localization input.
	stage3HashBytes, err := json.Marshal(struct {
		FormatProfile   string
		TargetLang      string
		Summary         string
		Cast            []CharacterProfileBrief
		Relations       []CharacterRelationBrief
		Glossary        []GlossaryBrief
		PriorTurns      []store.DialogueTurn
		NextPreview     []NextPagePreviewLine
		Nodes           []ScriptNodeInput
		Endpoint, Model string
		ReasoningEffort string
		Vision          bool
		Image           [32]byte
		Implementation  [5][32]byte
	}{
		pageDOM.FormatProfile, targetLang, chapterSummary, castBriefs, relBriefs, glossBriefs,
		priorTurns, opts.NextPagePreview, scriptNodes,
		c.cfg.LLMBaseURL, c.cfg.LLMModel, c.cfg.LLMReasoningEffort, c.cfg.LLMVision,
		sha256.Sum256(rawPNG),
		[5][32]byte{
			sha256.Sum256(scriptPipelineImplementation),
			sha256.Sum256(compilerImplementation),
			sha256.Sum256(fidelityImplementation),
			sha256.Sum256(hanziEquivImplementation),
			sha256.Sum256([]byte(hanziVariantsData)),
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
			if st == nil {
				return nil
			}
			return st.SaveTranslationProgress(ctx, workID, chapterTitle, pageIndex, pageDOM.TranslationProgress)
		},
	}

	baseInput := ScriptLocalizationInput{
		TargetLanguage:    targetLang,
		FormatProfile:     pageDOM.FormatProfile,
		ChapterSummary:    chapterSummary,
		Characters:        castBriefs,
		Relations:         relBriefs,
		Glossary:          glossBriefs,
		PrecedingDialogue: priorTurns,
		NextPagePreview:   opts.NextPagePreview,
		PageScript:        scriptNodes,
	}

	resByID, err := c.localizeScriptComplete(ctx, pipelineBackend, targetLang, baseInput, requests, scriptNodes, checkpoint)
	if err != nil {
		return fmt.Errorf("stage-3 script localization failed: %w", err)
	}

	// Optional whole-page polish audit when explicitly enabled by user.
	if c.cfg.LLMVisionAudit {
		auditNodes := slices.Clone(scriptNodes)
		for i := range auditNodes {
			if res, ok := resByID[auditNodes[i].ID]; ok {
				auditNodes[i].DraftTranslation = res.TargetText
			}
		}
		auditInput := baseInput
		auditInput.PageScript = auditNodes
		auditInput.AuditMode = true
		audited, aErr := c.localizeScriptComplete(ctx, pipelineBackend, targetLang, auditInput, requests, auditNodes, nil)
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
		captionNodes := make([]ScriptNodeInput, 0, len(captionReqs))
		for idx, cr := range captionReqs {
			sn := buildSingleScriptNodeInput(idx+1, cr, domByID[cr.ID])
			sn.Correction = cr.Correction
			captionNodes = append(captionNodes, sn)
		}
		capInput := baseInput
		capInput.RepairMode = true
		capCtx := context.WithValue(ctx, pageImageKey{}, []byte(nil))
		fixed, cErr := c.localizeScriptComplete(capCtx, pipelineBackend, targetLang, capInput, captionReqs, captionNodes, nil)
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
			if len(n.RubyPairs) == 1 && len(res.Rubies) == 1 && st != nil {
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

	// Sort candidate source terms longest-first so compound names take precedence cleanly.
	sources := make([]string, 0, len(canonical))
	for s := range canonical {
		sources = append(sources, s)
	}
	sort.Slice(sources, func(i, j int) bool {
		li, lj := utf8.RuneCountInString(sources[i]), utf8.RuneCountInString(sources[j])
		if li != lj {
			return li > lj
		}
		return sources[i] < sources[j]
	})

	var bindings []dom.NameBinding
	for _, src := range sources {
		// Require at least 2 runes to avoid locking single common characters.
		if utf8.RuneCountInString(src) < 2 {
			continue
		}
		tgt := canonical[src]
		var ownerIDs []string
		for _, n := range nodes {
			if n.KeepOriginal || effectiveVisualRole(n.BubbleKind, n.VisualRole) == "sfx" {
				continue
			}
			if dom.ContainsName(n.SourceText, src) {
				ownerIDs = append(ownerIDs, n.ID)
			}
		}
		if len(ownerIDs) == 0 {
			continue
		}
		kind := kindBySource[src]
		if kind == "" {
			kind = "person"
		}
		bindings = append(bindings, dom.NameBinding{
			Source: src,
			Target: tgt,
			Nodes:  ownerIDs,
			Kind:   kind,
		})
	}
	return bindings
}

func (c *Compiler) localizeScriptComplete(
	ctx context.Context,
	backend ScriptPipelineBackend,
	targetLang string,
	baseInput ScriptLocalizationInput,
	requests []NodeTranslationRequest,
	scriptNodes []ScriptNodeInput,
	checkpoint *translationCheckpoint,
) (map[string]NodeTranslationResult, error) {
	reqByID := make(map[string]NodeTranslationRequest, len(requests))
	for _, r := range requests {
		reqByID[r.ID] = r
	}
	accepted := make(map[string]NodeTranslationResult, len(scriptNodes))
	if checkpoint != nil {
		for _, sn := range scriptNodes {
			if raw := checkpoint.progress.Results[sn.ID]; len(raw) > 0 {
				var saved NodeTranslationResult
				if err := json.Unmarshal(raw, &saved); err == nil && saved.ID == sn.ID && strings.TrimSpace(saved.TargetText) != "" {
					accepted[sn.ID] = saved
				}
			}
		}
		if len(accepted) > 0 {
			log.Printf("[narrative] resumed %d/%d Stage-3 localized nodes", len(accepted), len(scriptNodes))
		}
	}

	pending := make([]ScriptNodeInput, 0, len(scriptNodes))
	for _, sn := range scriptNodes {
		if _, ok := accepted[sn.ID]; !ok {
			pending = append(pending, sn)
		}
	}

	batchLimit := c.cfg.LLMBatchSize
	if batchLimit <= 0 || batchLimit > len(pending) {
		batchLimit = max(1, len(pending))
	}
	repairAttempts := make(map[string]int)

	for len(pending) > 0 {
		batch := pending[:min(batchLimit, len(pending))]
		input := baseInput
		input.Nodes = batch

		// Choose stage-appropriate temperature: lively 0.45 for primary translation,
		// steadier 0.25 for audit/targeted repairs.
		temp := 0.45
		if input.AuditMode || input.RepairMode || slices.ContainsFunc(batch, func(n ScriptNodeInput) bool { return n.Correction != "" }) {
			temp = 0.25
		}
		callCtx := context.WithValue(ctx, temperatureOverrideKey{}, temp)
		if slices.ContainsFunc(batch, func(n ScriptNodeInput) bool { return n.Correction != "" }) {
			input.RepairMode = true
		} else {
			callouts := make([]NodeTranslationRequest, 0, len(batch))
			for _, sn := range batch {
				callouts = append(callouts, reqByID[sn.ID])
			}
			callCtx = context.WithValue(callCtx, stage3CalloutsKey{}, callouts)
		}

		started := time.Now()
		log.Printf("[narrative] Stage-3 localizing %d script nodes (temp=%.2f)", len(batch), temp)
		turns, err := backend.LocalizeScript(callCtx, targetLang, input)
		if err != nil {
			if len(batch) < 2 || ctx.Err() != nil || !errors.Is(err, errTranslationBatchLimit) {
				return nil, err
			}
			batchLimit = max(1, len(batch)/2)
			log.Printf("[narrative] Stage-3 upstream limited %d nodes; retrying with %d", len(batch), batchLimit)
			continue
		}
		log.Printf("[narrative] Stage-3 localized %d nodes in %s", len(turns), time.Since(started).Round(time.Millisecond))

		if len(turns) != len(batch) {
			return nil, fmt.Errorf("stage-3 localization returned %d of %d turns", len(turns), len(batch))
		}

		isTextTrue := true
		repairs := make(map[string]ScriptNodeInput)
		for i, turn := range turns {
			sn := batch[i]
			if turn.ID != sn.ID {
				return nil, fmt.Errorf("stage-3 turn %d belongs to %q, got %q", i, sn.ID, turn.ID)
			}
			req := reqByID[sn.ID]
			res := NodeTranslationResult{
				ID:             sn.ID,
				SourceText:     req.SourceText,
				IsText:         &isTextTrue,
				Reason:         strings.TrimSpace(turn.Intent),
				TargetText:     strings.Join(turn.TargetSegments, ""),
				TargetSegments: turn.TargetSegments,
				Rubies:         turn.Rubies,
				CaptionOrdinal: req.CaptionOrdinal,
			}
			res = removeProtectedCaptionOrdinal(req, res)
			if isChineseTargetLang(targetLang) {
				res.TargetText, res.TargetSegments = normalizeChineseEllipses(res.TargetText, res.TargetSegments)
			}

			issue := translationFidelityIssueForLang(req, res, false, targetLang)
			if issue == "" {
				issue = nameIssue(req, res.TargetText)
			}
			if issue == "" && isChineseTargetLang(targetLang) &&
				res.TargetText == req.SourceText &&
				strings.ContainsFunc(req.SourceText, func(r rune) bool { return unicode.In(r, unicode.Hiragana, unicode.Katakana) }) {
				issue = "译文直接照抄了日文原文，请改写为自然流畅的中文台词。"
			}
			if issue != "" {
				attempts := repairAttempts[sn.ID]
				if attempts >= 2 {
					return nil, fmt.Errorf("translation fidelity repair failed for %s: %s", sn.ID, issue)
				}
				repairAttempts[sn.ID] = attempts + 1
				retryNode := sn
				if attempts == 0 {
					retryNode.DraftTranslation = res.TargetText
				} else {
					retryNode.DraftTranslation = ""
				}
				retryNode.Correction = issue
				repairs[sn.ID] = retryNode
				continue
			}
			accepted[sn.ID] = res
		}

		// After initial pass finishes on the whole page, check cross-node bracket balance
		// and cross-node accidental copy/swap (identical target across distinct non-SFX sources).
		if len(repairs) == 0 && len(pending) == len(batch) {
			unbalanced := pageTargetUnbalancedNodes(requests, accepted)
			for idx := range unbalanced {
				req := requests[idx]
				if repairAttempts[req.ID] < 1 {
					repairAttempts[req.ID]++
					for _, sn := range scriptNodes {
						if sn.ID == req.ID {
							sn.DraftTranslation = accepted[req.ID].TargetText
							sn.Correction = "括号/引号未成对闭合，请修正配对标点并保持整句自然完整。"
							delete(accepted, req.ID)
							repairs[req.ID] = sn
							break
						}
					}
				}
			}
			if dupIDs := findDistinctSourceDuplicateTargets(scriptNodes, accepted); len(dupIDs) > 0 {
				for _, id := range dupIDs {
					if repairAttempts[id] < 1 {
						repairAttempts[id]++
						for _, sn := range scriptNodes {
							if sn.ID == id {
								sn.DraftTranslation = accepted[id].TargetText
								sn.Correction = fmt.Sprintf("译文与本页另一不同原文气泡完全重复；请严格对照本节点自己的原文 %q 重新翻译，勿错位串台。", sn.SourceText)
								delete(accepted, id)
								repairs[id] = sn
								break
							}
						}
					}
				}
			}
		}

		if checkpoint != nil {
			for _, sn := range batch {
				if res, ok := accepted[sn.ID]; ok {
					if data, mErr := json.Marshal(res); mErr == nil {
						checkpoint.progress.Results[sn.ID] = data
					}
				}
			}
			if sErr := checkpoint.save(); sErr != nil {
				return nil, fmt.Errorf("save Stage-3 translation progress: %w", sErr)
			}
		}

		var nextPending []ScriptNodeInput
		for _, sn := range batch {
			if retry, needsRepair := repairs[sn.ID]; needsRepair {
				nextPending = append(nextPending, retry)
			}
		}
		// Include any bracket-repaired nodes from earlier batches on this page.
		for id, retry := range repairs {
			if !slices.ContainsFunc(nextPending, func(s ScriptNodeInput) bool { return s.ID == id }) {
				nextPending = append(nextPending, retry)
			}
		}
		pending = append(nextPending, pending[len(batch):]...)
	}

	return accepted, nil
}

// ==================== OpenAICompatibleBackend 3-Stage Implementation ====================

func (b *OpenAICompatibleBackend) PerceivePage(
	ctx context.Context,
	formatProfile string,
	nodes []NodeTranslationRequest,
) (PagePerception, error) {
	rawImg, ok := ctx.Value(pageImageKey{}).([]byte)
	if !ok || len(rawImg) == 0 {
		return PagePerception{}, errors.New("stage-1 visual perception requires original page pixels")
	}
	source, err := decodePageImage(ctx, rawImg)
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
	} else {
		prompt = fmt.Sprintf(`You are the lead localization editor planning consistent translation into %s across these comic pages.
Respect all established spellings in existing_characters and existing_glossary.
1. Extract named characters (name_raw, target name, first_person habit, brief speech_style).
2. Extract explicit directed speaker->addressee honorific/register relations using target names.
3. Extract proper names (people, teams/guilds, places, recurring terms) into glossary; exclude common words and sound effects.
4. Write a concise 2-4 sentence rolling chapter_summary merging existing_summary with the new events.`, targetLang)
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

func findDistinctSourceDuplicateTargets(scriptNodes []ScriptNodeInput, accepted map[string]NodeTranslationResult) []string {
	normalize := func(s string) string {
		var b strings.Builder
		for _, r := range strings.TrimSpace(s) {
			if unicode.IsSpace(r) {
				continue
			}
			b.WriteRune(unicode.ToLower(r))
		}
		return b.String()
	}
	type entry struct {
		id  string
		src string
	}
	byTarget := make(map[string][]entry)
	for _, sn := range scriptNodes {
		if sn.Role == "sfx" {
			continue
		}
		res, ok := accepted[sn.ID]
		if !ok {
			continue
		}
		normSrc := normalize(sn.SourceText)
		normTgt := normalize(res.TargetText)
		if utf8.RuneCountInString(normSrc) < 4 || utf8.RuneCountInString(normTgt) < 4 {
			continue
		}
		byTarget[normTgt] = append(byTarget[normTgt], entry{id: sn.ID, src: normSrc})
	}
	seen := make(map[string]bool)
	var flagged []string
	for _, group := range byTarget {
		if len(group) < 2 {
			continue
		}
		distinctSrc := false
		for i := 1; i < len(group); i++ {
			if group[i].src != group[0].src {
				distinctSrc = true
				break
			}
		}
		if !distinctSrc {
			continue
		}
		for _, e := range group {
			if !seen[e.id] {
				seen[e.id] = true
				flagged = append(flagged, e.id)
			}
		}
	}
	return flagged
}

func (b *OpenAICompatibleBackend) LocalizeScript(
	ctx context.Context,
	targetLang string,
	input ScriptLocalizationInput,
) ([]ScriptTurnResult, error) {
	// Expose ONLY the visual callout badge number (1..N matching #1..#N on the overview image)
	// on the wire so post-reordering/post-filtering internal node IDs (e.g. node_006 at badge #5)
	// can never collide with image badges and cause cross-bubble translation swaps.
	type wireScriptNode struct {
		Badge                   int                  `json:"badge"`
		Panel                   *int                 `json:"panel,omitempty"`
		Role                    string               `json:"role"`
		Track                   string               `json:"track"`
		Speaker                 string               `json:"speaker,omitempty"`
		Addressee               string               `json:"addressee,omitempty"`
		FirstPersonRule         string               `json:"first_person_rule,omitempty"`
		SpeechStyleRule         string               `json:"speech_style_rule,omitempty"`
		RelationHonorific       string               `json:"relation_honorific,omitempty"`
		SceneCue                string               `json:"scene_cue,omitempty"`
		SourceText              string               `json:"source_text"`
		RequiredNames           []dom.NameBinding    `json:"required_names,omitempty"`
		RubyPairs               []dom.RubyPair       `json:"ruby_pairs,omitempty"`
		Phonology               PhonologicalFeatures `json:"phonology,omitempty"`
		DiscourseHint           string               `json:"discourse_hint,omitempty"`
		CharBudgetMax           int                  `json:"char_budget_max,omitempty"`
		ProtectedCaptionOrdinal bool                 `json:"protected_caption_ordinal,omitempty"`
		CaptionOrdinal          string               `json:"caption_ordinal,omitempty"`
		DraftTranslation        string               `json:"draft_translation,omitempty"`
		Correction              string               `json:"correction,omitempty"`
	}
	toWire := func(sn ScriptNodeInput, fallbackBadge int) wireScriptNode {
		badge := sn.Index
		if badge <= 0 {
			badge = fallbackBadge
		}
		return wireScriptNode{
			Badge:                   badge,
			Panel:                   sn.Panel,
			Role:                    sn.Role,
			Track:                   sn.Track,
			Speaker:                 sn.Speaker,
			Addressee:               sn.Addressee,
			FirstPersonRule:         sn.FirstPersonRule,
			SpeechStyleRule:         sn.SpeechStyleRule,
			RelationHonorific:       sn.RelationHonorific,
			SceneCue:                sn.SceneCue,
			SourceText:              sn.SourceText,
			RequiredNames:           sn.RequiredNames,
			RubyPairs:               sn.RubyPairs,
			Phonology:               sn.Phonology,
			DiscourseHint:           sn.DiscourseHint,
			CharBudgetMax:           sn.CharBudgetMax,
			ProtectedCaptionOrdinal: sn.ProtectedCaptionOrdinal,
			CaptionOrdinal:          sn.CaptionOrdinal,
			DraftTranslation:        sn.DraftTranslation,
			Correction:              sn.Correction,
		}
	}

	wireNodes := make([]wireScriptNode, len(input.Nodes))
	badges := make([]int, len(input.Nodes))
	idByBadge := make(map[int]string, len(input.Nodes))
	hasRubies := false
	for i, n := range input.Nodes {
		wn := toWire(n, i+1)
		wireNodes[i] = wn
		badges[i] = wn.Badge
		idByBadge[wn.Badge] = n.ID
		hasRubies = hasRubies || len(n.RubyPairs) > 0
	}

	var wirePageScript []wireScriptNode
	if len(input.PageScript) > 0 {
		sameFullScript := !input.RepairMode && len(input.PageScript) == len(wireNodes)
		if sameFullScript {
			for i, sn := range input.PageScript {
				badge := sn.Index
				if badge <= 0 {
					badge = i + 1
				}
				if badge != wireNodes[i].Badge {
					sameFullScript = false
					break
				}
			}
		}
		if !sameFullScript {
			wirePageScript = make([]wireScriptNode, len(input.PageScript))
			for i, sn := range input.PageScript {
				wirePageScript[i] = toWire(sn, i+1)
			}
		}
	}

	wirePayload := struct {
		TargetLanguage    string                   `json:"target_language"`
		FormatProfile     string                   `json:"format_profile,omitempty"`
		ChapterSummary    string                   `json:"chapter_summary,omitempty"`
		Characters        []CharacterProfileBrief  `json:"characters,omitempty"`
		Relations         []CharacterRelationBrief `json:"relations,omitempty"`
		Glossary          []GlossaryBrief          `json:"glossary,omitempty"`
		PrecedingDialogue []store.DialogueTurn     `json:"preceding_dialogue,omitempty"`
		NextPagePreview   []NextPagePreviewLine    `json:"next_page_preview,omitempty"`
		PageScript        []wireScriptNode         `json:"page_script,omitempty"`
		Nodes             []wireScriptNode         `json:"nodes"`
	}{
		TargetLanguage:    input.TargetLanguage,
		FormatProfile:     input.FormatProfile,
		ChapterSummary:    input.ChapterSummary,
		Characters:        input.Characters,
		Relations:         input.Relations,
		Glossary:          input.Glossary,
		PrecedingDialogue: input.PrecedingDialogue,
		NextPagePreview:   input.NextPagePreview,
		PageScript:        wirePageScript,
		Nodes:             wireNodes,
	}
	payloadJSON, err := json.Marshal(wirePayload)
	if err != nil {
		return nil, err
	}

	text := map[string]string{"type": "string"}
	ruby := map[string]any{
		"type": "object", "additionalProperties": false,
		"properties": map[string]any{"target_base": text, "target_ruby": text},
		"required":   []string{"target_base", "target_ruby"},
	}
	rubiesSchema := map[string]any{"type": "array", "items": ruby}
	if !hasRubies {
		rubiesSchema["maxItems"] = 0
	}
	turnSchema := map[string]any{
		"type":                 "object",
		"additionalProperties": false,
		"properties": map[string]any{
			"badge":           map[string]any{"type": "integer", "enum": badges},
			"intent":          text,
			"target_segments": map[string]any{"type": "array", "items": text, "minItems": 1},
			"rubies":          rubiesSchema,
		},
		"required": []string{"badge", "intent", "target_segments", "rubies"},
	}
	format := map[string]any{
		"type": "json_schema",
		"json_schema": map[string]any{
			"name":   "comic_page_script_localization",
			"strict": true,
			"schema": map[string]any{
				"type":                 "object",
				"additionalProperties": false,
				"properties": map[string]any{
					"turns": map[string]any{
						"type":     "array",
						"minItems": len(input.Nodes),
						"maxItems": len(input.Nodes),
						"items":    turnSchema,
					},
				},
				"required": []string{"turns"},
			},
		},
	}

	var sb strings.Builder
	if isChineseTargetLang(targetLang) {
		sb.WriteString("你是资深中文漫画汉化组主笔与精校。请结合整页原图（外置标号 #badge 与 nodes[].badge 一一对应）、人物设定、前序剧情与下一页预览，将本页漫画按阅读顺序译成地道、传神、有画面感的简体中文台词。\n")
		sb.WriteString("核心原则：\n")
		sb.WriteString("1. 先懂戏再落笔：必须严格按 nodes 顺序逐条输出 turns（每条 badge 与输入 nodes 一致，严禁串台）。每条先在 intent 中用一句简短中文点明说话人的真实潜台词、动作指向与语气，再据此写出自然中文台词 target_segments。\n")
		sb.WriteString("2. 彻底去除翻译腔与生硬直译：\n")
		sb.WriteString("   - 结合画面表情、手势与前后文理解言外之意，切忌望文生义或死搬源语字面词义（例如依据动作与上下文准确区分礼貌婉拒与赞许、区分称呼真人与称呼物体、使用地道中文事件与日常表达）。\n")
		sb.WriteString("   - 严格区分说话人与动作执行者：原文未点明主语时中文自然省略，绝不要给旁观解说的人擅自添上“我”。\n")
		sb.WriteString("   - 紧密衔接上下文指代与互动：两人接话、省略谓语或单音节应和/附和/惊讶短句时，必须贴合紧邻前一句的对话反应自然接茬（如赞同、附和、吐槽、质疑），绝不机械复读上句整段话或敷衍成无关感叹词。\n")
		sb.WriteString("   - 跨气泡或跨页未完句（参考 next_page_preview）保持语序流畅、标点衔接自然。\n")
		sb.WriteString("3. 人设与译名严格统一：必须遵循 characters 语气风格、relations 称谓敬语，以及 glossary / required_names 中既定的中文译名，不得漂移。\n")
		sb.WriteString("4. 精准区分角色类型（role）：dialogue/thought 按自然口语或内心独白翻译；narration 按精炼叙述腔翻译；sfx 结合画面动作、物体质感与 phonology（保留 repeated_pulses 节拍数和长音/拖尾节奏）选贴切精短的中文拟声或状态动作词，同格重复动作保持同一译法；绝不把无框对白译成拟声词。\n")
		sb.WriteString("5. 排版与保真：行文精炼顺口，适度照顾 char_budget_max，但绝不为了省字删减语义或压成残缺电报体。保留多位数、时间日期编号与伏字（如 ××），口语小序数可自然写成中文（如“第三名”）；中文省略号统一用六点“……”，禁止残留任何日文假名；target_segments 按自然词组切分供排版折行，程序会无空格直接拼接为最终文本。只有原文含 ruby_pairs 时才填 rubies。\n")
		if input.AuditMode {
			sb.WriteString("6. 精校模式：独立核对每个 draft_translation 与原图/原文，修正语义反转、主语错位、翻译腔、译名不统一和生硬重复，保留已经地道准确的译文。\n")
		}
		if input.RepairMode {
			sb.WriteString("6. 定向修正模式：重点修复每个节点 correction 中指出的具体问题，同时严格对照本节点 source_text 与整页 page_script 语境。\n")
		}
	} else {
		fmt.Fprintf(&sb, "You are a lead comic localizer translating this page into natural, vivid %s in reading order.\n", targetLang)
		sb.WriteString("1. Output turns strictly in nodes order matching each node's badge number (#badge on the overview image). First write a brief intent explaining speaker subtext, visual action/gesture, and tone, then write natural target_segments.\n")
		sb.WriteString("2. Ground every utterance in the full page artwork (#1..#N), scene_cue, preceding_dialogue, chapter_summary, and next_page_preview. Never flip speaker vs actor roles, invent unstated first-person subjects, echo a prior speaker mechanically, or flatten short conversational reactions into generic fillers.\n")
		sb.WriteString("3. Enforce characters, relations, glossary, and required_names verbatim. Match role (dialogue, thought, narration, sfx, sign) and preserve phonology rhythm, quantities, and anonymous masking marks.\n")
		sb.WriteString("4. Keep lines crisp for char_budget_max without dropping meaning. Segments concatenate verbatim without inserted spaces; populate rubies only when ruby_pairs is provided.\n")
		if input.AuditMode || input.RepairMode {
			sb.WriteString("5. Apply any supplied correction and refine stiff phrasing against the node's own source_text and full page_script.\n")
		}
	}

	var userContent any = string(payloadJSON)
	if rawImg, ok := ctx.Value(pageImageKey{}).([]byte); ok && len(rawImg) > 0 && !input.RepairMode {
		source, err := decodePageImage(ctx, rawImg)
		if err != nil {
			return nil, fmt.Errorf("decode page image for Stage 3: %w", err)
		}
		// Build scene overview callouts matching exact input.Nodes order (#1..#N).
		if callouts, ok := ctx.Value(stage3CalloutsKey{}).([]NodeTranslationRequest); ok && len(callouts) == len(input.Nodes) {
			overviewJPEG, err := buildSceneOverviewJPEGWithLimit(source, callouts, stage3OverviewMaxDim, stage3OverviewJPEGQuality)
			if err != nil {
				return nil, fmt.Errorf("build Stage-3 overview: %w", err)
			}
			userContent = []map[string]any{
				{"type": "text", "text": string(payloadJSON)},
				{"type": "text", "text": "Full original page with numbered callouts #1..#N matching nodes[].badge in exact reading order:"},
				{"type": "image_url", "image_url": map[string]string{"url": "data:image/jpeg;base64," + base64.StdEncoding.EncodeToString(overviewJPEG), "detail": "low"}},
			}
		}
	}

	raw, err := b.completeJSON(ctx, sb.String(), userContent, format, wireNodes)
	if err != nil {
		return nil, err
	}
	var decoded struct {
		Turns []struct {
			Badge          int               `json:"badge"`
			Intent         string            `json:"intent"`
			TargetSegments []string          `json:"target_segments"`
			Rubies         []RubyTranslation `json:"rubies"`
		} `json:"turns"`
	}
	if err := json.Unmarshal([]byte(extractJSONObject(raw)), &decoded); err != nil {
		return nil, fmt.Errorf("invalid Stage-3 localization JSON: %w", err)
	}
	if len(decoded.Turns) != len(input.Nodes) {
		return nil, fmt.Errorf("stage-3 localization returned %d of %d turns", len(decoded.Turns), len(input.Nodes))
	}
	out := make([]ScriptTurnResult, len(input.Nodes))
	seenBadge := make(map[int]bool, len(input.Nodes))
	byBadge := make(map[int]ScriptTurnResult, len(input.Nodes))
	for _, t := range decoded.Turns {
		id, ok := idByBadge[t.Badge]
		if !ok || seenBadge[t.Badge] {
			return nil, fmt.Errorf("stage-3 localization returned invalid or duplicate badge %d", t.Badge)
		}
		seenBadge[t.Badge] = true
		byBadge[t.Badge] = ScriptTurnResult{
			ID:             id,
			Intent:         t.Intent,
			TargetSegments: t.TargetSegments,
			Rubies:         t.Rubies,
		}
	}
	for i, bdg := range badges {
		out[i] = byBadge[bdg]
	}
	return out, nil
}

type stage3CalloutsKey struct{}
