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

	"prism-t/internal/apperr"
	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

var ErrNoTranslationBackend = apperr.New(http.StatusUnprocessableEntity, "no_translation_backend", "no LLM translation endpoint configured (set PRISM_T_LLM_BASE_URL and PRISM_T_LLM_API_KEY, or pass --analyze-only)")

var errTranslationBatchLimit = errors.New("translation request exceeded an upstream size or time limit")

type temperatureOverrideKey struct{}

//go:embed compiler.go
var compilerImplementation []byte

//go:embed script_pipeline.go
var scriptPipelineImplementation []byte

//go:embed localization.go
var localizationImplementation []byte

//go:embed fidelity.go
var fidelityImplementation []byte

//go:embed transcription.go
var transcriptionImplementation []byte

//go:embed vision.go
var visionImplementation []byte

// Source fingerprints are constant for the lifetime of the daemon.
var (
	compilerDigest       = sha256.Sum256(compilerImplementation)
	scriptPipelineDigest = sha256.Sum256(scriptPipelineImplementation)
	transcriptionDigest  = sha256.Sum256(transcriptionImplementation)
	visionDigest         = sha256.Sum256(visionImplementation)
	localizationDigest   = sha256.Sum256(localizationImplementation)
	fidelityDigest       = sha256.Sum256(fidelityImplementation)
)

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

// Backend abstracts the neural localization model for the 3-stage comic script pipeline.
type Backend interface {
	TranscribeNodes(context.Context, []SourceNodeRequest) ([]dom.SourceTranscription, error)
	OrderSourceLines(context.Context, SourceNodeRequest, []string) (SourceLineOrder, error)
	PerceivePage(ctx context.Context, formatProfile string, nodes []NodeTranslationRequest) (PagePerception, error)
	PlanChapter(ctx context.Context, targetLang string, input ChapterPlanInput) (ChapterPlan, error)
	LocalizeScript(ctx context.Context, targetLang string, input ScriptLocalizationInput) ([]ScriptTurnResult, error)
}
type Compiler struct {
	mu            sync.RWMutex
	cfg           config.Config
	backend       Backend
	customBackend bool
	cache         *TranslationCache
}

func NewCompiler(cfg config.Config) *Compiler {
	c := &Compiler{
		cfg:   cfg,
		cache: NewTranslationCache(cfg.TranslationCacheSize, 30*time.Minute),
	}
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
		cache:         NewTranslationCache(cfg.TranslationCacheSize, 30*time.Minute),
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
	if c.cache == nil {
		c.cache = NewTranslationCache(cfg.TranslationCacheSize, 30*time.Minute)
	} else {
		c.cache.Resize(cfg.TranslationCacheSize)
	}
	if c.customBackend {
		return
	}
	if strings.TrimSpace(cfg.LLMBaseURL) != "" {
		c.backend = NewOpenAICompatibleBackend(cfg)
	} else {
		c.backend = nil
	}
}

// CacheStats returns live statistics for the compiler's in-memory translation cache.
func (c *Compiler) CacheStats() TranslationCacheStats {
	c.mu.RLock()
	cache := c.cache
	c.mu.RUnlock()
	if cache == nil {
		return TranslationCacheStats{}
	}
	return cache.Stats()
}

