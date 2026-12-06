package narrative

import (
	"bufio"
	"bytes"
	"context"
	"crypto/sha256"
	_ "embed"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"image"
	"image/color"
	"image/draw"
	"image/png"
	"io"
	"log"
	"math"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"slices"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
	"unicode"
	"unicode/utf8"

	"golang.org/x/image/font"
	"golang.org/x/image/font/basicfont"
	"golang.org/x/image/math/fixed"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

var ErrNoTranslationBackend = errors.New("no LLM translation endpoint configured (set PRISM_T_LLM_BASE_URL and PRISM_T_LLM_API_KEY, or pass --analyze-only)")

type lockedQuantityRewriteKey struct{}
type linkedCaptionReviewKey struct{}
type captionExamplesKey struct{}

var errTranslationBatchLimit = errors.New("translation request exceeded an upstream size or time limit")

type pageImageKey struct{}
type pageDraftKey struct{}
type dialogueExchangesKey struct{}
type localizeDialogueKey struct{}
type translationCheckpointKey struct{}
type reasoningEffortOverrideKey struct{}
type temperatureOverrideKey struct{}

//go:embed compiler.go
var compilerImplementation []byte

//go:embed script_pipeline.go
var scriptPipelineImplementation []byte

//go:embed fidelity.go
var fidelityImplementation []byte

//go:embed transcription.go
var transcriptionImplementation []byte

//go:embed dialogue.go
var dialogueImplementation []byte

//go:embed names.go
var namesImplementation []byte

//go:embed vision.go
var visionImplementation []byte

type translationCheckpoint struct {
	progress *dom.TranslationProgress
	save     func() error
}

// PhonologicalFeatures captures script-level acoustic morphology (elongation, geminate glottal stops,
// reduplication) without any hardcoded vocabulary table, enabling proportional expressive rendering.
type PhonologicalFeatures struct {
	ElongationCount int  `json:"elongation_count,omitempty"`
	GlottalStop     bool `json:"glottal_stop,omitempty"`
	Reduplicated    bool `json:"reduplicated,omitempty"`
	RepeatedPulses  int  `json:"repeated_pulses,omitempty"`
}

func ExtractPhonologicalFeatures(text string) PhonologicalFeatures {
	runes := []rune(strings.TrimSpace(text))
	var feat PhonologicalFeatures
	if len(runes) == 0 {
		return feat
	}
	for i, r := range runes {
		if r == 'ー' || r == '〜' || r == '～' || r == '—' {
			feat.ElongationCount++
		} else if i > 0 && runes[i-1] == r && unicode.In(r, unicode.Hiragana, unicode.Katakana, unicode.Latin) {
			feat.ElongationCount++
		}
		if r == 'っ' || r == 'ッ' {
			feat.GlottalStop = true
		}
	}
	// Detect ABAB / AA reduplication structure common in mimetic/ideophonic expressions
	clean := make([]rune, 0, len(runes))
	for _, r := range runes {
		if !unicode.IsPunct(r) && !unicode.IsSpace(r) {
			clean = append(clean, r)
		}
	}
	if len(clean) >= 4 && len(clean)%2 == 0 {
		half := len(clean) / 2
		if string(clean[:half]) == string(clean[half:]) {
			feat.Reduplicated = true
		}
	}
	if len(clean) >= 3 && unicode.In(clean[0], unicode.Hiragana, unicode.Katakana) {
		identical := true
		for _, r := range clean[1:] {
			if r != clean[0] {
				identical = false
				break
			}
		}
		if identical {
			feat.RepeatedPulses = len(clean)
		}
	}
	return feat
}

type NodeTranslationRequest struct {
	Referents                  []dom.NameBinding    `json:"implicit_referents,omitempty"`
	Names                      []dom.NameBinding    `json:"required_names,omitempty"`
	PanelIndex                 *int                 `json:"panel_index,omitempty"`
	ReplyContext               *replyContext        `json:"reply_context,omitempty"`
	ID                         string               `json:"id"`
	ReadingOrder               int                  `json:"reading_order"`
	Track                      string               `json:"track"`
	BubbleSemantics            string               `json:"bubble_semantics"`
	Speaker                    string               `json:"speaker,omitempty"`
	Addressee                  string               `json:"addressee,omitempty"`
	FirstPersonRule            string               `json:"first_person_rule,omitempty"`
	SpeechStyleRule            string               `json:"speech_style_rule,omitempty"`
	RelationHonorific          string               `json:"relation_honorific,omitempty"`
	DiscourseHint              string               `json:"discourse_hint,omitempty"`
	SourceText                 string               `json:"source_text"`
	SourceTextLocked           bool                 `json:"source_text_locked"`
	DraftTranslation           string               `json:"draft_translation,omitempty"`
	DraftIsText                *bool                `json:"draft_is_text,omitempty"`
	DraftReason                string               `json:"draft_reason,omitempty"`
	Correction                 string               `json:"correction,omitempty"`
	BBox                       []int                `json:"bbox"`
	SourceLines                [][]int              `json:"source_lines,omitempty"`
	SourceQuadrilaterals       [][][]float64        `json:"source_quadrilaterals,omitempty"`
	SourceReadings             []dom.SourceReading  `json:"source_readings,omitempty"`
	CaptionGroup               string               `json:"caption_group,omitempty"`
	ProtectedCaptionOrdinal    bool                 `json:"protected_caption_ordinal,omitempty"`
	CaptionOrdinal             string               `json:"caption_ordinal,omitempty"`
	SourceTrailingMarkCount    int                  `json:"source_trailing_mark_count,omitempty"`
	SourceExclamationCount     int                  `json:"source_exclamation_count,omitempty"`
	NeighborExclamationCount   int                  `json:"neighbor_exclamation_count,omitempty"`
	ReviewOutlinedContinuation bool                 `json:"review_outlined_continuation,omitempty"`
	RubyPairs                  []dom.RubyPair       `json:"ruby_pairs,omitempty"`
	Phonology                  PhonologicalFeatures `json:"phonology,omitempty"`
	CharBudgetMin              int                  `json:"char_budget_min"`
	CharBudgetMax              int                  `json:"char_budget_max"`
}

type RubyTranslation struct {
	TargetBase string `json:"target_base"`
	TargetRuby string `json:"target_ruby"`
}

type NodeTranslationResult struct {
	ID             string            `json:"id"`
	SourceText     string            `json:"source_text,omitempty"`
	IsText         *bool             `json:"is_text,omitempty"`
	Reason         string            `json:"reason,omitempty"`
	TargetText     string            `json:"target_text"`
	TargetSegments []string          `json:"target_segments"`
	Rubies         []RubyTranslation `json:"rubies,omitempty"`
	CaptionOrdinal string            `json:"caption_ordinal,omitempty"`
}

// Response keys own node identity. Reject repeated keys instead of allowing
// encoding/json's last-value-wins rule to silently discard a translation.
type keyedTranslations map[string]NodeTranslationResult

func (results *keyedTranslations) UnmarshalJSON(raw []byte) error {
	type generatedTranslation struct {
		ID             string            `json:"id"`
		SourceText     string            `json:"source_text"`
		IsText         *bool             `json:"is_text"`
		Reason         string            `json:"reason"`
		TargetSegments []string          `json:"target_segments"`
		Rubies         []RubyTranslation `json:"rubies"`
		CaptionOrdinal string            `json:"caption_ordinal"`
	}
	parsed, err := decodeKeyedObject(raw, "translations", func(result generatedTranslation) string { return result.ID })
	if err != nil {
		return err
	}
	*results = make(keyedTranslations, len(parsed))
	for id, generated := range parsed {
		(*results)[id] = NodeTranslationResult{ID: id, SourceText: generated.SourceText, IsText: generated.IsText, Reason: generated.Reason,
			TargetText: strings.Join(generated.TargetSegments, ""), TargetSegments: generated.TargetSegments, Rubies: generated.Rubies, CaptionOrdinal: generated.CaptionOrdinal}
	}
	return err
}

func decodeKeyedObject[T any](raw []byte, name string, identity func(T) string) (map[string]T, error) {
	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.DisallowUnknownFields()
	first, err := decoder.Token()
	if err != nil || first != json.Delim('{') {
		return nil, fmt.Errorf("%s must be an object keyed by node ID", name)
	}
	results := make(map[string]T)
	for decoder.More() {
		key, err := decoder.Token()
		if err != nil {
			return nil, err
		}
		id := key.(string)
		if _, duplicate := results[id]; duplicate {
			return nil, fmt.Errorf("%s returned duplicate key %q", name, id)
		}
		var result T
		if err := decoder.Decode(&result); err != nil {
			return nil, err
		}
		if identity(result) != id {
			return nil, fmt.Errorf("%s key %q disagrees with node ID %q", name, id, identity(result))
		}
		results[id] = result
	}
	_, err = decoder.Token()
	return results, err
}

// Backend abstracts the neural sequence localization model so tests and custom local engines
// plug in cleanly without ever polluting production code with hardcoded dictionaries.
type Backend interface {
	TranscribeNodes(context.Context, []SourceNodeRequest) ([]dom.SourceTranscription, error)
	OrderSourceLines(context.Context, SourceNodeRequest, []string) (SourceLineOrder, error)
	TranslateNodes(
		ctx context.Context,
		targetLang string,
		priorTurns []store.DialogueTurn,
		matchedGlossary []store.GlossaryTerm,
		nodes []NodeTranslationRequest,
	) ([]NodeTranslationResult, error)
}

type Compiler struct {
	mu            sync.RWMutex
	cfg           config.Config
	backend       Backend
	customBackend bool
}

func NewCompiler(cfg config.Config) *Compiler {
	c := &Compiler{cfg: cfg}
	if strings.TrimSpace(cfg.LLMBaseURL) != "" {
		c.backend = NewOpenAICompatibleBackend(cfg)
	}
	return c
}

func NewCompilerWithBackend(cfg config.Config, backend Backend) *Compiler {
	return &Compiler{
		cfg:           cfg,
		backend:       backend,
		customBackend: backend != nil,
	}
}

func (c *Compiler) Config() config.Config {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.cfg
}

func (c *Compiler) UpdateConfig(cfg config.Config) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.cfg = cfg
	if c.customBackend {
		return
	}
	if strings.TrimSpace(cfg.LLMBaseURL) != "" {
		c.backend = NewOpenAICompatibleBackend(cfg)
	} else {
		c.backend = nil
	}
}

func (c *Compiler) HasBackend() bool {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.backend != nil
}

func (c *Compiler) snapshot() *Compiler {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return &Compiler{
		cfg:           c.cfg,
		backend:       c.backend,
		customBackend: c.customBackend,
	}
}