// ClearCache evicts all cached translation results.
func (c *Compiler) ClearCache() {
	c.mu.RLock()
	cache := c.cache
	c.mu.RUnlock()
	if cache != nil {
		cache.Clear()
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
		cache:         c.cache,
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
		if n.KeepOriginal {
			continue
		}
		if strings.TrimSpace(n.SourceText) != "" {
			continue
		}
		if !c.cfg.LLMVision || len(rawPNG) == 0 {
			return fmt.Errorf("OCR produced no source text for node %q; translation requires source text or a vision backend with the original image", n.ID)
		}
		n.RecognitionPending = true
	}
	if c.cfg.LLMVision && len(rawPNG) > 0 {
		ctx = withPageImage(ctx, rawPNG)
	}
	if targetLang == "" {
		targetLang = c.cfg.TargetLang
	}

	return c.compilePageScriptPipeline(ctx, st, workID, chapterTitle, pageIndex, targetLang, pageDOM, rawPNG)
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
		if n.KeepOriginal {
			continue
		}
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
		if n.KeepOriginal {
			continue
		}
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

	domByID := make(map[string]dom.TextNode, len(pageDOM.Nodes))
	for _, n := range pageDOM.Nodes {
		domByID[n.ID] = n
	}
	allScript := buildScriptNodeInputs(pageDraft, domByID)
	compScript := selectScriptNodes(allScript, compressReqs)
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
	compMap, cErr := c.localizeScriptComplete(ctx, c.backend, targetLang, compInput, compressReqs, compScript, nil)
	if cErr != nil {
		return nil, cErr
	}
	out := make(map[string]NodeTranslationResult, len(compressReqs))
	var candidates []CompressionCandidate
	for _, req := range compressReqs {
		res, ok := compMap[req.ID]
		if !ok {
			continue
		}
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
		if n.KeepOriginal {
			continue
		}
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
		if n.KeepOriginal {
			continue
		}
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

func containsString(items []string, target string) bool {
	for _, it := range items {
		if it == target {
			return true
		}
	}
	return false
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
	}
	annotateDiscourseTopology(postPass)
	return postPass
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
	diagnosticsPath       string
	baseURL               string
	apiKey                string
	model                 string
	targetLang            string
	reasoningEffort       string
	preserveArtText       bool
	reasoningUnsupported  atomic.Bool
	jsonSchemaUnsupported atomic.Bool
	retryBaseDelay        time.Duration
	httpClient            *http.Client
}

func NewOpenAICompatibleBackend(cfg config.Config) *OpenAICompatibleBackend {
	return &OpenAICompatibleBackend{
		diagnosticsPath: filepath.Join(cfg.DataDir, "diagnostics", "llm"),
		baseURL:         strings.TrimRight(strings.TrimSpace(cfg.LLMBaseURL), "/"),
		apiKey:          strings.TrimSpace(cfg.LLMAPIKey),
		model:           strings.TrimSpace(cfg.LLMModel),
		targetLang:      strings.TrimSpace(cfg.TargetLang),
		reasoningEffort: config.NormalizeReasoningEffort(cfg.LLMReasoningEffort),
		preserveArtText: cfg.PreserveArtText,
		retryBaseDelay:  1500 * time.Millisecond,
		httpClient: &http.Client{
			Transport: config.NewHTTPTransport(cfg.ProxyURL),
			Timeout:   cfg.LLMRequestTimeout,
		},
	}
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

func isUnsupportedJSONSchemaResponse(status int, body []byte) bool {
	if status != http.StatusBadRequest && status != http.StatusUnprocessableEntity {
		return false
	}
	msg := strings.ToLower(string(body))
	if strings.Contains(msg, "json_schema") || strings.Contains(msg, "response_format") {
		for _, marker := range []string{"unsupported", "not supported", "invalid", "unrecognized", "unavailable", "does not support", "unknown"} {
			if strings.Contains(msg, marker) {
				return true
			}
		}
	}
	return false
}

func isTransientHTTPStatus(status int) bool {
	switch status {
	case http.StatusTooManyRequests,
		http.StatusInternalServerError,
		http.StatusBadGateway,
		http.StatusServiceUnavailable,
		http.StatusGatewayTimeout,
		520, 522, 523, 524, 529:
		return true
	default:
		return false
	}
}

func parseRetryAfterHeader(val string, now time.Time) (time.Duration, bool) {
	v := strings.TrimSpace(val)
	if v == "" {
		return 0, false
	}
	if secs, err := strconv.Atoi(v); err == nil {
		if secs < 0 {
			secs = 0
		}
		d := time.Duration(secs) * time.Second
		if d > 30*time.Second {
			d = 30 * time.Second
		}
		return d, true
	}
	if t, err := http.ParseTime(v); err == nil {
		d := t.Sub(now)
		if d < 0 {
			d = 0
		}
		if d > 30*time.Second {
			d = 30 * time.Second
		}
		return d, true
	}
	return 0, false
}

func (b *OpenAICompatibleBackend) retryBackoff(attempt int, retryAfterHeader string) time.Duration {
	if d, ok := parseRetryAfterHeader(retryAfterHeader, time.Now()); ok {
		return d
	}
	base := b.retryBaseDelay
	if base <= 0 {
		base = 1500 * time.Millisecond
	}
	if attempt < 1 {
		attempt = 1
	}
	// Exponential backoff: base * 2^(attempt-1), capped at 20s, with small deterministic jitter.
	mult := 1 << min(attempt-1, 4)
	delay := time.Duration(mult) * base
	jitter := time.Duration(time.Now().UnixNano()%int64(max(1, int(base/4))))
	delay += jitter
	if delay > 20*time.Second {
		delay = 20 * time.Second
	}
	return delay
}

type streamDeltaKey struct{}

// WithStreamDeltaCallback attaches an optional callback invoked for each streamed content delta.
func WithStreamDeltaCallback(ctx context.Context, fn func(delta string)) context.Context {
	if fn == nil {
		return ctx
	}
	return context.WithValue(ctx, streamDeltaKey{}, fn)
}

func streamDeltaCallbackFromContext(ctx context.Context) func(string) {
	fn, _ := ctx.Value(streamDeltaKey{}).(func(string))
	return fn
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
	allowReasoning := effort != "" && !b.reasoningUnsupported.Load()
	useJSONObjectFallback := b.jsonSchemaUnsupported.Load() && format != nil && format["type"] == "json_schema"
	transientRetries := 0
	const maxTransientRetries = 3
	for attempt := 0; attempt < 3+maxTransientRetries; attempt++ {
		sendReasoning := allowReasoning
		if sendReasoning {
			effectiveEffort = effort
			request["reasoning_effort"] = effort
		} else {
			effectiveEffort = ""
			delete(request, "reasoning_effort")
		}
		if useJSONObjectFallback {
			request["response_format"] = map[string]any{"type": "json_object"}
			sysPrompt := prompt + "\nRespond with a single valid JSON object matching the requested schema."
			request["messages"] = []map[string]any{
				{"role": "system", "content": sysPrompt},
				{"role": "user", "content": userContent},
			}
		} else {
			request["response_format"] = format
			request["messages"] = []map[string]any{
				{"role": "system", "content": prompt},
				{"role": "user", "content": userContent},
			}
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
				backoff := b.retryBackoff(transientRetries, "")
				log.Printf("[narrative] LLM transport error (attempt %d/%d); retrying in %s", transientRetries, maxTransientRetries, backoff)
				select {
				case <-ctx.Done():
					return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), ctx.Err()
				case <-time.After(backoff):
					continue
				}
			}
			var networkErr net.Error
			if ctx.Err() != nil {
				return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), ctx.Err()
			}
			var failure error = apperr.Wrap(http.StatusBadGateway, "upstream_error", "could not reach the translation endpoint; check its URL and proxy settings", err)
			if errors.As(err, &networkErr) && networkErr.Timeout() {
				failure = fmt.Errorf("%w: %w", errTranslationBatchLimit, apperr.Wrap(http.StatusGatewayTimeout, "timeout", "translation endpoint timed out", err))
			}
			return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), failure
		}
		if resp.StatusCode >= 300 {
			retryAfter := resp.Header.Get("Retry-After")
			errBody, _ := io.ReadAll(io.LimitReader(resp.Body, 2048))
			resp.Body.Close()
			if sendReasoning && isUnsupportedReasoningEffortResponse(resp.StatusCode, errBody) {
				b.reasoningUnsupported.Store(true)
				allowReasoning = false
				log.Printf("[narrative] endpoint rejected reasoning_effort=%q; retrying without reasoning_effort", effort)
				continue
			}
			if !useJSONObjectFallback && format != nil && format["type"] == "json_schema" && isUnsupportedJSONSchemaResponse(resp.StatusCode, errBody) {
				b.jsonSchemaUnsupported.Store(true)
				useJSONObjectFallback = true
				log.Printf("[narrative] endpoint rejected response_format=json_schema; retrying with json_object fallback")
				continue
			}
			if isTransientHTTPStatus(resp.StatusCode) && ctx.Err() == nil && transientRetries < maxTransientRetries {
				transientRetries++
				backoff := b.retryBackoff(transientRetries, retryAfter)
				log.Printf("[narrative] transient HTTP %d from LLM endpoint (attempt %d/%d); retrying in %s", resp.StatusCode, transientRetries, maxTransientRetries, backoff)
				select {
				case <-ctx.Done():
					return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), ctx.Err()
				case <-time.After(backoff):
					continue
				}
			}
			message := fmt.Sprintf("translation endpoint returned HTTP %d", resp.StatusCode)
			publicStatus, code := http.StatusBadGateway, "upstream_error"
			switch resp.StatusCode {
			case http.StatusUnauthorized, http.StatusForbidden:
				message += "; check the API key and model access"
			case http.StatusNotFound:
				message += "; check the base URL and model name"
			case http.StatusTooManyRequests:
				publicStatus, code = http.StatusTooManyRequests, "rate_limited"
			case http.StatusRequestTimeout, http.StatusGatewayTimeout, 524:
				publicStatus, code = http.StatusGatewayTimeout, "timeout"
			}
			var err error = apperr.New(publicStatus, code, message)
			switch resp.StatusCode {
			case http.StatusRequestEntityTooLarge, http.StatusRequestTimeout, http.StatusGatewayTimeout, 524:
				err = fmt.Errorf("%w: %w", errTranslationBatchLimit, err)
			case http.StatusBadRequest:
				var problem struct {
					Error struct{ Code string } `json:"error"`
				}
				if json.Unmarshal(errBody, &problem) == nil && problem.Error.Code == "context_length_exceeded" {
					err = fmt.Errorf("%w: %w", errTranslationBatchLimit, err)
				}
			}
			return chatStreamCompletion{}, nil, effectiveEffort, time.Since(started), err
		}

		onDelta := streamDeltaCallbackFromContext(ctx)
		completion, streamErr = readChatCompletionStreamWithDelta(resp.Body, func() {
			log.Printf("[narrative] LLM first stream event after %s", time.Since(started).Round(time.Millisecond))
		}, onDelta)
		resp.Body.Close()
		var networkErr net.Error
		if streamErr != nil && completion.FinishReason == "" && ctx.Err() == nil &&
			(errors.Is(streamErr, io.ErrUnexpectedEOF) || errors.As(streamErr, &networkErr)) {
			if transientRetries < maxTransientRetries {
				transientRetries++
				backoff := b.retryBackoff(transientRetries, "")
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
	return readChatCompletionStreamWithDelta(input, firstEvent, nil)
}

func readChatCompletionStreamWithDelta(input io.Reader, firstEvent func(), onDelta func(string)) (chatStreamCompletion, error) {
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
			return result, apperr.New(http.StatusBadGateway, "upstream_error", "translation endpoint reported an error during streaming")
		}
		for _, choice := range chunk.Choices {
			if choice.Index != 0 || choice.Delta.Refusal != "" || (result.FinishReason != "" && choice.Delta.Content != "") {
				return result, fmt.Errorf("unexpected choice, refusal or content after completion")
			}
			text.WriteString(choice.Delta.Content)
			result.Content = text.String()
			if onDelta != nil && choice.Delta.Content != "" {
				onDelta(choice.Delta.Content)
			}
			if choice.FinishReason != nil {
				result.FinishReason = *choice.FinishReason
				if result.FinishReason != "stop" {
					return result, fmt.Errorf("incomplete answer (finish_reason=%q)", result.FinishReason)
				}
			}
		}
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

// isUnchangedSurfaceText reports whether a borderless/diegetic marking or sign
// (e.g. a garment print, serial label like "UNIT 01", or Hanzi-equivalent chapter
// header like "第13話" -> "第13话") remained semantically unchanged after
// localization. Erasing and re-rendering identical surface text destroys original
// artwork for zero gain.
func isUnchangedSurfaceText(bubbleKind, visualRole, sourceText, targetText, targetLang string) bool {
	if bubbleKind != "floating_sfx" && bubbleKind != "diegetic_surface" &&
		!strings.EqualFold(strings.TrimSpace(visualRole), "sign") {
		return false
	}
	return dom.EquivalentSurfaceText(sourceText, targetText, targetLang)
}