// CompilePageTranslations grounds page speaker clusters to persistent Work Character entities via 64D
// cosine Re-ID, injects sliding cross-page chapter dialogue history + directed speaker->addressee
// honorific relations + relevant glossary hits, and enforces SDF-derived character budgets [N_min, N_max].
func (c *Compiler) CompilePageTranslations(
	ctx context.Context,
	st *store.Store,
	workID int64,
	chapterTitle string,
	pageIndex int,
	targetLang string,
	pageDOM *dom.PageDOM,
	rawPNG []byte,
) error {
	c = c.snapshot()
	if c.backend == nil {
		return ErrNoTranslationBackend
	}
	if len(pageDOM.Nodes) == 0 {
		return nil
	}
	for i := range pageDOM.Nodes {
		n := &pageDOM.Nodes[i]
		if strings.TrimSpace(n.SourceText) != "" {
			continue
		}
		if !c.cfg.LLMVision || len(rawPNG) == 0 {
			return fmt.Errorf("OCR produced no source text for node %q; translation requires source text or a vision backend with the original image", n.ID)
		}
		n.RecognitionPending = true
	}
	if c.cfg.LLMVision && len(rawPNG) > 0 {
		ctx = context.WithValue(ctx, pageImageKey{}, rawPNG)
		if decoded, _, decErr := image.Decode(bytes.NewReader(rawPNG)); decErr == nil {
			ctx = context.WithValue(ctx, parsedPageImageKey{}, decoded)
		}
	}
	if targetLang == "" {
		targetLang = c.cfg.TargetLang
	}

	// Route OpenAI-compatible and script-pipeline backends through the streamlined
	// 3-stage architecture (Stage 1 perception -> Stage 2 chapter planner -> Stage 3 ordered localization).
	if pipelineBackend, ok := c.backend.(ScriptPipelineBackend); ok {
		return c.compilePageScriptPipeline(ctx, st, workID, chapterTitle, pageIndex, targetLang, pageDOM, rawPNG, pipelineBackend)
	}

	// 1. Ground page-local speaker visual vectors against persistent Work Characters in SQLite
	clusterToChar := make(map[string]store.Character)
	charByClusterKey := make(map[string]store.Character)
	existingChars, err := st.ListCharacters(ctx, workID)
	if err != nil {
		return fmt.Errorf("list characters: %w", err)
	}
	for _, ec := range existingChars {
		charByClusterKey[ec.ClusterKey] = ec
	}

	for i := range pageDOM.Nodes {
		n := &pageDOM.Nodes[i]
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
				n.SpeakerClusterID = matched.ClusterKey
			}
		}
	}

	// 2. Load the work's terminology and character relations.
	allGlossary, err := st.ListGlossary(ctx, workID)
	if err != nil {
		return fmt.Errorf("load glossary: %w", err)
	}
	relations, err := st.ListRelations(ctx, workID)
	if err != nil {
		return fmt.Errorf("load character relations: %w", err)
	}

	relMap := buildRelationMap(relations)
	// 3. Build structured narrative nodes with inferred conversational addressee within adjacent primary turns
	requests := buildNodeTranslationRequests(pageDOM.Nodes, charByClusterKey, relMap, false, false)

	if len(requests) == 0 {
		return nil
	}
	if c.cfg.LLMVision && len(rawPNG) > 0 {
		if c.cfg.LLMSourcePrepass {
			if err := c.transcribePage(ctx, st, workID, chapterTitle, pageIndex, pageDOM, rawPNG, requests); err != nil {
				return fmt.Errorf("source transcription failed: %w", err)
			}
		} else {
			if err := c.transcribeMegaNodes(ctx, st, workID, chapterTitle, pageIndex, pageDOM, rawPNG, requests); err != nil {
				return fmt.Errorf("mega-node source transcription failed: %w", err)
			}
		}
	}
	annotateDiscourseTopology(requests)
	contextNodes := slices.Clone(pageDOM.Nodes)
	sourceByID := make(map[string]string, len(requests))
	for _, request := range requests {
		if request.SourceTextLocked && request.SourceText != "" {
			sourceByID[request.ID] = request.SourceText
		}
	}
	for i := range contextNodes {
		if source, ok := sourceByID[contextNodes[i].ID]; ok {
			contextNodes[i].SourceText = source
			contextNodes[i].RecognitionPending = false
		}
	}
	priorTurns, err := loadPrecedingDialogue(ctx, st, workID, chapterTitle, pageIndex, contextNodes)
	if err != nil {
		return fmt.Errorf("load prior dialogue: %w", err)
	}
	matchedGlossary := filterGlossaryForPage(allGlossary, contextNodes)
	// Keep only actual, validated backend outputs. The exact input context and
	// compiler implementation bind interrupted batches to this page/run; a new
	// model, image, glossary, context or algorithm cannot inherit stale answers.
	contextBytes, err := json.Marshal(struct {
		Requests                  []NodeTranslationRequest
		Turns                     []store.DialogueTurn
		Glossary                  []store.GlossaryTerm
		Language, Endpoint, Model string
		ReasoningEffort           string
		Vision                    bool
		PreserveArtText           bool
		Image                     [32]byte
		Implementation            [6][32]byte
	}{requests, priorTurns, matchedGlossary, targetLang, c.cfg.LLMBaseURL, c.cfg.LLMModel, c.cfg.LLMReasoningEffort, c.cfg.LLMVision, c.cfg.PreserveArtText, sha256.Sum256(rawPNG), [6][32]byte{sha256.Sum256(compilerImplementation), sha256.Sum256(fidelityImplementation), sha256.Sum256(transcriptionImplementation), sha256.Sum256(visionImplementation), sha256.Sum256(dialogueImplementation), sha256.Sum256(namesImplementation)}})
	if err != nil {
		return err
	}
	contextHash := fmt.Sprintf("%x", sha256.Sum256(contextBytes))
	if pageDOM.TranslationProgress == nil || pageDOM.TranslationProgress.ContextHash != contextHash {
		pageDOM.TranslationProgress = &dom.TranslationProgress{ContextHash: contextHash, Results: make(map[string]json.RawMessage)}
	}
	checkpoint := &translationCheckpoint{progress: pageDOM.TranslationProgress}
	checkpoint.save = func() error {
		return st.SaveTranslationProgress(ctx, workID, chapterTitle, pageIndex, checkpoint.progress)
	}
	ctx = context.WithValue(ctx, translationCheckpointKey{}, checkpoint)

	// 4. Holistic structured neural compilation
	visualSource := c.cfg.LLMVision && len(rawPNG) > 0
	initial := requests
	var dialogueResults map[string]NodeTranslationResult
	var names []dom.NameBinding
	if !visualSource {
		names, err = c.pageNames(ctx, st, workID, chapterTitle, pageIndex, targetLang, requests, allGlossary, priorTurns)
		if err != nil {
			return fmt.Errorf("identify page names: %w", err)
		}
		bindNames(requests, names)
		dialogueResults, err = c.translateExchanges(ctx, targetLang, priorTurns, matchedGlossary, requests, nil)
		if err != nil {
			return err
		}
		initial = slices.DeleteFunc(slices.Clone(requests), func(node NodeTranslationRequest) bool {
			_, done := dialogueResults[node.ID]
			return done
		})
	}
	results, err := c.translateComplete(ctx, targetLang, priorTurns, matchedGlossary, initial)
	if err != nil {
		return fmt.Errorf("translation backend failed: %w", err)
	}

	resByID := make(map[string]NodeTranslationResult, len(results))
	for _, res := range results {
		resByID[res.ID] = res
	}
	for id, res := range dialogueResults {
		resByID[id] = res
	}

	// Optional second-pass image-grounded audit when explicitly enabled.
	if c.cfg.LLMVision && c.cfg.LLMVisionAudit && len(rawPNG) > 0 {
		var auditRequests []NodeTranslationRequest
		for _, request := range requests {
			result := resByID[request.ID]
			if result.SourceText != "" {
				request.SourceText = result.SourceText
			}
			request.CaptionOrdinal = result.CaptionOrdinal
			request.DraftTranslation = result.TargetText
			request.DraftIsText = result.IsText
			request.DraftReason = result.Reason
			auditRequests = append(auditRequests, request)
		}
		if len(auditRequests) > 0 {
			annotateDiscourseTopology(auditRequests)
			// Every audit batch sees the complete actual page draft. Otherwise
			// names, references and split sentences can drift across batches.
			ctx = context.WithValue(ctx, pageDraftKey{}, auditRequests)
			audited, err := c.translateComplete(ctx, targetLang, priorTurns, matchedGlossary, auditRequests)
			if err != nil {
				return fmt.Errorf("image-grounded translation audit failed: %w", err)
			}
			for _, result := range audited {
				resByID[result.ID] = result
			}
		}
	} else if c.cfg.LLMVision && !c.cfg.LLMVisionAudit && len(rawPNG) > 0 {
		microRequests, pageDraft := collectSuspiciousMicroVerifyRequests(pageDOM.Nodes, requests, resByID)
		if len(microRequests) > 0 {
			microCtx := context.WithValue(ctx, translationCheckpointKey{}, (*translationCheckpoint)(nil))
			microCtx = context.WithValue(microCtx, pageDraftKey{}, pageDraft)
			verified, vErr := c.translateComplete(microCtx, targetLang, priorTurns, matchedGlossary, microRequests)
			if vErr != nil {
				return fmt.Errorf("targeted micro-verification failed: %w", vErr)
			}
			for _, result := range verified {
				resByID[result.ID] = result
			}
		}
	}
	if c.cfg.LLMVision && len(rawPNG) > 0 && !c.cfg.LLMSourcePrepass {
		if err := c.rejectUncorroboratedVisualDrafts(ctx, pageDOM.Nodes, requests, resByID); err != nil {
			return fmt.Errorf("independent source check failed: %w", err)
		}
	}
	if c.cfg.LLMVision && len(rawPNG) > 0 {
		sources := enclosuresNeedingSourceReview(pageDOM.Nodes, results, resByID)
		checked, err := c.readIndependentSource(ctx, sources)
		if err != nil {
			return fmt.Errorf("disputed enclosure transcription failed: %w", err)
		}
		confirmed := make(map[string]string)
		for _, result := range checked {
			if *result.IsText {
				text := transcribedSource(result)
				if text != resByID[result.ID].SourceText {
					confirmed[result.ID] = text
				}
			}
		}
		if len(confirmed) > 0 {
			pageDraft := buildPostPassPageDraft(requests, resByID)
			var retries []NodeTranslationRequest
			for i := range pageDraft {
				req := &pageDraft[i]
				if text, ok := confirmed[req.ID]; ok {
					req.SourceText, req.SourceTextLocked = text, true
					req.Phonology = ExtractPhonologicalFeatures(text)
					req.DraftTranslation, req.DraftIsText, req.DraftReason = "", nil, ""
					req.SourceReadings = nil
					req.Correction = "Translate the complete independently transcribed writing inside this enclosure. Use the fixed source, including its printed marks and any repeated strokes."
					retries = append(retries, *req)
				}
			}
			annotateDiscourseTopology(pageDraft)
			retryCtx := context.WithValue(ctx, translationCheckpointKey{}, (*translationCheckpoint)(nil))
			retryCtx = context.WithValue(retryCtx, pageDraftKey{}, pageDraft)
			retryCtx = context.WithValue(retryCtx, pageImageKey{}, []byte(nil))
			recovered, err := c.translateComplete(retryCtx, targetLang, priorTurns, matchedGlossary, retries)
			if err != nil {
				return fmt.Errorf("recovered enclosure translation failed: %w", err)
			}
			for _, result := range recovered {
				if result.IsText != nil && !*result.IsText {
					return fmt.Errorf("translation rejected independently confirmed enclosure %s", result.ID)
				}
				resByID[result.ID] = result
			}
			for i := range pageDOM.Nodes {
				node := &pageDOM.Nodes[i]
				if _, changed := confirmed[node.ID]; changed {
					node.Uncertainty.NeedsReview = true
					node.Uncertainty.Reasons = append(node.Uncertainty.Reasons, "enclosure_source_disagreement")
				}
			}
		}
		candidates := artworkSourceCandidates(pageDOM.Nodes, resByID)
		// The enclosure pass has already read these pixels without the draft.
		for _, enclosure := range checked {
			candidates = slices.DeleteFunc(candidates, func(candidate SourceNodeRequest) bool {
				return candidate.ID == enclosure.ID && *enclosure.IsText
			})
		}
		checked, err = c.readIndependentSource(context.WithValue(ctx, artworkSourceCheckKey{}, true), candidates)
		if err != nil {
			return fmt.Errorf("check single-glyph source crop: %w", err)
		}
		for _, reading := range checked {
			if !*reading.IsText {
				resByID[reading.ID] = NodeTranslationResult{ID: reading.ID, IsText: reading.IsText, Reason: reading.Reason}
			} else if sourceGlyphs(transcribedSource(reading)) != sourceGlyphs(resByID[reading.ID].SourceText) {
				for i := range pageDOM.Nodes {
					n := &pageDOM.Nodes[i]
					if n.ID == reading.ID && !containsString(n.Uncertainty.Reasons, "artwork_source_disagreement") {
						n.Uncertainty.NeedsReview = true
						n.Uncertainty.Reasons = append(n.Uncertainty.Reasons, "artwork_source_disagreement")
					}
				}
			}
		}
	}
	pageDraft := buildPostPassPageDraft(requests, resByID)
	if visualSource {
		names, err = c.pageNames(ctx, st, workID, chapterTitle, pageIndex, targetLang, pageDraft, allGlossary, priorTurns)
		if err != nil {
			return fmt.Errorf("identify page names: %w", err)
		}
		bindNames(requests, names)
		bindNames(pageDraft, names)
		// Visual discovery can change both the transcription and the set of
		// actual speakers. Compose the dialogue from that established source.
		dialogueResults, err = c.translateExchanges(ctx, targetLang, priorTurns, matchedGlossary, pageDraft, nil)
		if err != nil {
			return err
		}
		for id, res := range dialogueResults {
			resByID[id] = res
		}
		pageDraft = buildPostPassPageDraft(requests, resByID)
	}
	if replies := shortRepliesInContext(pageDraft); len(replies) > 0 {
		// Resolve the spoken intent independently of the visual draft.
		replyCtx := context.WithValue(ctx, pageDraftKey{}, []NodeTranslationRequest(nil))
		reviewed, err := c.translateComplete(replyCtx, targetLang, priorTurns, matchedGlossary, replies)
		if err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			log.Printf("[narrative] short dialogue review unavailable: %v", err)
		}
		pendingReview := make(map[string]bool, len(replies))
		for _, reply := range replies {
			pendingReview[reply.ID] = true
		}
		for _, result := range reviewed {
			if (result.IsText != nil && !*result.IsText) || len(result.TargetSegments) != 1 {
				continue
			}
			resByID[result.ID] = result
			delete(pendingReview, result.ID)
		}
		for i := range pageDOM.Nodes {
			node := &pageDOM.Nodes[i]
			if pendingReview[node.ID] && !containsString(node.Uncertainty.Reasons, "reply_context_unverified") {
				node.Uncertainty.NeedsReview = true
				node.Uncertainty.Reasons = append(node.Uncertainty.Reasons, "reply_context_unverified")
			}
		}
		pageDraft = buildPostPassPageDraft(requests, resByID)
	}
	captionRequests := linkedCaptionRequests(pageDraft)
	if len(captionRequests) > 0 {
		captionNodes := make([]dom.TextNode, 0, len(captionRequests))
		captionIDs := make(map[string]bool, len(captionRequests))
		for _, caption := range captionRequests {
			captionNodes = append(captionNodes, dom.TextNode{SourceText: caption.SourceText, RubyPairs: caption.RubyPairs})
			captionIDs[caption.ID] = true
		}
		captionTurns, err := loadPrecedingDialogue(ctx, st, workID, chapterTitle, pageIndex, captionNodes)
		if err != nil {
			return fmt.Errorf("load linked caption dialogue: %w", err)
		}
		var examples []store.DialogueTurn
		for _, n := range pageDraft {
			if !captionIDs[n.ID] && n.SourceText != "" && n.DraftTranslation != "" {
				examples = append(examples, store.DialogueTurn{PageIndex: pageIndex, SourceText: n.SourceText, TargetText: n.DraftTranslation})
			}
		}
		captionCtx := context.WithValue(ctx, translationCheckpointKey{}, (*translationCheckpoint)(nil))
		captionCtx = context.WithValue(captionCtx, pageDraftKey{}, captionRequests)
		captionCtx = context.WithValue(captionCtx, linkedCaptionReviewKey{}, true)
		captionCtx = context.WithValue(captionCtx, captionExamplesKey{}, examples)
		// The image review already fixed the owned transcription. Focus this
		// pass on the ordered source sentence and the shared translation.
		captionCtx = context.WithValue(captionCtx, pageImageKey{}, []byte(nil))
		captions, err := c.translateComplete(captionCtx, targetLang, captionTurns, filterGlossaryForPage(allGlossary, captionNodes), captionRequests)
		if err != nil {
			return fmt.Errorf("linked caption review failed: %w", err)
		}
		for _, result := range captions {
			if result.IsText != nil && !*result.IsText {
				return fmt.Errorf("linked caption review rejected confirmed caption %s", result.ID)
			}
			resByID[result.ID] = result
		}
	}
	// Legacy layouts, narration and surface labels may bypass dialogue
	// localization. Verify their final output with the same naming contract.
	if len(names) > 0 {
		finalDraft := buildPostPassPageDraft(requests, resByID)
		var revisions []NodeTranslationRequest
		for _, req := range finalDraft {
			if req.DraftIsText != nil && !*req.DraftIsText {
				continue
			}
			if issue := nameIssue(req, req.DraftTranslation); issue != "" {
				req.Correction, req.SourceTextLocked = issue, true
				revisions = append(revisions, req)
			}
		}
		if len(revisions) > 0 {
			revisionCtx := context.WithValue(ctx, pageDraftKey{}, finalDraft)
			revisionCtx = context.WithValue(revisionCtx, pageImageKey{}, []byte(nil))
			fixed, err := c.translateComplete(revisionCtx, targetLang, priorTurns, matchedGlossary, revisions)
			if err != nil {
				return fmt.Errorf("localize named mentions: %w", err)
			}
			for _, r := range fixed {
				if r.IsText != nil && !*r.IsText {
					return fmt.Errorf("translation rejected confirmed named mention %s", r.ID)
				}
				resByID[r.ID] = r
			}
		}
	}
	pageDOM.NameBindings = names
	pageDOM.TargetLang = targetLang
	needsReviewCount := 0
	verifiedNodes := make([]dom.TextNode, 0, len(pageDOM.Nodes))
	for i := range pageDOM.Nodes {
		n := &pageDOM.Nodes[i]
		if res, ok := resByID[n.ID]; ok {
			if res.IsText != nil && !*res.IsText {
				pageDOM.RejectedRegions = append(pageDOM.RejectedRegions, dom.RejectedRegion{ID: n.ID, BBox: n.BBox, Reason: res.Reason, SourceLines: n.SourceLines, SourceQuadrilaterals: n.SourceQuadrilaterals, SourceReadings: n.SourceReadings})
				continue
			}
			if strings.TrimSpace(res.SourceText) != "" && c.cfg.LLMVision {
				n.OCRText = n.SourceText
				n.SourceText = strings.TrimSpace(res.SourceText)
				n.RecognitionPending = false
			}
			n.TargetText = strings.TrimSpace(res.TargetText)
			n.TargetSegments = res.TargetSegments
			n.CaptionOrdinal = res.CaptionOrdinal
			// Never erase and re-render floating/diegetic markings (e.g. curved garment
			// prints or serial labels like "UNIT 01") when translation leaves the text identical.
			if isUnchangedSurfaceText(n.BubbleKind, n.SourceText, n.TargetText) ||
				(n.SourceExclamationCount > 0 && isExactExclamationGroup(n.SourceText, n.SourceExclamationCount) && isExactExclamationGroup(n.TargetText, n.SourceExclamationCount)) {
				pageDOM.RejectedRegions = append(pageDOM.RejectedRegions, dom.RejectedRegion{ID: n.ID, BBox: n.BBox, Reason: "unchanged_surface_text", SourceLines: n.SourceLines, SourceQuadrilaterals: n.SourceQuadrilaterals, SourceReadings: n.SourceReadings})
				continue
			}
			n.TargetRubyPairs = alignTargetRubies(n.TargetText, res.Rubies)
			if len(n.RubyPairs) == 1 && len(res.Rubies) == 1 {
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

// CompressShrunkNodes performs closed-loop editorial compression on nodes whose rendered
// SDF typography had to shrink far below the original lettering size (< 0.72x) due to
// character budget overflow, locking source_text and keeping the full page draft as context.
func (c *Compiler) CompressShrunkNodes(
	ctx context.Context,
	st *store.Store,
	workID int64,
	chapterTitle string,
	pageIndex int,
	targetLang string,
	pageDOM *dom.PageDOM,
	rawPNG []byte,
) (map[string]NodeTranslationResult, error) {
	c = c.snapshot()
	if c.backend == nil || pageDOM == nil || len(pageDOM.Nodes) == 0 {
		return nil, nil
	}
	reviewer, ok := c.backend.(interface {
		ReviewCompression(context.Context, string, []CompressionCandidate) (map[string]bool, error)
	})
	if !ok {
		return nil, nil
	}
	type soundEcho struct{ source, target string }
	echoes := make(map[soundEcho]int)
	type panelSound struct {
		panel int
		sound soundEcho
	}
	panelEchoes := make(map[panelSound]int)
	for _, n := range pageDOM.Nodes {
		source, target := strings.TrimSpace(n.SourceText), strings.TrimSpace(n.TargetText)
		if n.BubbleKind == "floating_sfx" && n.PanelIndex != nil {
			panelEchoes[panelSound{*n.PanelIndex, soundEcho{source, target}}]++
		}
		if !strings.ContainsAny(target, "—…") || (n.BubbleKind != "floating_sfx" && (n.BubbleKind != "speech_oval" || len(n.TailTip) != 0)) {
			continue
		}
		if ExtractPhonologicalFeatures(source).ElongationCount > 0 && strings.IndexFunc(source, func(r rune) bool {
			return !unicode.In(r, unicode.Katakana) && r != 'ー' && !unicode.IsPunct(r)
		}) == -1 {
			echoes[soundEcho{source, target}]++
		}
	}
	shrunk := make(map[string]bool)
	for _, n := range pageDOM.Nodes {
		srcTrim := strings.TrimSpace(n.SourceText)
		tgtTrim := strings.TrimSpace(n.TargetText)
		sound := soundEcho{srcTrim, tgtTrim}
		if echoes[sound] > 1 || (n.BubbleKind == "floating_sfx" && n.PanelIndex != nil && panelEchoes[panelSound{*n.PanelIndex, sound}] > 1) {
			// Rewriting an already matched echo in only one bubble can change
			// its rhythm while leaving the duplicate on this page intact.
			continue
		}
		scale := n.RenderedScaleRatio()
		srcRunes := utf8.RuneCountInString(strings.Join(strings.Fields(srcTrim), ""))
		cjkSrcRunes := 0
		for _, r := range srcTrim {
			if unicode.In(r, unicode.Han, unicode.Hiragana, unicode.Katakana, unicode.Hangul) {
				cjkSrcRunes++
			}
		}
		if n.CharBudgetMax > 0 &&
			!(n.CharBudgetMax < 4 && srcRunes >= 6) &&
			!(n.CharBudgetMax <= 4 && cjkSrcRunes >= 10) &&
			utf8.RuneCountInString(tgtTrim) > n.CharBudgetMax &&
			scale > 0 && scale < dom.MinEditorialTypeScale &&
			srcTrim != "" {
			// Skip impossible compression when mandatory verbatim digit/mask runs alone fill the budget.
			minMandatory := 0
			for _, tok := range writtenDigits.FindAllString(srcTrim, -1) {
				minMandatory += utf8.RuneCountInString(tok)
			}
			for _, tok := range anonymousMarks.FindAllString(srcTrim, -1) {
				minMandatory += utf8.RuneCountInString(tok)
			}
			pauseSlots := 0
			if trailingDotCount(srcTrim) >= 3 && trailingDotCount(tgtTrim) >= 3 {
				pauseSlots = utf8.RuneCountInString(tgtTrim) -
					utf8.RuneCountInString(strings.TrimRight(tgtTrim, ".．…⋯︙‥︰"))
			}
			if n.BubbleKind == "floating_sfx" {
				pulses := ExtractPhonologicalFeatures(srcTrim).RepeatedPulses
				minMandatory += pulses
				if pulses > 0 && n.SourceTrailingMarkCount >= 3 {
					pauseSlots = max(pauseSlots, 2)
				}
			}
			minMandatory += pauseSlots
			if minMandatory >= n.CharBudgetMax {
				continue
			}
			shrunk[n.ID] = true
		}
	}
	if len(shrunk) == 0 {
		return nil, nil
	}
	if targetLang == "" {
		targetLang = c.cfg.TargetLang
	}
	if c.cfg.LLMVision && len(rawPNG) > 0 {
		ctx = context.WithValue(ctx, pageImageKey{}, rawPNG)
		if decoded, _, decErr := image.Decode(bytes.NewReader(rawPNG)); decErr == nil {
			ctx = context.WithValue(ctx, parsedPageImageKey{}, decoded)
		}
	}

	var priorTurns []store.DialogueTurn
	var matchedGlossary []store.GlossaryTerm
	charByClusterKey := make(map[string]store.Character)
	var relMap map[[2]int64]store.CharacterRelation
	if st != nil {
		if chars, err := st.ListCharacters(ctx, workID); err == nil {
			for _, ch := range chars {
				charByClusterKey[ch.ClusterKey] = ch
			}
		}
		if rels, err := st.ListRelations(ctx, workID); err == nil {
			relMap = buildRelationMap(rels)
		}
		if turns, err := loadPrecedingDialogue(ctx, st, workID, chapterTitle, pageIndex, pageDOM.Nodes); err == nil {
			priorTurns = turns
		}
		if allG, err := st.ListGlossary(ctx, workID); err == nil {
			matchedGlossary = filterGlossaryForPage(allG, pageDOM.Nodes)
		}
	}

	pageDraft := buildNodeTranslationRequests(pageDOM.Nodes, charByClusterKey, relMap, true, true)
	if strings.EqualFold(pageDOM.TargetLang, targetLang) {
		bindNames(pageDraft, pageDOM.NameBindings)
	}
	annotateDiscourseTopology(pageDraft)
	linkedCaptions := captionContinuations(pageDraft)
	draftByID := make(map[string]NodeTranslationRequest, len(pageDraft))
	for _, dr := range pageDraft {
		draftByID[dr.ID] = dr
	}
	compressReqs := make([]NodeTranslationRequest, 0, len(shrunk))
	observedPauses := make(map[string]int)
	for _, n := range pageDOM.Nodes {
		if !shrunk[n.ID] || linkedCaptions[n.ID] != "" {
			continue
		}
		req, ok := draftByID[n.ID]
		if !ok {
			continue
		}
		req.SourceTextLocked = true
		req.DraftTranslation = n.TargetText
		req.Correction = fmt.Sprintf(
			"LAYOUT-SHRUNK COMPRESSION: the draft %q rendered at %.1fpx. Suggest a natural shorter line in %s if it preserves the complete speech act, content and register. The estimated budget of %d characters is a preference. If concision costs meaning or sounds clipped, return the full draft. Keep source_text locked.",
			n.TargetText, n.Layout.FontSize, targetLang, n.CharBudgetMax,
		)
		if dots := trailingDotCount(n.TargetText); dots >= 3 && trailingDotCount(req.SourceText) >= 3 {
			observedPauses[n.ID] = dots
			req.Correction += " Preserve the printed trailing pause already expressed in the draft."
		}
		compressReqs = append(compressReqs, req)
	}
	if len(compressReqs) == 0 {
		return nil, nil
	}

	subCtx := context.WithValue(ctx, translationCheckpointKey{}, (*translationCheckpoint)(nil))
	subCtx = context.WithValue(subCtx, pageDraftKey{}, pageDraft)
	focus := make(map[string]NodeTranslationRequest, len(compressReqs))
	for _, req := range compressReqs {
		focus[req.ID] = req
	}
	var results []NodeTranslationResult
	if pipelineBackend, ok := c.backend.(ScriptPipelineBackend); ok {
		domByID := make(map[string]dom.TextNode, len(pageDOM.Nodes))
		for _, n := range pageDOM.Nodes {
			domByID[n.ID] = n
		}
		allScript := buildScriptNodeInputs(pageDraft, domByID)
		compScript := make([]ScriptNodeInput, 0, len(compressReqs))
		for idx, cr := range compressReqs {
			compScript = append(compScript, buildSingleScriptNodeInput(idx+1, cr, domByID[cr.ID]))
		}
		var glossBriefs []GlossaryBrief
		for _, g := range matchedGlossary {
			glossBriefs = append(glossBriefs, GlossaryBrief{Source: g.SourceTerm, Target: g.TargetTerm, Notes: g.Notes})
		}
		compInput := ScriptLocalizationInput{
			TargetLanguage:    targetLang,
			FormatProfile:     pageDOM.FormatProfile,
			Glossary:          glossBriefs,
			PrecedingDialogue: priorTurns,
			PageScript:        allScript,
			Nodes:             compScript,
			RepairMode:        true,
		}
		compMap, cErr := c.localizeScriptComplete(subCtx, pipelineBackend, targetLang, compInput, compressReqs, compScript, nil)
		if cErr != nil {
			return nil, cErr
		}
		for _, cr := range compressReqs {
			if res, found := compMap[cr.ID]; found {
				results = append(results, res)
			}
		}
	} else {
		var err error
		results, err = c.translateComplete(subCtx, targetLang, priorTurns, matchedGlossary, compressReqs)
		if err != nil {
			return nil, err
		}
	}
	out := make(map[string]NodeTranslationResult, len(results))
	var candidates []CompressionCandidate
	for _, res := range results {
		req := focus[res.ID]
		if (res.IsText == nil || *res.IsText) && strings.TrimSpace(res.TargetText) != "" && trailingDotCount(res.TargetText) >= observedPauses[res.ID] && utf8.RuneCountInString(res.TargetText) < utf8.RuneCountInString(req.DraftTranslation) {
			out[res.ID] = res
			candidates = append(candidates, CompressionCandidate{res.ID, req.SourceText, req.DraftTranslation, res.TargetText})
		}
	}
	limit := c.cfg.LLMBatchSize
	if limit <= 0 {
		limit = max(1, len(candidates))
	}
	for len(candidates) > 0 {
		batch := candidates[:min(limit, len(candidates))]
		approved, err := reviewer.ReviewCompression(ctx, targetLang, batch)
		if errors.Is(err, errTranslationBatchLimit) && len(batch) > 1 {
			limit = len(batch) / 2
			continue
		}
		if err != nil {
			return nil, fmt.Errorf("review typesetting compression: %w", err)
		}
		for _, candidate := range batch {
			if !approved[candidate.ID] {
				delete(out, candidate.ID)
			}
		}
		candidates = candidates[len(batch):]
	}
	return out, nil
}

func loadPrecedingDialogue(ctx context.Context, st *store.Store, workID int64, chapterTitle string, pageIndex int, nodes []dom.TextNode) ([]store.DialogueTurn, error) {
	recent, err := st.GetRecentChapterDialogue(ctx, workID, chapterTitle, pageIndex, 16)
	if err != nil {
		return nil, err
	}
	speakers, terms := extractEpisodicQueryInputs(nodes)
	episodic, err := st.RecallEpisodicDialogue(ctx, workID, chapterTitle, pageIndex, speakers, terms, 6)
	if err != nil || len(episodic) == 0 {
		return recent, nil
	}
	return mergePriorTurnsWithEpisodic(recent, episodic), nil
}

func extractEpisodicQueryInputs(nodes []dom.TextNode) (speakerIDs []string, queryTerms []string) {
	seenSpk := make(map[string]bool)
	seenTerm := make(map[string]bool)
	addTerm := func(s string) {
		s = strings.ToLower(strings.TrimSpace(s))
		if s == "" || len(queryTerms) >= 24 || utf8.RuneCountInString(s) < 2 || seenTerm[s] {
			return
		}
		seenTerm[s] = true
		queryTerms = append(queryTerms, s)
	}
	var words []string
	frequency := make(map[string]int)
	addWords := func(source string) {
		seen := make(map[string]bool)
		for _, word := range strings.FieldsFunc(source, func(r rune) bool {
			return !unicode.IsLetter(r) || unicode.In(r, unicode.Hiragana)
		}) {
			if utf8.RuneCountInString(word) >= 2 {
				word = strings.ToLower(word)
				words = append(words, word)
				if !seen[word] {
					frequency[word]++
					seen[word] = true
				}
			}
		}
	}
	for _, n := range nodes {
		if n.SpeakerClusterID != "" && !seenSpk[n.SpeakerClusterID] {
			seenSpk[n.SpeakerClusterID] = true
			speakerIDs = append(speakerIDs, n.SpeakerClusterID)
		}
		for _, rp := range n.RubyPairs {
			addTerm(rp.Base)
		}
		if strings.TrimSpace(n.SourceText) != "" {
			addWords(n.SourceText)
		} else if n.RecognitionPending {
			for _, reading := range n.SourceReadings {
				if !reading.Truncated && (reading.Confidence == nil || *reading.Confidence >= .75) {
					addWords(reading.Text)
				}
			}
		}
	}
	// Prefer long repeated terms when a dense page exceeds the query budget.
	sort.SliceStable(words, func(i, j int) bool {
		a, b := words[i], words[j]
		scoreA := float64(utf8.RuneCountInString(a)) * (1 + math.Log(float64(frequency[a])))
		scoreB := float64(utf8.RuneCountInString(b)) * (1 + math.Log(float64(frequency[b])))
		return scoreA > scoreB
	})
	for _, word := range words {
		addTerm(word)
	}
	return speakerIDs, queryTerms
}

func mergePriorTurnsWithEpisodic(recent []store.DialogueTurn, episodic []store.DialogueTurn) []store.DialogueTurn {
	seen := make(map[string]bool, len(recent)+len(episodic))
	keyOf := func(t store.DialogueTurn) string {
		return fmt.Sprintf("%d\x00%s\x00%s\x00%s", t.PageIndex, t.Speaker, t.SourceText, t.TargetText)
	}
	for _, t := range recent {
		seen[keyOf(t)] = true
	}
	merged := make([]store.DialogueTurn, 0, len(recent)+len(episodic))
	for _, t := range episodic {
		k := keyOf(t)
		if !seen[k] {
			seen[k] = true
			merged = append(merged, t)
		}
	}
	merged = append(merged, recent...)
	return merged
}

func buildRelationMap(relations []store.CharacterRelation) map[[2]int64]store.CharacterRelation {
	relMap := make(map[[2]int64]store.CharacterRelation, len(relations))
	for _, r := range relations {
		relMap[[2]int64{r.FromCharID, r.ToCharID}] = r
	}
	return relMap
}

func filterGlossaryForPage(allGlossary []store.GlossaryTerm, nodes []dom.TextNode) []store.GlossaryTerm {
	var pageCorpus strings.Builder
	pendingRecognition := false
	for _, n := range nodes {
		pendingRecognition = pendingRecognition || n.RecognitionPending
		pageCorpus.WriteString(n.SourceText)
		pageCorpus.WriteByte('\n')
		for _, rp := range n.RubyPairs {
			pageCorpus.WriteString(rp.Base)
			pageCorpus.WriteString(rp.Ruby)
		}
	}
	corpusLower := strings.ToLower(pageCorpus.String())
	var matched []store.GlossaryTerm
	for _, g := range allGlossary {
		if g.SourceTerm != "" && (pendingRecognition || strings.Contains(corpusLower, strings.ToLower(g.SourceTerm))) {
			matched = append(matched, g)
		}
	}
	return matched
}

func buildNodeTranslationRequests(
	nodes []dom.TextNode,
	charByClusterKey map[string]store.Character,
	relMap map[[2]int64]store.CharacterRelation,
	lockSource bool,
	includeDraft bool,
) []NodeTranslationRequest {
	var requests []NodeTranslationRequest
	for i, n := range nodes {
		if strings.TrimSpace(n.SourceText) == "" && !n.RecognitionPending {
			continue
		}
		req := NodeTranslationRequest{
			ID:                      n.ID,
			ReadingOrder:            n.ReadingOrder,
			PanelIndex:              n.PanelIndex,
			Track:                   n.Track,
			BubbleSemantics:         n.BubbleKind,
			SourceText:              n.SourceText,
			SourceTextLocked:        lockSource,
			SourceLines:             n.SourceLines,
			SourceQuadrilaterals:    n.SourceQuadrilaterals,
			SourceReadings:          n.SourceReadings,
			CaptionGroup:            n.CaptionGroup,
			ProtectedCaptionOrdinal: n.ProtectedCaptionOrdinal,
			CaptionOrdinal:          n.CaptionOrdinal,
			SourceTrailingMarkCount: n.SourceTrailingMarkCount,
			SourceExclamationCount:  n.SourceExclamationCount,
			BBox:                    n.BBox,
			RubyPairs:               n.RubyPairs,
			Phonology:               ExtractPhonologicalFeatures(n.SourceText),
			CharBudgetMin:           n.CharBudgetMin,
			CharBudgetMax:           n.CharBudgetMax,
		}
		if len(n.SourceReviewLines) > 0 && len(n.SourceReviewLines) == len(n.SourceLines) && len(n.BBox) == 4 {
			req.SourceLines = n.SourceReviewLines
			req.BBox = append([]int(nil), n.BBox...)
			req.SourceQuadrilaterals = make([][][]float64, len(n.SourceReviewLines))
			right, bottom := n.BBox[0]+n.BBox[2], n.BBox[1]+n.BBox[3]
			for j, line := range n.SourceReviewLines {
				if len(line) != 4 {
					continue
				}
				x0, y0, x1, y1 := line[0], line[1], line[0]+line[2], line[1]+line[3]
				req.BBox[0], req.BBox[1] = min(req.BBox[0], x0), min(req.BBox[1], y0)
				right, bottom = max(right, x1), max(bottom, y1)
				if j < len(n.SourceQuadrilaterals) && slices.Equal(line, n.SourceLines[j]) {
					req.SourceQuadrilaterals[j] = n.SourceQuadrilaterals[j]
				} else {
					req.SourceQuadrilaterals[j] = [][]float64{{float64(x0), float64(y1)}, {float64(x0), float64(y0)}, {float64(x1), float64(y0)}, {float64(x1), float64(y1)}}
				}
			}
			req.BBox[2], req.BBox[3] = right-req.BBox[0], bottom-req.BBox[1]
			req.ReviewOutlinedContinuation = true
			if n.SourceExclamationCount == 0 {
				for _, other := range nodes {
					if other.SourceExclamationCount == 0 || len(other.BBox) != 4 {
						continue
					}
					center := other.BBox[0] + other.BBox[2]/2
					for _, line := range req.SourceLines {
						if len(line) != 4 || line[3] <= 2*line[2] {
							continue
						}
						x, w := line[0], line[2]
						gap := other.BBox[1] - (line[1] + line[3])
						if center >= x && center < x+w && gap >= 0 && gap <= w {
							req.NeighborExclamationCount = other.SourceExclamationCount
							break
						}
					}
				}
			}
		}
		if includeDraft && strings.TrimSpace(n.TargetText) != "" {
			req.DraftTranslation = n.TargetText
		}
		if spk, ok := charByClusterKey[n.SpeakerClusterID]; ok {
			req.Speaker = spk.NameTarget
			req.FirstPersonRule = spk.FirstPerson
			req.SpeechStyleRule = spk.SpeechStyle
			var addrChar *store.Character
			for delta := 1; delta <= 2 && addrChar == nil; delta++ {
				if i-delta >= 0 {
					prevKey := nodes[i-delta].SpeakerClusterID
					if prevKey != "" && prevKey != n.SpeakerClusterID {
						if ac, ok2 := charByClusterKey[prevKey]; ok2 {
							addrChar = &ac
							break
						}
					}
				}
				if i+delta < len(nodes) {
					nextKey := nodes[i+delta].SpeakerClusterID
					if nextKey != "" && nextKey != n.SpeakerClusterID {
						if ac, ok2 := charByClusterKey[nextKey]; ok2 {
							addrChar = &ac
							break
						}
					}
				}
			}
			if addrChar != nil {
				req.Addressee = addrChar.NameTarget
				if rel, rOk := relMap[[2]int64{spk.ID, addrChar.ID}]; rOk {
					req.RelationHonorific = strings.TrimSpace(rel.HonorificTarget + " " + rel.RegisterNote)
				}
			}
		}
		requests = append(requests, req)
	}
	return requests
}

// translateComplete repairs actual missing/empty outputs with a focused model
// request. Unknown and duplicate IDs are protocol errors, never fabricated text.
func (c *Compiler) translateComplete(ctx context.Context, lang string, turns []store.DialogueTurn, glossary []store.GlossaryTerm, requests []NodeTranslationRequest) ([]NodeTranslationResult, error) {
	exchanges, hasExchanges := ctx.Value(dialogueExchangesKey{}).([][]dialogueTurn)
	if !hasExchanges {
		page, _ := ctx.Value(pageDraftKey{}).([]NodeTranslationRequest)
		if len(page) == 0 {
			page = requests
		}
		exchanges = dialogueExchanges(page, false)
		ctx = context.WithValue(ctx, dialogueExchangesKey{}, exchanges)
	}
	if limit := c.cfg.LLMBatchSize; limit > 0 && len(requests) > limit {
		// Keep a complete exchange in the same model call whenever its span
		// fits the configured limit. Longer scenes retain their full context.
		positions := make(map[string]int, len(requests))
		for i, req := range requests {
			positions[req.ID] = i
		}
		spans := make(map[int]int)
		for _, exchange := range exchanges {
			first, last := len(requests), -1
			for _, turn := range exchange {
				if i, ok := positions[turn.ID]; ok {
					first, last = min(first, i), max(last, i)
				}
			}
			if first < last && last-first+1 <= limit {
				spans[first] = last
			}
		}
		var completed []NodeTranslationResult
		for start := 0; start < len(requests); {
			end := min(start+limit, len(requests))
			for i := start + 1; i < end; i++ {
				if last, ok := spans[i]; ok && last >= end {
					end = i
					break
				}
			}
			batch, err := c.translateComplete(ctx, lang, turns, glossary, requests[start:end])
			if err != nil {
				return nil, err
			}
			completed = append(completed, batch...)
			start = end
		}
		return completed, nil
	}
	accepted := make(map[string]NodeTranslationResult, len(requests))
	checkpoint, _ := ctx.Value(translationCheckpointKey{}).(*translationCheckpoint)
	resultKeys := make(map[string]string, len(requests))
	if checkpoint != nil {
		draft, _ := ctx.Value(pageDraftKey{}).([]NodeTranslationRequest)
		dialogueOnly, _ := ctx.Value(localizeDialogueKey{}).(bool)
		for _, req := range requests {
			payload, err := json.Marshal(struct {
				Request   NodeTranslationRequest
				PageDraft []NodeTranslationRequest
				Dialogue  bool
				Exchanges [][]dialogueTurn
			}{req, draft, dialogueOnly, exchanges})
			if err != nil {
				return nil, err
			}
			key := fmt.Sprintf("%x", sha256.Sum256(payload))
			resultKeys[req.ID] = key
			if data := checkpoint.progress.Results[key]; len(data) > 0 {
				var saved NodeTranslationResult
				if err := json.Unmarshal(data, &saved); err != nil {
					return nil, err
				}
				accepted[saved.ID] = saved
			}
		}
		if len(accepted) > 0 {
			log.Printf("[narrative] resumed %d/%d validated node results", len(accepted), len(requests))
		}
	}
	var pending []NodeTranslationRequest
	for _, req := range requests {
		if _, ok := accepted[req.ID]; !ok {
			pending = append(pending, req)
		}
	}
	repairAttempts := make(map[string]int)
	lockedQuantityRewrite := make(map[string]bool)
	batchLimit := len(pending)
	for len(pending) > 0 {
		batch := pending[:min(batchLimit, len(pending))]
		requestCtx := ctx
		quantityRewrite := lockedQuantityRewrite[batch[0].ID]
		if quantityRewrite {
			batch = batch[:1]
			requestCtx = context.WithValue(ctx, pageImageKey{}, []byte(nil))
			requestCtx = context.WithValue(requestCtx, pageDraftKey{}, []NodeTranslationRequest(nil))
			requestCtx = context.WithValue(requestCtx, lockedQuantityRewriteKey{}, true)
		} else {
			for i, req := range batch[1:] {
				if lockedQuantityRewrite[req.ID] {
					batch = batch[:i+1]
					break
				}
			}
		}
		started := time.Now()
		log.Printf("[narrative] requesting %d nodes", len(batch))
		results, err := c.backend.TranslateNodes(requestCtx, lang, turns, glossary, batch)
		if err != nil {
			if len(batch) < 2 || ctx.Err() != nil || !errors.Is(err, errTranslationBatchLimit) {
				return nil, err
			}
			batchLimit = max(1, len(batch)/2)
			log.Printf("[narrative] upstream limited a %d-node request; retrying with at most %d nodes", len(batch), batchLimit)
			continue
		}
		log.Printf("[narrative] received %d node results in %s", len(results), time.Since(started).Round(time.Millisecond))
		expected := make(map[string]NodeTranslationRequest, len(batch))
		for _, req := range batch {
			expected[req.ID] = req
		}
		seen := make(map[string]bool, len(results))
		repairs := make(map[string]NodeTranslationRequest)
		for _, result := range results {
			req, known := expected[result.ID]
			if !known {
				return nil, fmt.Errorf("translation returned unknown node %q", result.ID)
			}
			if seen[result.ID] {
				return nil, fmt.Errorf("translation returned duplicate node %q", result.ID)
			}
			seen[result.ID] = true
			rejected := result.IsText != nil && !*result.IsText
			if quantityRewrite && rejected {
				return nil, fmt.Errorf("translation fidelity repair failed for %s: quantity rewrite rejected a visually confirmed source", result.ID)
			}
			if req.SourceTextLocked || req.SourceExclamationCount > 0 || (!rejected && strings.TrimSpace(result.TargetText) != "") {
				if !rejected {
					result = removeProtectedCaptionOrdinal(req, result)
				}
				issue := translationFidelityIssueForLang(req, result, c.cfg.LLMVision, lang)
				if issue == "" && !rejected {
					issue = nameIssue(req, result.TargetText)
				}
				if localizing, _ := ctx.Value(localizeDialogueKey{}).(bool); localizing && isChineseTargetLang(lang) &&
					result.TargetText == req.SourceText && strings.ContainsFunc(req.SourceText, func(r rune) bool { return unicode.In(r, unicode.Hiragana, unicode.Katakana) }) {
					issue = "The returned speech is a copy of the Japanese source. Translate this spoken turn into Chinese, preserving its relationship to the preceding turn."
				}
				if issue != "" {
					attempts := repairAttempts[result.ID]
					confirmedVisualReading := c.cfg.LLMVision && !req.SourceTextLocked &&
						strings.TrimSpace(result.SourceText) != "" && result.SourceText == req.SourceText
					if attempts >= 2 || (attempts == 1 && !confirmedVisualReading) {
						return nil, fmt.Errorf("translation fidelity repair failed for %s: %s", result.ID, issue)
					}
					repairAttempts[result.ID] = attempts + 1
					req.DraftTranslation, req.Correction = result.TargetText, issue
					if attempts == 1 {
						req.DraftTranslation = ""
						if strings.HasPrefix(issue, "written digit runs") {
							// The visual reading agrees with the previous attempt. Constrain the
							// last rewrite to that transcription and omit the competing draft.
							req.SourceTextLocked = true
							lockedQuantityRewrite[result.ID] = true
							req.Correction = fmt.Sprintf("Write a fresh complete translation of the locked source. The complete list of required literal digit runs is %q. Check those runs against the concatenation of target_segments before answering. Translate each quantity with its original unit or referent and its exact digits, including quantities that ordinary speech can imply with no numeral. A source form equivalent to 'per N days' must retain the printed number N in the target. Do not use an ideograph in place of a printed digit.", writtenDigits.FindAllString(req.SourceText, -1))
						} else {
							req.Correction += " The earlier rewrite still failed. Translate the complete source afresh. Preserve each source detail identified above."
						}
					}
					if result.SourceText != "" && c.cfg.LLMVision && !req.SourceTextLocked {
						req.SourceText = result.SourceText
						req.Phonology = ExtractPhonologicalFeatures(req.SourceText)
					}
					repairs[result.ID] = req
					continue
				}
			}
			if (rejected && c.cfg.LLMVision) || (!rejected && strings.TrimSpace(result.TargetText) != "" && (strings.TrimSpace(req.SourceText) != "" || strings.TrimSpace(result.SourceText) != "")) {
				if rejected && strings.TrimSpace(result.Reason) == "" {
					result.Reason = "non_dialogue_preserved"
				}
				if !rejected && isChineseTargetLang(lang) {
					result.TargetText, result.TargetSegments = normalizeChineseEllipses(result.TargetText, result.TargetSegments)
				}
				accepted[result.ID] = result
			}
		}
		var missing []NodeTranslationRequest
		for _, req := range batch {
			if _, ok := accepted[req.ID]; !ok {
				if repair, ok := repairs[req.ID]; ok {
					req = repair
				}
				missing = append(missing, req)
			}
		}
		if len(missing) == len(batch) && len(repairs) == 0 {
			return nil, fmt.Errorf("translation made no progress: %d nodes have no nonempty translation", len(missing))
		}
		if checkpoint != nil {
			for _, req := range batch {
				if res, ok := accepted[req.ID]; ok {
					data, err := json.Marshal(res)
					if err != nil {
						return nil, err
					}
					checkpoint.progress.Results[resultKeys[req.ID]] = data
				}
			}
			if err := checkpoint.save(); err != nil {
				return nil, fmt.Errorf("save translation progress: %w", err)
			}
		}
		pending = append(missing, pending[len(batch):]...)
	}
	out := make([]NodeTranslationResult, 0, len(requests))
	for _, req := range requests {
		out = append(out, accepted[req.ID])
	}
	return out, nil
}

func containsString(items []string, target string) bool {
	for _, it := range items {
		if it == target {
			return true
		}
	}
	return false
}

func sourceReadingsEmptyOrConflicting(readings []dom.SourceReading) bool {
	if len(readings) == 0 {
		return true
	}
	byLine := make(map[int]string)
	hasNonEmpty := false
	for _, r := range readings {
		txt := strings.TrimSpace(r.Text)
		if txt != "" {
			hasNonEmpty = true
		}
		if prev, seen := byLine[r.LineIndex]; seen {
			if prev != txt {
				return true
			}
		} else {
			byLine[r.LineIndex] = txt
		}
	}
	return !hasNonEmpty
}

var targetBracketPairs = [][2]rune{
	{'（', '）'},
	{'(', ')'},
	{'「', '」'},
	{'『', '』'},
	{'【', '】'},
	{'《', '》'},
	{'[', ']'},
}

// pageTargetUnbalancedNodes checks bracket balance across non-rejected nodes in
// reading order so valid cross-node split pairs (e.g. "（..." in node k and
// "...）" in node k+1) are not flagged as unbalanced.
func pageTargetUnbalancedNodes(requests []NodeTranslationRequest, resByID map[string]NodeTranslationResult) map[int]bool {
	order := make([]int, len(requests))
	for i := range order {
		order[i] = i
	}
	sort.SliceStable(order, func(a, b int) bool {
		return requests[order[a]].ReadingOrder < requests[order[b]].ReadingOrder
	})
	type openEntry struct {
		reqIdx  int
		pairIdx int
	}
	var stack []openEntry
	unbalanced := make(map[int]bool)
	for _, idx := range order {
		res, ok := resByID[requests[idx].ID]
		if !ok || (res.IsText != nil && !*res.IsText) {
			continue
		}
		for _, r := range res.TargetText {
			for pIdx, p := range targetBracketPairs {
				if r == p[0] {
					stack = append(stack, openEntry{reqIdx: idx, pairIdx: pIdx})
					break
				}
				if r == p[1] {
					matched := -1
					for k := len(stack) - 1; k >= 0; k-- {
						if stack[k].pairIdx == pIdx {
							matched = k
							break
						}
					}
					if matched < 0 {
						unbalanced[idx] = true
					} else {
						stack = append(stack[:matched], stack[matched+1:]...)
					}
					break
				}
			}
		}
	}
	for _, rem := range stack {
		unbalanced[rem.reqIdx] = true
	}
	return unbalanced
}

func buildPostPassPageDraft(
	requests []NodeTranslationRequest,
	resByID map[string]NodeTranslationResult,
) []NodeTranslationRequest {
	// Build complete post-pass page draft enriched with first-pass SourceText/TargetText
	// so cross-node discourse continuity works even when initial SourceText was empty.
	postPass := make([]NodeTranslationRequest, len(requests))
	copy(postPass, requests)
	for i := range postPass {
		res, ok := resByID[postPass[i].ID]
		if !ok {
			continue
		}
		if res.IsText == nil || *res.IsText {
			if strings.TrimSpace(res.SourceText) != "" && !postPass[i].SourceTextLocked {
				postPass[i].SourceText = strings.TrimSpace(res.SourceText)
				postPass[i].Phonology = ExtractPhonologicalFeatures(postPass[i].SourceText)
			}
		} else {
			postPass[i].SourceText = ""
		}
		postPass[i].DraftTranslation = res.TargetText
		postPass[i].CaptionOrdinal = res.CaptionOrdinal
		postPass[i].DraftIsText = res.IsText
		postPass[i].DraftReason = res.Reason
	}
	annotateDiscourseTopology(postPass)
	return postPass
}

type replyContext struct {
	Before string `json:"before"`
	After  string `json:"after"`
	Scene  []int  `json:"scene_bbox"`
}

// A short response between two longer turns can reverse the meaning of an
// exchange even when every glyph is correct. Keep all three turns in one panel.
func shortRepliesInContext(pageDraft []NodeTranslationRequest) []NodeTranslationRequest {
	var dialogue, replies []NodeTranslationRequest
	for _, node := range pageDraft {
		switch node.BubbleSemantics {
		case "speech_oval", "shout_spiky", "thought_cloud", "narration_box":
			if node.Track == "primary" && node.PanelIndex != nil && node.SourceText != "" && node.DraftTranslation != "" {
				dialogue = append(dialogue, node)
			}
		}
	}
	for i := 1; i+1 < len(dialogue); i++ {
		before, reply, after := dialogue[i-1], dialogue[i], dialogue[i+1]
		if *before.PanelIndex != *reply.PanelIndex || *after.PanelIndex != *reply.PanelIndex ||
			reply.BubbleSemantics != "speech_oval" || len(reply.SourceLines) != 1 || len(reply.RubyPairs) > 0 {
			continue
		}
		size := utf8.RuneCountInString(sourceGlyphs(reply.SourceText))
		if size == 0 || size*2 > utf8.RuneCountInString(sourceGlyphs(before.SourceText)) || size*2 > utf8.RuneCountInString(sourceGlyphs(after.SourceText)) {
			continue
		}
		var scene image.Rectangle
		for _, box := range [][]int{before.BBox, reply.BBox, after.BBox} {
			if len(box) == 4 && box[2] > 0 && box[3] > 0 {
				scene = scene.Union(image.Rect(box[0], box[1], box[0]+box[2], box[1]+box[3]))
			}
		}
		if scene.Empty() {
			continue
		}
		reply.ReplyContext = &replyContext{Before: before.SourceText, After: after.SourceText,
			Scene: []int{scene.Min.X, scene.Min.Y, scene.Dx(), scene.Dy()}}
		reply.SourceTextLocked = true
		reply.DraftTranslation, reply.DraftIsText, reply.DraftReason = "", nil, ""
		replies = append(replies, reply)
	}
	return replies
}

func linkedCaptionRequests(pageDraft []NodeTranslationRequest) []NodeTranslationRequest {
	links := captionContinuations(pageDraft)
	var requests []NodeTranslationRequest
	for _, caption := range pageDraft {
		if boundary := links[caption.ID]; boundary != "" {
			caption.SourceTextLocked = true
			caption.DraftTranslation = ""
			caption.Correction = "LINKED CAPTION REVIEW: Follow the numbered narration through the panels, skipping interleaved dialogue. " + boundary + " Resolve the meaning of the whole source sentence before translating. Give the continuation its grammatical role in that sentence, even if preceding words and their translation belong to another box. Distribute the clauses in order, retaining their intended subject, action, modifiers, and semantic polarity. Keep each caption's owned digits and detached credit in its own box. Use concise wording when it preserves the entire sentence."
			requests = append(requests, caption)
		}
	}
	return requests
}

func collectSuspiciousMicroVerifyRequests(
	domNodes []dom.TextNode,
	requests []NodeTranslationRequest,
	resByID map[string]NodeTranslationResult,
) ([]NodeTranslationRequest, []NodeTranslationRequest) {
	domByID := make(map[string]dom.TextNode, len(domNodes))
	for _, n := range domNodes {
		domByID[n.ID] = n
	}
	postPass := buildPostPassPageDraft(requests, resByID)
	unbalancedTarget := pageTargetUnbalancedNodes(postPass, resByID)
	hasStackedCaption := false
	for _, req := range postPass {
		hasStackedCaption = hasStackedCaption || isHorizontalStackedCaption(req)
	}

	var out []NodeTranslationRequest
	for i, req := range postPass {
		res, ok := resByID[req.ID]
		domNode := domByID[req.ID]
		isSparse := containsString(domNode.Uncertainty.Reasons, "sparse_text_evidence")
		if !ok || (!isSparse && res.IsText != nil && !*res.IsText) {
			continue
		}
		isFalsePositiveRisk := isSparse
		if req.BubbleSemantics == "floating_sfx" {
			if containsString(domNode.Uncertainty.Reasons, "low_confidence_candidate") {
				isFalsePositiveRisk = true
			} else if utf8.RuneCountInString(strings.TrimSpace(res.TargetText)) <= 2 &&
				len(req.BBox) == 4 && min(req.BBox[2], req.BBox[3]) <= 64 &&
				sourceReadingsEmptyOrConflicting(req.SourceReadings) {
				isFalsePositiveRisk = true
			}
		}
		isUnbalanced := unbalancedTarget[i]
		stackedCaption := isHorizontalStackedCaption(req)
		isCompactCaption := res.TargetText != "" && stackedCaption &&
			utf8.RuneCountInString(sourceGlyphs(res.TargetText))*len(req.SourceLines) <= utf8.RuneCountInString(sourceGlyphs(req.SourceText))
		checkRoleFromScene := hasStackedCaption && !stackedCaption && req.Track == "primary" &&
			req.BubbleSemantics == "narration_box" && len(req.SourceLines) > 1 && strings.TrimSpace(req.SourceText) != ""
		glyphs := []rune(sourceGlyphs(req.SourceText))
		shortNarration := req.Track == "primary" && req.BubbleSemantics == "narration_box" &&
			len(glyphs) > 0 && len(glyphs) <= 2 && unicode.In(glyphs[0], unicode.Hiragana) &&
			sourceReadingsEmptyOrConflicting(req.SourceReadings)
		if !isFalsePositiveRisk && !isUnbalanced && !isCompactCaption && !checkRoleFromScene && !shortNarration && !req.ReviewOutlinedContinuation {
			continue
		}
		micro := req
		var reasons []string
		if isFalsePositiveRisk {
			reasons = append(reasons, "MICRO-VERIFY FALSE-POSITIVE RISK: Inspect the padded crop (red 1px exterior frame marks exact candidate box) and scene overview. Is this genuine readable writing/SFX or a non-text artwork artifact (button, clothing fold/collar, hair highlight, panel/frame line)? If non-text artifact, return is_text:false with a visual reason and target_segments:[]. If genuine writing, verify exact source_text and accurate translation.")
		}
		if isUnbalanced {
			reasons = append(reasons, "MICRO-VERIFY UNBALANCED PUNCTUATION: target_text contains unmatched brackets/parentheses. Inspect the crop and fix missing characters or unmatched brackets/parentheses.")
		}
		if isCompactCaption {
			reasons = append(reasons, "MICRO-VERIFY STACKED CAPTION: Read each horizontal source row inside this card. Any name, occupation, rank, descriptor or other separately printed information belongs to this card even if nearby dialogue implies it. Keep every independently printed detail and retain the row separation for separate labels. Keep a compact draft if it already conveys all rows.")
		}
		if checkRoleFromScene {
			reasons = append(reasons, "MICRO-VERIFY SCENE ROLE: Read the source wording first, then match the speaker, the printed name or occupation card, and the goal in the following panels. Keep the source term's usual positive, neutral or hostile stance. If the following dialogue reveals a hostile purpose or infiltration, verify that a neutral translation such as envoy or representative did not drop the original hostility. Keep the draft if its role and register are accurate. Do not add a motive or profession absent from this node.")
		}
		if shortNarration {
			reasons = append(reasons, "MICRO-VERIFY SHORT NARRATION: Read the glyph and any separate stroke or punctuation printed inside the box. Compare the adjacent narration before choosing its function. A brief connective can bridge the sentence or scene onto the next panel or page. If the source is a connective, translate its narrative function and preserve the printed pause. Use a sound effect only when the source actually denotes a sound.")
		}
		if req.ReviewOutlinedContinuation {
			reasons = append(reasons, "MICRO-VERIFY OUTLINED CONTINUATION: Inspect the entire extended vertical line in its native image. Read dark marks with a light outline along the column after its last word, including thin continuation strokes, rows of dots, and repeated punctuation. Include each observed mark once if several boxes overlap it. A separately indexed neighbor owns its own printed punctuation even if visible in the padded crop. Preserve the resulting pause, elongation, or emphasis in the translation.")
		}
		micro.Correction = strings.Join(reasons, " ")
		out = append(out, micro)
	}
	return out, postPass
}

func isHorizontalStackedCaption(req NodeTranslationRequest) bool {
	if req.BubbleSemantics != "narration_box" || len(req.SourceLines) < 2 || !strings.Contains(req.SourceText, "\n") {
		return false
	}
	for _, line := range req.SourceLines {
		if len(line) != 4 || line[2] <= line[3] {
			return false
		}
	}
	return true
}

func alignTargetRubies(targetText string, rubies []RubyTranslation) []dom.RubyPair {
	if len(rubies) == 0 || targetText == "" {
		return nil
	}
	totalRunes := utf8.RuneCountInString(targetText)
	used := make([]bool, totalRunes)
	var out []dom.RubyPair
	for _, r := range rubies {
		if r.TargetBase == "" || r.TargetRuby == "" {
			continue
		}
		baseRunes := utf8.RuneCountInString(r.TargetBase)
		searchFrom := 0
		for searchFrom < len(targetText) {
			relIdx := strings.Index(targetText[searchFrom:], r.TargetBase)
			if relIdx < 0 {
				break
			}
			absByte := searchFrom + relIdx
			cStart := utf8.RuneCountInString(targetText[:absByte])
			cEnd := cStart + baseRunes
			overlap := false
			for pos := cStart; pos < cEnd && pos < totalRunes; pos++ {
				if used[pos] {
					overlap = true
					break
				}
			}
			if !overlap {
				for pos := cStart; pos < cEnd && pos < totalRunes; pos++ {
					used[pos] = true
				}
				out = append(out, dom.RubyPair{
					Base:      r.TargetBase,
					Ruby:      r.TargetRuby,
					CharStart: cStart,
					CharEnd:   cEnd,
				})
				break
			}
			_, runeSize := utf8.DecodeRuneInString(targetText[absByte:])
			if runeSize <= 0 {
				break
			}
			searchFrom = absByte + runeSize
		}
	}
	return out
}

// AlignTargetRubies maps target-language ruby gloss annotations onto character spans in targetText.
func AlignTargetRubies(targetText string, rubies []RubyTranslation) []dom.RubyPair {
	return alignTargetRubies(targetText, rubies)
}

// OpenAICompatibleBackend requires Chat Completions with strict JSON Schema
// structured output. Unsupported endpoints return an explicit upstream error.
type OpenAICompatibleBackend struct {
	diagnosticsPath      string
	baseURL              string
	apiKey               string
	model                string
	reasoningEffort      string
	preserveArtText      bool
	reasoningUnsupported atomic.Bool
	httpClient           *http.Client
}

func NewOpenAICompatibleBackend(cfg config.Config) *OpenAICompatibleBackend {
	return &OpenAICompatibleBackend{
		diagnosticsPath: filepath.Join(cfg.DataDir, "diagnostics", "llm"),
		baseURL:         strings.TrimRight(strings.TrimSpace(cfg.LLMBaseURL), "/"),
		apiKey:          strings.TrimSpace(cfg.LLMAPIKey),
		model:           strings.TrimSpace(cfg.LLMModel),
		reasoningEffort: config.NormalizeReasoningEffort(cfg.LLMReasoningEffort),
		preserveArtText: cfg.PreserveArtText,
		httpClient: &http.Client{
			Timeout: cfg.LLMRequestTimeout,
		},
	}
}

func (b *OpenAICompatibleBackend) TranslateNodes(
	ctx context.Context,
	targetLang string,
	priorTurns []store.DialogueTurn,
	matchedGlossary []store.GlossaryTerm,
	nodes []NodeTranslationRequest,
) ([]NodeTranslationResult, error) {
	rawImg, hasVision := ctx.Value(pageImageKey{}).([]byte)
	hasVision = hasVision && len(rawImg) > 0
	dialogueOnly, _ := ctx.Value(localizeDialogueKey{}).(bool)
	quantityRewrite, _ := ctx.Value(lockedQuantityRewriteKey{}).(bool)
	if dialogueOnly && !quantityRewrite {
		return b.localizeExchange(ctx, targetLang, priorTurns, matchedGlossary, nodes)
	}

	hasLockedSource := false
	pageDraft, _ := ctx.Value(pageDraftKey{}).([]NodeTranslationRequest)
	hasDraftOrAudit := len(pageDraft) > 0
	hasRubyPairs := false
	hasCorrection := false
	hasDiscourseHint := false
	hasPhonology := false
	hasMeasuredTrailingMarks := false
	hasOutlinedContinuation := false
	hasPersonaRules := false
	for _, n := range nodes {
		if n.SourceTextLocked {
			hasLockedSource = true
		}
		if n.DraftTranslation != "" || n.DraftIsText != nil {
			hasDraftOrAudit = true
		}
		if len(n.RubyPairs) > 0 {
			hasRubyPairs = true
		}
		if n.Correction != "" {
			hasCorrection = true
		}
		if n.DiscourseHint != "" {
			hasDiscourseHint = true
		}
		if n.Phonology.ElongationCount > 0 || n.Phonology.GlottalStop || n.Phonology.Reduplicated || n.Phonology.RepeatedPulses > 0 {
			hasPhonology = true
		}
		hasMeasuredTrailingMarks = hasMeasuredTrailingMarks || n.SourceTrailingMarkCount >= 3
		hasOutlinedContinuation = hasOutlinedContinuation || n.ReviewOutlinedContinuation
		if n.Speaker != "" || n.Addressee != "" || n.FirstPersonRule != "" || n.SpeechStyleRule != "" || n.RelationHonorific != "" {
			hasPersonaRules = true
		}
	}

	var sb strings.Builder
	fmt.Fprintf(&sb, "You are Prism-T's Narrative Localization Compiler translating comic/manga nodes into %s.\n", targetLang)
	sb.WriteString("Strict Invariants:\n")
	if hasLockedSource {
		sb.WriteString("source_text_locked:true means this node already has a fixed transcription. Return source_text BYTE-FOR-BYTE unchanged, including newlines; do not re-read, normalize, expand punctuation, or replace its glyphs during translation, compression or audit. Translate the complete supplied source. Use the page to resolve referents and intent, never to rewrite a locked transcription. All later image/OCR correction instructions apply only to unlocked nodes. A transcription can still be a hallucination over illustration: independently inspect actual writing and reject such non-writing with a visual reason rather than inventing a translation.\n")
	}
	sb.WriteString("1. Distinguish `track`: 'primary' main narrative sequence vs 'aside' background margin commentary.\n")
	sb.WriteString("2. Match `bubble_semantics` ('shout_spiky'=explosive terse, 'thought_cloud'=inner monologue, 'narration_box'=literary caption, 'floating_sfx'=borderless text: determine dialogue/caption/sound effect from content and image, 'diegetic_surface'=in-world sign/label). Never turn borderless dialogue into a sound effect.\n")
	if slices.ContainsFunc(nodes, func(n NodeTranslationRequest) bool { return n.BubbleSemantics == "floating_sfx" }) {
		sb.WriteString("Read each freehand effect as a whole word, including elongated strokes. In reason identify the pictured movement, sensation, state or sound source. Localize a silent movement or sensation as a concise action or state in the target language. For an audible event use lettering fitting that event. Keep repeated lettering for the same event consistent across this panel, including in focused rewrites.\n")
	}
	if hasPersonaRules {
		sb.WriteString("3. Enforce `first_person_rule`, `speech_style_rule`, and `relation_honorific` (how Speaker addresses Addressee).\n")
	}
	sb.WriteString("4. Translate completely and naturally while aiming concisely within [char_budget_min, char_budget_max] (measured space capacity at original font size) whenever natural phrasing allows. Prefer crisp spoken/narrative dialogue rather than verbose padding. Never omit meaning, propositions, negation, or speaker tone merely to shrink characters; the typesetter adjusts font size when a complete translation exceeds char_budget_max.\n")
	if hasPhonology {
		sb.WriteString("5. Preserve `phonology` elongation/reduplication intensity proportionally on sound effects. `repeated_pulses` counts separate audible beats, excluding the punctuation. Preserve their rhythm in the target language.\n")
		sb.WriteString("When nearby lettering repeats the same source sound for the same action, keep its localized sound and punctuation consistent across the occurrences.\n")
	}
	if hasMeasuredTrailingMarks {
		sb.WriteString("For a repeated sound effect, source_trailing_mark_count is the exact count of separate trailing dots observed on the same artwork. In source_text one … denotes three dots, so do not double it for three observed dots. In target_segments use the target language's customary ellipsis. The dots do not count as audible beats.\n")
	}
	if hasRubyPairs {
		sb.WriteString("6. When `ruby_pairs` is present (Gikun Ruby dual-layer semantics), emit `rubies: [{\"target_base\": \"...\", \"target_ruby\": \"...\"}]` where `target_base` is an exact substring of `target_text`.\n")
	}
	sb.WriteString("7. Output strictly JSON with a translations object keyed by each supplied node ID. Each value must contain the same id as its key, is_text, source_text (exact transcription), target_segments (the complete translation in ordered linguistic units), reason and rubies. The application concatenates target_segments verbatim into the translation; do not output a separate target_text field.\n")
	sb.WriteString("8. Return EVERY supplied node exactly once with its original id. Actual text requires nonempty source_text and a nonempty target_segments array containing the complete translation. A region containing no writing requires is_text:false and a reason. Never omit a difficult node, merge IDs, or invent new IDs.\n")
	sb.WriteString("9. Preserve all meaning, negation, uncertainty, character intent, and emotional tone. A character budget is a layout preference, never permission to delete meaning. Prefer a faithful complete translation when no faithful compression fits.\n")
	if hasDraftOrAudit {
		sb.WriteString("10. If draft_translation is supplied, audit it against the actual image independently. For unlocked nodes verify each source glyph and line. Check every proposition, agent/patient/beneficiary direction, ally-vs-enemy stance, ownership, qualification, cross-node split-clause grammar, and character register against the draft and scene. Fix flipped roles, dangling split-clause fragments, literal source-kanji calques, stiff translationese, and wrong sentence-final punctuation. Return source_text and the full corrected translation as target_segments in the same JSON contract. Treat the draft as fallible evidence; do not approve it merely because it reads fluently.\n")
		if b.preserveArtText {
			sb.WriteString("11. Also audit draft_is_text:false decisions against the image. Dialogue, narration, sound effects, titles, and marginal notes must always be translated, while decorative body tattoos, skin stamps, clothing prints, and translucent status-stamp overlays integrated into character artwork should remain is_text:false with reason 'decorative_body_art'.\n")
		} else {
			sb.WriteString("11. Also audit draft_is_text:false decisions against the image. Any readable writing counts as text: dialogue, narration, sound effects, titles, marginal notes, package labels, signs and numbers. Never reject writing because it is not dialogue, is difficult to read, or was previously rejected. Return is_text:false only for a region with no actual writing and give a visual reason.\n")
		}
	}
	sb.WriteString("12. source_lines and source_quadrilaterals define this node's owned writing. bbox includes context and padding: do not copy adjacent titles, captions, or other nodes merely because their text is visible in the crop. Preserve line order and transcribe only the supplied node's own writing. If protected_caption_ordinal is true, the large decorative panel number beside the caption is already preserved in the art. Record that label separately in caption_ordinal (literal digits, or an empty string if unreadable) and omit it from source_text and target_segments. Keep digits printed inline in the caption's owned writing.\n")
	if hasOutlinedContinuation {
		sb.WriteString("review_outlined_continuation:true identifies an extended line where lettering and outlined punctuation continue down the same track. Inspect the end of the extended line at native resolution, transcribe the observed marks once even when crop boxes overlap, and carry the effect of the punctuation into the translation.\n")
		sb.WriteString("If source_exclamation_count is positive, these standalone outlined marks have that many distinct verified stems and detached dots. They are readable exclamation marks. Keep their exact number in source_text and target_segments. When the same punctuation convention applies, retain the printed punctuation verbatim so the original brushwork can stay in the artwork.\n")
		sb.WriteString("If neighbor_exclamation_count is positive, the group of that many exclamation marks immediately below this column is owned by a different indexed node. Do not include that group's marks in this node's source_text or translation. The original emphasis is handled by the other node.\n")
	}
	sb.WriteString("A stacked character-introduction caption may print the name and the character's role on different rows. Translate every row and preserve the break between independently printed labels. Nearby dialogue does not replace a printed role or descriptor.\n")
	sb.WriteString("Independent source_readings are local recognizer observations for zero-based source line_index, not translations or an answer key. Read their corresponding line images and resolve disagreements from the actual glyph shapes. Scores are recognizer-specific and cannot be compared across models. Do not silently adopt a fluent guess, normalize visible source characters into a more likely expression, add laughter or explanatory text absent from the writing, or copy a draft over contradictory image evidence. Empty readings do not mean the region is not text.\n")
	sb.WriteString("A null recognition confidence means the recognizer does not expose probabilities; it is neither zero confidence nor certainty. truncated:true means the recognizer reached its output limit without an end token: recover the rest from the source image, never treat that partial reading as the complete line. Check the exact number and order of kana in negation against the native line image; adding, omitting or duplicating one changes the meaning.\n")
	sb.WriteString("13. Preserve every written digit run verbatim, including chapter numbers and repeated numbers. Do not spell digits out, add or discard numbers. target_segments is the sole output text: include every space, meaningful newline and punctuation within these strings; the application inserts nothing between units. Segment into short, natural linguistic units for line breaking: keep a lexical word, proper name, compound noun or number intact; attach closing punctuation to the preceding unit. Do not split every Han character. For is_text:false return target_segments:[].")
	if hasCorrection {
		sb.WriteString(" If correction is supplied, repair that specific defect from the image/source and return the entire corrected result.")
	}
	sb.WriteByte('\n')
	sb.WriteString("14. Preserve anonymous masking-symbol runs verbatim, with the same number of marks and occurrences. They denote withheld identities; do not invent a name or replace them with a pronoun. Distinguish a name/honorific suffix from a second-person pronoun using the clause and page context. In the target language, resolve each speaker, addressee and third-person referent consistently; do not concatenate a retained honorific and an incompatible pronoun or move an address into the subject of a different clause.")
	sb.WriteString(" When a clause leaves the acting subject unstated, distinguish the person describing the action from the person performing it. Introduce a first-person subject only when the wording or scene establishes that the speaker acts. If the target language permits an unexpressed subject and the agent is uncertain, keep the clause subjectless.")
	if hasDiscourseHint || hasDraftOrAudit {
		sb.WriteString(" When `discourse_hint` indicates `mixed_outer_and_parenthetical_monologue`, keep the spoken outer clause and enclosed `（...）` parenthetical inner monologue distinct in voice while preserving parentheses. When `discourse_hint` marks cross-node unclosed/closing quotes or parentheses or `clause_continues_to_next`/`continues_clause_from_prev`, translate split clauses as one grammatically seamless target sentence across neighboring `reading_order` nodes—keeping explicit causal/prepositional linkage and avoiding dangling fragments or duplicated subjects.")
	}
	sb.WriteString("\n15. Semantic & Scene Grounding: Verify each clause's agent (who acts), patient/target (who is affected), and ally-vs-adversary stance from the page overview, character posture/equipment, and `preceding_chapter_context`. Carefully resolve source transitive, causative, passive, directional, and benefactive constructions so defensive/protective statements toward allies are never inverted into threats, and vice versa. Distinguish a diplomatic messenger from a hostile agent or infiltrator when the surrounding scene resolves an ambiguous role. Maintain consistent terminology, character names, pronouns, and relationship stance with `preceding_chapter_context`.")
	sb.WriteString("\n16. Idiomatic Localization & Register: Translate into natural, vivid target-language prose matching the speaker's persona and register (e.g., haughty archaic antagonist, solemn prayer, urgent battle command, casual banter) rather than stiff word-for-word calques. Translate split sentences across consecutive `reading_order` nodes so the joined result is grammatically complete. Match closing punctuation to actual illocutionary force (use question marks for genuine questions rather than periods).")
	replyReview := len(nodes) > 0 && nodes[0].ReplyContext != nil
	if replyReview {
		sb.Reset()
		fmt.Fprintf(&sb, "You are translating a conversation into %s. Each requested node is a brief reply. Read before, the reply, and after in sequence. Use the pictured action to decide what the speaker means by the reply: who is doing what, how the listener responds physically, and what their next line explains. In reason give one short clause identifying the observed action or context. Supply exactly ONE natural translation of the reply as one target_segments entry. Keep each neighbor's words with its own speaker. Return translations keyed by id, with the same id, is_text:true, unchanged source_text and rubies.\n", targetLang)
	}
	if isChineseTargetLang(targetLang) {
		sb.WriteString(" For Chinese targets (`zh*`), localize source-language kanji compounds, place-name morphemes, directional enumerations, and idioms into idiomatic Chinese rather than copying untranslated Japanese kanji verbatim, never leave untranslated Japanese kana (such as `っ`/`ッ`) inside Chinese text, avoid awkward Westernized/translationese syntax, and format all ellipses consistently as standard six-dot `……` rather than single `…` or triple `………`.")
	}
	if b.preserveArtText {
		sb.WriteString("\n17. Decorative Character/Body Artwork Preservation (`preserve_art_text` enabled): Do NOT translate decorative markings, tattoos, serial numbers, logos, clothing prints, armor engravings, or translucent glowing status-stamp overlays drawn directly onto a character's skin, body, outfit, or accessories (e.g., curved garment prints, jersey/unit serials, skin tattoos, T-shirt logos, semi-transparent decorative stamps) unless they are actual spoken dialogue, narration, or manga sound effects. For such decorative in-art markings, return `is_text: false`, `target_segments: []`, and `reason: \"decorative_body_art\"` so the original illustration pixels stay completely untouched.")
	}
	if hasDraftOrAudit {
		sb.WriteString(" On audit, independently check these referents, agent/patient roles, and natural phrasing against the source and image, including split clauses in neighboring nodes.")
	}
	sb.WriteByte('\n')
	if linkedReview, _ := ctx.Value(linkedCaptionReviewKey{}).(bool); linkedReview {
		sb.Reset()
		fmt.Fprintf(&sb, "Translate the specified linked captions into %s. Read their bodies as continuous prose in reading_order, setting aside decorative panel numbers and separate credits while resolving sentences. Treat the joined source in each correction as one sentence across the printed boundary. First locate the actual subject, predicate, object, and modifiers across the entire sentence. A phrase split between adjacent captions must retain its grammatical scope and attach to the same action as in the reconstructed source. A new box alone never starts a new event or a new time frame. For each output, fit the translation back into its corresponding printed caption so the resulting sequence reads in order and conveys each source clause once. Include the digits and credits that are part of source_text. Use preceding_chapter_context for recurring names.\n", targetLang)
		sb.WriteString("For a recurring person, place, or title, compare the matching source text with the bilingual examples in preceding_chapter_context and same_page_name_examples. Keep its established localized spelling across these captions. Use these examples for naming evidence while translating the current clauses from their own source.\n")
		sb.WriteString("Return JSON only, as a translations object keyed by each explicitly requested node id. Each value must contain id, is_text:true, source_text copied byte-for-byte, target_segments forming the complete translation when joined without inserted spaces, reason and rubies. When protected_caption_ordinal is true, return caption_ordinal separately using the supplied value or an empty string. Its original glyph is already preserved. Keep all inline digits in the owned source. The related captions below give the full scene order and do not expand the requested set.\n")
		pageJSON, err := json.Marshal(pageDraft)
		if err != nil {
			return nil, err
		}
		sb.Write(pageJSON)
		sb.WriteByte('\n')
	} else if len(pageDraft) > 0 {
		pageJSON, err := json.Marshal(pageDraft)
		if err != nil {
			return nil, err
		}
		sb.WriteString("\nComplete page draft (fallible, not an answer key):\n")
		sb.Write(pageJSON)
		sb.WriteString("\nUse all page occurrences to resolve proper names, address forms, ownership, and references consistently. A recurring name must not alternate between a personal name and a literal common noun. Read split sentences across neighboring nodes, preserve their negation and scope, and independently correct the draft from the image. Output only the requested batch IDs, not all context IDs.\n")
	}

	if len(matchedGlossary) > 0 {
		sb.WriteString("\nActive Work Glossary:\n")
		for _, g := range matchedGlossary {
			fmt.Fprintf(&sb, "- %s => %s", g.SourceTerm, g.TargetTerm)
			if g.RubyOverride != "" {
				fmt.Fprintf(&sb, " [ruby: %s]", g.RubyOverride)
			}
			if g.Notes != "" {
				fmt.Fprintf(&sb, " (%s)", g.Notes)
			}
			sb.WriteByte('\n')
		}
	}
	if rewrite, _ := ctx.Value(lockedQuantityRewriteKey{}).(bool); rewrite {
		sb.Reset()
		fmt.Fprintf(&sb, "Translate this one confirmed comic caption into %s. Follow correction exactly. Ignore char_budget for this rewrite. Express the original meaning and keep each printed number with its correct unit or referent. A printed number is visible text even if ordinary speech silently implies that number. Place each required literal digit run in its own target_segments entry, in the appropriate position among the surrounding translated words and punctuation. Do not replace the digits with words. The application joins all target_segments without inserting spaces.\n", targetLang)
		sb.WriteString("Return JSON only, as a translations object keyed by the given node id. The value must include id, is_text:true, source_text copied byte-for-byte, target_segments, reason and rubies. Check that every required digit run occurs the same number of times in the joined segments as in the source.\n")
		if len(matchedGlossary) > 0 {
			for _, term := range matchedGlossary {
				fmt.Fprintf(&sb, "Glossary: %s => %s\n", term.SourceTerm, term.TargetTerm)
			}
		}
	}

	wireNodes := nodes
	if hasVision {
		copied := make([]NodeTranslationRequest, len(nodes))
		copy(copied, nodes)
		for i := range copied {
			if !copied[i].SourceTextLocked && len(copied[i].SourceLines) > 0 {
				copied[i].SourceQuadrilaterals = nil
			}
		}
		wireNodes = copied
	}
	payloadMap := map[string]any{
		"nodes": wireNodes,
	}
	exchanges, _ := ctx.Value(dialogueExchangesKey{}).([][]dialogueTurn)
	requested := make(map[string]bool, len(nodes))
	for _, n := range nodes {
		requested[n.ID] = true
	}
	var related [][]dialogueTurn
	for _, exchange := range exchanges {
		if slices.ContainsFunc(exchange, func(turn dialogueTurn) bool { return requested[turn.ID] }) {
			related = append(related, exchange)
		}
	}
	if len(related) > 0 && !replyReview && !quantityRewrite {
		payloadMap["dialogue_exchanges"] = related
		sb.WriteString("\nCompose each dialogue_exchanges sequence as spoken turns in order, then assign its lines to the original bubble IDs. Resolve each predicate, its arguments and the scope of names and possessives across the exchange. When another speaker adds a parallel example, carry over the shared predicate in natural target speech if their reply would otherwise dangle. Distinguish this from one speaker continuing a sentence or deliberately trailing off. Keep the reaction, number and viewpoint with the speaker who expresses them. Read the resulting exchange aloud including during layout compression; use each bubble's space budget. Only return IDs in nodes.\n")
	}
	if len(priorTurns) > 0 {
		payloadMap["preceding_chapter_context"] = priorTurns
	}
	if examples, _ := ctx.Value(captionExamplesKey{}).([]store.DialogueTurn); len(examples) > 0 {
		payloadMap["same_page_name_examples"] = examples
	}
	userJSON, err := json.Marshal(payloadMap)
	if err != nil {
		return nil, err
	}

	var userContent any = string(userJSON)
	if hasVision && replyReview {
		source, err := decodePageImage(ctx, rawImg)
		if err != nil {
			return nil, err
		}
		content := []map[string]any{{"type": "text", "text": string(userJSON)}}
		for _, node := range nodes {
			rect, ok := scaleBBox(node.ReplyContext.Scene, 1, source.Bounds())
			if !ok {
				return nil, fmt.Errorf("invalid scene for reply %s", node.ID)
			}
			crop := image.NewRGBA(image.Rect(0, 0, rect.Dx(), rect.Dy()))
			draw.Draw(crop, crop.Bounds(), source, rect.Min, draw.Src)
			scene, err := buildSceneOverviewJPEG(crop, nil)
			if err != nil {
				return nil, err
			}
			content = append(content, map[string]any{"type": "text", "text": "Conversation for " + node.ID},
				map[string]any{"type": "image_url", "image_url": map[string]string{"url": "data:image/jpeg;base64," + base64.StdEncoding.EncodeToString(scene), "detail": "high"}})
		}
		userContent = content
	} else if hasVision {
		source, err := decodePageImage(ctx, rawImg)
		if err != nil {
			return nil, fmt.Errorf("decode page image: %w", err)
		}
		overviewJPEG, err := buildSceneOverviewJPEG(source, nodes)
		if err != nil {
			return nil, fmt.Errorf("build scene overview: %w", err)
		}
		sheetJPEG, tiles, err := buildNodeCropSheetJPEG(source, nodes)
		if err != nil {
			return nil, fmt.Errorf("build node crop sheet: %w", err)
		}
		tilesJSON, err := json.Marshal(tiles)
		if err != nil {
			return nil, err
		}
		sb.WriteString("\nRead short replies together with the preceding turn, the visible gesture and the speaker's next explanation. Resolve what the reply does in this exchange (accepts, declines, agrees, objects, or asks) before choosing its wording. When someone describes an action, use the scene to identify who performs it.")
		userContent = []map[string]any{
			{"type": "text", "text": string(userJSON)},
			{"type": "text", "text": "Annotated page overview (boxes and external #1..#N callouts locate each node on the page for panel layout, speaker, tone and cross-node flow):"},
			{"type": "image_url", "image_url": map[string]string{"url": "data:image/jpeg;base64," + base64.StdEncoding.EncodeToString(overviewJPEG), "detail": "auto"}},
			{"type": "text", "text": "Packed node glyph contact sheet (indexed headers #1..#N and node ID are printed strictly above each padded crop; inspect glyphs here without confusion from neighboring bubbles; source_rect maps onto original image): Tiles: " + string(tilesJSON)},
			{"type": "image_url", "image_url": map[string]string{"url": "data:image/jpeg;base64," + base64.StdEncoding.EncodeToString(sheetJPEG), "detail": "high"}},
		}
		sb.WriteString("\nThe supplied two images are structured page evidence: (1) an annotated page overview with external #1..#N callouts for scene semantics and reading context, and (2) a packed high-resolution contact sheet of padded node crops labeled #1..#N <node_id> above each crop for exact glyph reading. Small compact nodes include expanded surrounding context with a thin 1px red exterior frame marking the exact candidate box. Each bbox is [x,y,width,height] in original image pixels. For unlocked nodes read actual owned text and include its transcription as source_text.")
		if hasLockedSource {
			sb.WriteString(" Preserve locked source_text unchanged.")
		}
		sb.WriteString(" Preserve small kana, punctuation and column reading order. Resolve tone and speaker intent from the page. Do not invent dialogue outside the supplied nodes. Detector boxes on buttons, clothing folds, hair highlights, texture noise, censorship mosaics, or panel/frame lines with no genuine glyphs MUST be returned as is_text:false with a concise visual reason even if local source_readings contain noisy OCR guesses. Never copy or borrow text from a neighboring or overlapping callout box into an artwork box that owns no readable glyphs of its own (mark it is_text:false instead). Return is_text:true for actual text.\n")
	}
	response, err := b.completeJSON(ctx, sb.String(), userContent, translationResponseFormat(nodes), nodes)
	if err != nil {
		return nil, err
	}
	var batch struct {
		Translations *keyedTranslations `json:"translations"`
	}
	if err := json.Unmarshal([]byte(extractJSONObject(response)), &batch); err != nil {
		return nil, fmt.Errorf("invalid JSON from llm: %w", err)
	}
	if batch.Translations == nil {
		return nil, errors.New("invalid translation response: required translations object is missing or null")
	}
	results := make([]NodeTranslationResult, 0, len(*batch.Translations))
	for _, result := range *batch.Translations {
		results = append(results, result)
	}
	return results, nil
}

func isUnsupportedReasoningEffortResponse(status int, body []byte) bool {
	if status != http.StatusBadRequest && status != http.StatusUnprocessableEntity {
		return false
	}
	msg := strings.ToLower(string(body))
	if strings.Contains(msg, "reasoning_effort") {
		return true
	}
	if strings.Contains(msg, "reasoning") {
		for _, marker := range []string{"unsupported", "unknown", "invalid", "unrecognized"} {
			if strings.Contains(msg, marker) {
				return true
			}
		}
	}
	return false
}

func (b *OpenAICompatibleBackend) executeChatCompletionStream(
	ctx context.Context,
	prompt string,
	userContent any,
	format map[string]any,
) (chatStreamCompletion, error, string, time.Duration, error) {
	temp := 0.2
	if overrideTemp, ok := ctx.Value(temperatureOverrideKey{}).(float64); ok && overrideTemp >= 0 {
		temp = overrideTemp
	}
	request := map[string]any{
		"model": b.model, "temperature": temp, "response_format": format, "stream": true,
		"messages": []map[string]any{
			{"role": "system", "content": prompt},
			{"role": "user", "content": userContent},
		},
	}

	endpoint := b.baseURL
	if !strings.HasSuffix(endpoint, "/chat/completions") {
		endpoint += "/chat/completions"
	}
	imageInputs := 0
	if content, ok := userContent.([]map[string]any); ok {
		for _, item := range content {
			if item["type"] == "image_url" {
				imageInputs++
			}
		}
	}

	var completion chatStreamCompletion
	var streamErr error
	var started time.Time
	effectiveEffort := ""
	effort := b.reasoningEffort
	overrideEffort, _ := ctx.Value(reasoningEffortOverrideKey{}).(string)
	if overrideEffort != "" {
		effort = overrideEffort
	}
	allowReasoning := effort != "" && (overrideEffort != "" || !b.reasoningUnsupported.Load())
	transientRetries := 0
	const maxTransientRetries = 3
	for attempt := 0; attempt < 2+maxTransientRetries; attempt++ {
		sendReasoning := allowReasoning
		if sendReasoning {
			effectiveEffort = effort
			request["reasoning_effort"] = effort
		} else {
			effectiveEffort = ""
			delete(request, "reasoning_effort")
		}
		reqBody, err := json.Marshal(request)
		if err != nil {
			return chatStreamCompletion{}, nil, effectiveEffort, 0, err
		}

		httpReq, err := http.NewRequestWithContext(ctx, http.MethodPost, endpoint, bytes.NewReader(reqBody))
		if err != nil {
			return chatStreamCompletion{}, nil, effectiveEffort, 0, err
		}
		httpReq.Header.Set("Content-Type", "application/json")
		if b.apiKey != "" {
			httpReq.Header.Set("Authorization", "Bearer "+b.apiKey)
		}
		started = time.Now()
		log.Printf("[narrative] LLM request: %d bytes, %d image inputs", len(reqBody), imageInputs)

		resp, err := b.httpClient.Do(httpReq)
		if err != nil {
			if ctx.Err() == nil && transientRetries < maxTransientRetries {
				transientRetries++
				backoff := time.Duration(transientRetries*2) * time.Second
				log.Printf("[narrative] transient LLM transport error (attempt %d/%d): %v; retrying in %s", transientRetries, maxTransientRetries, err, backoff)
				select {
				case <-ctx.Done():
					return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), ctx.Err()
				case <-time.After(backoff):
					continue
				}
			}
			var networkErr net.Error
			if errors.As(err, &networkErr) && networkErr.Timeout() {
				err = fmt.Errorf("%w: %w", errTranslationBatchLimit, err)
			}
			return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), fmt.Errorf("LLM request (%d bytes): %w", len(reqBody), err)
		}
		if resp.StatusCode >= 300 {
			errBody, _ := io.ReadAll(io.LimitReader(resp.Body, 2048))
			resp.Body.Close()
			if sendReasoning && isUnsupportedReasoningEffortResponse(resp.StatusCode, errBody) {
				if overrideEffort == "" {
					b.reasoningUnsupported.Store(true)
				}
				allowReasoning = false
				log.Printf("[narrative] endpoint rejected reasoning_effort=%q; retrying without reasoning_effort", effort)
				continue
			}
			isTransientHTTP := resp.StatusCode == http.StatusTooManyRequests ||
				resp.StatusCode == http.StatusBadGateway ||
				resp.StatusCode == http.StatusServiceUnavailable ||
				resp.StatusCode == http.StatusGatewayTimeout ||
				resp.StatusCode == 524
			if isTransientHTTP && ctx.Err() == nil && transientRetries < maxTransientRetries {
				transientRetries++
				backoff := time.Duration(transientRetries*3) * time.Second
				log.Printf("[narrative] transient HTTP %d from LLM endpoint (attempt %d/%d); retrying in %s", resp.StatusCode, transientRetries, maxTransientRetries, backoff)
				select {
				case <-ctx.Done():
					return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), ctx.Err()
				case <-time.After(backoff):
					continue
				}
			}
			err := fmt.Errorf("llm endpoint %s returned %d after %s (%d bytes, %d images): %s", endpoint, resp.StatusCode, time.Since(started).Round(time.Millisecond), len(reqBody), imageInputs, string(errBody))
			switch resp.StatusCode {
			case http.StatusRequestEntityTooLarge, http.StatusRequestTimeout, http.StatusGatewayTimeout, 524:
				err = fmt.Errorf("%w: %v", errTranslationBatchLimit, err)
			case http.StatusBadRequest:
				var problem struct {
					Error struct{ Code string } `json:"error"`
				}
				if json.Unmarshal(errBody, &problem) == nil && problem.Error.Code == "context_length_exceeded" {
					err = fmt.Errorf("%w: %v", errTranslationBatchLimit, err)
				}
			}
			return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), err
		}

		completion, streamErr = readChatCompletionStream(resp.Body, func() {
			log.Printf("[narrative] LLM first stream event after %s", time.Since(started).Round(time.Millisecond))
		})
		resp.Body.Close()
		var networkErr net.Error
		if streamErr != nil && completion.FinishReason == "" && ctx.Err() == nil &&
			(errors.Is(streamErr, io.ErrUnexpectedEOF) || errors.As(streamErr, &networkErr)) {
			if transientRetries < maxTransientRetries {
				transientRetries++
				backoff := time.Duration(transientRetries*2) * time.Second
				log.Printf("[narrative] interrupted LLM stream (attempt %d/%d): %v; retrying in %s", transientRetries, maxTransientRetries, streamErr, backoff)
				select {
				case <-ctx.Done():
					return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), ctx.Err()
				case <-time.After(backoff):
					continue
				}
			}
			if networkErr != nil && networkErr.Timeout() {
				streamErr = fmt.Errorf("%w: %w", errTranslationBatchLimit, streamErr)
			}
		}
		break
	}
	return completion, streamErr, effectiveEffort, time.Since(started), nil
}

func (b *OpenAICompatibleBackend) completeJSON(ctx context.Context, prompt string, userContent any, format map[string]any, nodes any) (string, error) {
	completion, streamErr, _, elapsed, err := b.executeChatCompletionStream(ctx, prompt, userContent, format)
	if err != nil {
		return "", err
	}
	diagnosticsDir := b.diagnosticsPath
	if err := os.MkdirAll(diagnosticsDir, 0o755); err != nil {
		return "", err
	}
	diagnostic, err := json.MarshalIndent(map[string]any{
		"model": b.model, "requested_nodes": nodes,
		"response": map[string]any{"choices": []any{map[string]any{
			"message": map[string]string{"content": completion.Content}, "finish_reason": completion.FinishReason,
		}}},
		"stream_events": completion.Events, "elapsed_ms": elapsed.Milliseconds(),
		"stream_error": fmt.Sprint(streamErr),
	}, "", "  ")
	if err != nil {
		return "", err
	}
	if err := os.WriteFile(filepath.Join(diagnosticsDir, fmt.Sprintf("%d.json", time.Now().UnixNano())), diagnostic, 0o600); err != nil {
		return "", err
	}
	if streamErr != nil {
		if completion.FinishReason == "length" {
			streamErr = fmt.Errorf("%w: %v", errTranslationBatchLimit, streamErr)
		}
		return "", fmt.Errorf("LLM stream after %s: %w", elapsed.Round(time.Millisecond), streamErr)
	}
	return completion.Content, nil
}

// ProbeOpenAICompatibleEndpoint verifies structured JSON Chat Completions connectivity without writing diagnostic files.
func ProbeOpenAICompatibleEndpoint(ctx context.Context, cfg config.Config) (int64, string, error) {
	if strings.TrimSpace(cfg.LLMBaseURL) == "" {
		return 0, "", ErrNoTranslationBackend
	}
	if strings.TrimSpace(cfg.LLMModel) == "" {
		return 0, "", errors.New("llm_model is required")
	}
	probeCfg := cfg
	if probeCfg.LLMRequestTimeout <= 0 || probeCfg.LLMRequestTimeout > 30*time.Second {
		probeCfg.LLMRequestTimeout = 30 * time.Second
	}
	b := NewOpenAICompatibleBackend(probeCfg)
	format := map[string]any{
		"type": "json_schema",
		"json_schema": map[string]any{
			"name":   "prism_t_connectivity_probe",
			"strict": true,
			"schema": map[string]any{
				"type":                 "object",
				"additionalProperties": false,
				"required":             []string{"ok"},
				"properties": map[string]any{
					"ok": map[string]any{"type": "boolean"},
				},
			},
		},
	}
	completion, streamErr, effectiveEffort, elapsed, err := b.executeChatCompletionStream(ctx, "Return {\"ok\":true}.", "ping", format)
	if err != nil {
		return elapsed.Milliseconds(), config.FormatReasoningEffortSetting(effectiveEffort), err
	}
	if streamErr != nil {
		return elapsed.Milliseconds(), config.FormatReasoningEffortSetting(effectiveEffort), fmt.Errorf("LLM stream error: %w", streamErr)
	}
	var out struct {
		OK bool `json:"ok"`
	}
	if uErr := json.Unmarshal([]byte(extractJSONObject(completion.Content)), &out); uErr != nil {
		return elapsed.Milliseconds(), config.FormatReasoningEffortSetting(effectiveEffort), fmt.Errorf("invalid probe JSON: %w", uErr)
	}
	if !out.OK {
		return elapsed.Milliseconds(), config.FormatReasoningEffortSetting(effectiveEffort), errors.New("probe returned ok=false")
	}
	return elapsed.Milliseconds(), config.FormatReasoningEffortSetting(effectiveEffort), nil
}

type chatStreamCompletion struct {
	Content      string
	FinishReason string
	Events       int
}

// Only a completed, normally stopped SSE response may reach JSON decoding.
// Partial output and reasoning deltas are never promoted to source/translation.
func readChatCompletionStream(input io.Reader, firstEvent func()) (chatStreamCompletion, error) {
	reader := bufio.NewReader(input)
	var result chatStreamCompletion
	var text, event strings.Builder
	for {
		line, err := reader.ReadString('\n')
		if err != nil {
			result.Content = text.String()
			if err == io.EOF {
				err = io.ErrUnexpectedEOF
			}
			return result, err
		}
		line = strings.TrimSuffix(strings.TrimSuffix(line, "\n"), "\r")
		if strings.HasPrefix(line, "data:") {
			if event.Len() > 0 {
				event.WriteByte('\n')
			}
			event.WriteString(strings.TrimPrefix(strings.TrimPrefix(line, "data:"), " "))
			continue
		}
		if line != "" || event.Len() == 0 {
			continue
		}
		payload := event.String()
		event.Reset()
		result.Content = text.String()
		if payload == "[DONE]" {
			if result.FinishReason != "stop" || text.Len() == 0 {
				return result, fmt.Errorf("stream ended without a complete answer (finish_reason=%q)", result.FinishReason)
			}
			return result, nil
		}
		var chunk struct {
			Error   json.RawMessage `json:"error"`
			Choices []struct {
				Index int `json:"index"`
				Delta struct {
					Content string `json:"content"`
					Refusal string `json:"refusal"`
				} `json:"delta"`
				FinishReason *string `json:"finish_reason"`
			} `json:"choices"`
		}
		if err := json.Unmarshal([]byte(payload), &chunk); err != nil {
			return result, fmt.Errorf("invalid chat stream event: %w", err)
		}
		result.Events++
		if result.Events == 1 && firstEvent != nil {
			firstEvent()
		}
		if len(chunk.Error) > 0 && string(chunk.Error) != "null" {
			return result, fmt.Errorf("upstream stream error: %s", chunk.Error)
		}
		for _, choice := range chunk.Choices {
			if choice.Index != 0 || choice.Delta.Refusal != "" || (result.FinishReason != "" && choice.Delta.Content != "") {
				return result, fmt.Errorf("unexpected choice, refusal or content after completion")
			}
			text.WriteString(choice.Delta.Content)
			result.Content = text.String()
			if choice.FinishReason != nil {
				result.FinishReason = *choice.FinishReason
				if result.FinishReason != "stop" {
					return result, fmt.Errorf("incomplete answer (finish_reason=%q)", result.FinishReason)
				}
			}
		}
	}
}

func translationResponseFormat(nodes []NodeTranslationRequest) map[string]any {
	ids := make([]string, len(nodes))
	for i, node := range nodes {
		ids[i] = node.ID
	}
	text := map[string]string{"type": "string"}
	ruby := map[string]any{
		"type": "object", "additionalProperties": false,
		"properties": map[string]any{"target_base": text, "target_ruby": text},
		"required":   []string{"target_base", "target_ruby"},
	}
	properties := make(map[string]any, len(nodes))
	for _, node := range nodes {
		var source any = text
		segments := map[string]any{"type": "array", "items": text}
		if node.ReplyContext != nil {
			segments["minItems"], segments["maxItems"] = 1, 1
		}
		// Some compatible strict-schema backends reject control characters in
		// enum literals. Translation fidelity still checks the full locked text.
		if node.SourceTextLocked && strings.IndexFunc(node.SourceText, unicode.IsControl) == -1 {
			source = map[string]any{"type": "string", "enum": []string{node.SourceText}}
		}
		properties[node.ID] = map[string]any{
			"type": "object", "additionalProperties": false,
			"properties": map[string]any{
				"id":          map[string]any{"type": "string", "enum": []string{node.ID}},
				"is_text":     map[string]string{"type": "boolean"},
				"source_text": source, "reason": text,
				"rubies":          map[string]any{"type": "array", "items": ruby},
				"target_segments": segments,
			},
			"required": []string{"id", "is_text", "source_text", "target_segments", "reason", "rubies"},
		}
		if node.ProtectedCaptionOrdinal {
			object := properties[node.ID].(map[string]any)
			object["properties"].(map[string]any)["caption_ordinal"] = text
			object["required"] = append(object["required"].([]string), "caption_ordinal")
		}
	}
	return map[string]any{
		"type": "json_schema",
		"json_schema": map[string]any{
			"name": "comic_translation", "strict": true,
			"schema": map[string]any{
				"type": "object", "additionalProperties": false,
				"required": []string{"translations"},
				"properties": map[string]any{"translations": map[string]any{
					"type": "object", "additionalProperties": false, "required": ids, "properties": properties,
				}},
			},
		},
	}
}

type sourceAtlasTile struct {
	LineIndex  int    `json:"line_index"`
	SourceRect [4]int `json:"source_rect"`
	AtlasRect  [4]int `json:"atlas_rect"`
}

// Pack every owned line at native resolution. Headers are outside the source
// rectangles, so indexing adds no ink to the actual glyph evidence. Packing by
// height reduces image padding; line_index always keeps its original identity.
func sourceLineAtlas(source image.Image, node NodeTranslationRequest) (*image.RGBA, []sourceAtlasTile, error) {
	face := basicfont.Face7x13
	header := face.Metrics().Height.Ceil()
	tiles := make([]sourceAtlasTile, len(node.SourceLines))
	order := make([]int, len(tiles))
	area, widest := 0, 0
	cellWidth := func(index int) int {
		label := font.MeasureString(face, strconv.Itoa(index)).Ceil()
		return max(tiles[index].SourceRect[2], label)
	}
	for index, box := range node.SourceLines {
		if len(box) != 4 {
			return nil, nil, fmt.Errorf("node %s line %d has invalid bbox", node.ID, index)
		}
		rect := image.Rect(box[0], box[1], box[0]+box[2], box[1]+box[3]).Intersect(source.Bounds())
		if rect.Empty() {
			return nil, nil, fmt.Errorf("node %s line %d is outside source image", node.ID, index)
		}
		tiles[index] = sourceAtlasTile{LineIndex: index, SourceRect: [4]int{rect.Min.X, rect.Min.Y, rect.Dx(), rect.Dy()}}
		width := cellWidth(index)
		area += width * (rect.Dy() + header)
		widest = max(widest, width)
		order[index] = index
	}
	sort.SliceStable(order, func(i, j int) bool {
		return tiles[order[i]].SourceRect[3] > tiles[order[j]].SourceRect[3]
	})
	width := max(widest, int(math.Ceil(math.Sqrt(float64(area)))))
	x, y, rowHeight := 0, 0, 0
	for _, index := range order {
		tile := &tiles[index]
		cell := cellWidth(index)
		if x+cell > width {
			x, y, rowHeight = 0, y+rowHeight, 0
		}
		tile.AtlasRect = [4]int{x, y + header, tile.SourceRect[2], tile.SourceRect[3]}
		x += cell
		rowHeight = max(rowHeight, header+tile.SourceRect[3])
	}
	atlas := image.NewRGBA(image.Rect(0, 0, width, y+rowHeight))
	draw.Draw(atlas, atlas.Bounds(), image.NewUniform(color.White), image.Point{}, draw.Src)
	for _, tile := range tiles {
		r := tile.AtlasRect
		draw.Draw(atlas, image.Rect(r[0], r[1], r[0]+r[2], r[1]+r[3]), source, image.Pt(tile.SourceRect[0], tile.SourceRect[1]), draw.Src)
		drawer := font.Drawer{Dst: atlas, Src: image.NewUniform(color.Black), Face: face,
			Dot: fixed.P(r[0], r[1]-face.Metrics().Descent.Ceil())}
		drawer.DrawString(strconv.Itoa(tile.LineIndex))
	}
	return atlas, tiles, nil
}

// Preserve page and complete-node context, with all owned lines in an indexed
// native-pixel atlas. Many small crops no longer each consume an image input.
func nodeImageEvidence(raw []byte, nodes []NodeTranslationRequest) ([]map[string]any, error) {
	source, _, err := image.Decode(bytes.NewReader(raw))
	if err != nil {
		return nil, err
	}
	return nodeImageEvidenceFromImage(source, nodes)
}

func nodeImageEvidenceFromImage(source image.Image, nodes []NodeTranslationRequest) ([]map[string]any, error) {
	content := make([]map[string]any, 0, 2*len(nodes))
	for _, node := range nodes {
		if len(node.BBox) != 4 {
			return nil, fmt.Errorf("node %s has invalid bbox", node.ID)
		}
		b := node.BBox
		rect := image.Rect(b[0], b[1], b[0]+b[2], b[1]+b[3]).Intersect(source.Bounds())
		if rect.Empty() {
			return nil, fmt.Errorf("node %s bbox is outside source image", node.ID)
		}
		crop := image.NewRGBA(image.Rect(0, 0, rect.Dx(), rect.Dy()))
		draw.Draw(crop, crop.Bounds(), source, rect.Min, draw.Src)
		images := []image.Image{crop}
		labels := []string{"Complete source crop for node " + node.ID + "; use it to resolve actual reading order and join the lines. Preserve punctuation and inspect the actual glyph shapes."}
		if len(node.SourceLines) > 0 {
			atlas, tiles, err := sourceLineAtlas(source, node)
			if err != nil {
				return nil, err
			}
			metadata, err := json.Marshal(tiles)
			if err != nil {
				return nil, err
			}
			images = append(images, atlas)
			labels = append(labels, "Native source line atlas for node "+node.ID+". Printed numeric headers are indices, not source writing. All rectangles are [x,y,width,height]; source_rect uses page coordinates, atlas_rect locates unchanged source pixels below the header. Packing order is not reading order. Inspect every tile and return line_texts by original line_index. Tiles: "+string(metadata))
		}
		for index, img := range images {
			var encoded bytes.Buffer
			if err := png.Encode(&encoded, img); err != nil {
				return nil, err
			}
			content = append(content,
				map[string]any{"type": "text", "text": labels[index]},
				map[string]any{"type": "image_url", "image_url": map[string]string{"url": "data:image/png;base64," + base64.StdEncoding.EncodeToString(encoded.Bytes()), "detail": "high"}},
			)
		}
	}
	return content, nil
}

func extractJSONObject(content string) string {
	s := strings.TrimSpace(content)
	if start := strings.Index(s, "```"); start >= 0 {
		rest := s[start+3:]
		if nl := strings.IndexByte(rest, '\n'); nl >= 0 {
			rest = rest[nl+1:]
		}
		if end := strings.Index(rest, "```"); end >= 0 {
			s = strings.TrimSpace(rest[:end])
		}
	}
	openIdx := strings.IndexByte(s, '{')
	if openIdx < 0 {
		return s
	}
	depth := 0
	inStr := false
	escaped := false
	for i := openIdx; i < len(s); i++ {
		ch := s[i]
		if escaped {
			escaped = false
			continue
		}
		if inStr {
			if ch == '\\' {
				escaped = true
			} else if ch == '"' {
				inStr = false
			}
			continue
		}
		switch ch {
		case '"':
			inStr = true
		case '{':
			depth++
		case '}':
			depth--
			if depth == 0 {
				return s[openIdx : i+1]
			}
		}
	}
	return s[openIdx:]
}

func compactTextNoSpace(s string) string {
	var b strings.Builder
	b.Grow(len(s))
	for _, r := range s {
		if unicode.IsSpace(r) {
			continue
		}
		b.WriteRune(r)
	}
	return b.String()
}

// isUnchangedSurfaceText reports whether a borderless/diegetic marking (e.g. a
// curved garment print or serial label like "UNIT 01") remained verbatim identical after
// translation (ignoring whitespace/newlines and ASCII letter case). Erasing and
// re-rendering identical text destroys the original curved artwork for zero gain.
func isUnchangedSurfaceText(bubbleKind, sourceText, targetText string) bool {
	if bubbleKind != "floating_sfx" && bubbleKind != "diegetic_surface" {
		return false
	}
	src := compactTextNoSpace(sourceText)
	tgt := compactTextNoSpace(targetText)
	if src == "" || tgt == "" {
		return false
	}
	return strings.EqualFold(src, tgt)
}
