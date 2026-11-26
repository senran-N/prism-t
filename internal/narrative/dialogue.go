package narrative

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"image"
	"image/draw"
	"slices"
	"sort"
	"strings"

	"prism-t/internal/dom"
	"prism-t/internal/store"
)

// A panel supplies a candidate exchange. Reading order and bubble ownership
// remain explicit even when a sound effect appears between two speakers.
type dialogueTurn struct {
	ID        string            `json:"id"`
	Source    string            `json:"source,omitempty"`
	Draft     string            `json:"draft,omitempty"`
	Sense     string            `json:"source_language_sense,omitempty"`
	Referents []dom.NameBinding `json:"implicit_referents,omitempty"`
}

type letteringSceneKey struct{}
type letteringScene struct {
	bounds image.Rectangle
	speech []dialogueTurn
}

func (c *Compiler) translateExchanges(ctx context.Context, lang string, turns []store.DialogueTurn, glossary []store.GlossaryTerm, page []NodeTranslationRequest, focus map[string]NodeTranslationRequest) (map[string]NodeTranslationResult, error) {
	byID := make(map[string]NodeTranslationRequest, len(page))
	for _, node := range page {
		byID[node.ID] = node
	}
	out := make(map[string]NodeTranslationResult)
	groups := dialogueExchanges(page, true)
	// Handwritten lettering from the same panel may represent repeated sounds,
	// silent movements or separate remarks. Resolve these from the same scene.
	lettering := make(map[int]int)
	for _, node := range page {
		if node.PanelIndex == nil || node.BubbleSemantics != "floating_sfx" || strings.TrimSpace(node.SourceText) == "" || (node.DraftIsText != nil && !*node.DraftIsText) {
			continue
		}
		panel := *node.PanelIndex
		i, ok := lettering[panel]
		if !ok {
			i = len(groups)
			lettering[panel] = i
			groups = append(groups, nil)
		}
		groups[i] = append(groups[i], dialogueTurn{ID: node.ID, Source: node.SourceText, Draft: node.DraftTranslation})
	}
	for _, exchange := range groups {
		var scene []NodeTranslationRequest
		for i, turn := range exchange {
			node := byID[turn.ID]
			exchange[i].Referents = node.Referents
			if focus != nil {
				var needed bool
				if node, needed = focus[turn.ID]; !needed {
					continue
				}
			}
			node.SourceTextLocked = true
			node.DraftTranslation, node.DraftIsText, node.DraftReason = "", nil, ""
			exchange[i].Draft = ""
			scene = append(scene, node)
		}
		if len(scene) == 0 {
			continue
		}
		if resolver, ok := c.backend.(interface {
			resolveExchange(context.Context, []dialogueTurn, []nameEvidence, bool) ([]dialogueTurn, error)
		}); ok && (len(exchange) > 1 || scene[0].BubbleSemantics == "floating_sfx") {
			var preceding []nameEvidence
			if slices.ContainsFunc(exchange, func(t dialogueTurn) bool { return byID[t.ID].BubbleSemantics == "narration_box" }) {
				for _, n := range page {
					if n.ReadingOrder < byID[exchange[0].ID].ReadingOrder && n.Track == "primary" && n.SourceText != "" &&
						(n.DraftIsText == nil || *n.DraftIsText) && n.BubbleSemantics != "floating_sfx" && n.BubbleSemantics != "diegetic_surface" {
						preceding = append(preceding, nameEvidence{n.ID, n.SourceText, n.PanelIndex})
					}
				}
			}
			resolved, err := resolver.resolveExchange(ctx, exchange, preceding, scene[0].BubbleSemantics == "floating_sfx")
			if err != nil {
				return nil, fmt.Errorf("resolve source dialogue starting at %s: %w", scene[0].ID, err)
			}
			exchange = resolved
		}
		sceneCtx := context.WithValue(ctx, localizeDialogueKey{}, true)
		if scene[0].BubbleSemantics == "floating_sfx" {
			var panel letteringScene
			for _, node := range page {
				if node.PanelIndex == nil || *node.PanelIndex != *scene[0].PanelIndex || node.SourceText == "" || (node.DraftIsText != nil && !*node.DraftIsText) {
					continue
				}
				if len(node.BBox) == 4 {
					x, y, w, h := node.BBox[0], node.BBox[1], node.BBox[2], node.BBox[3]
					panel.bounds = panel.bounds.Union(image.Rect(x, y, x+w, y+h))
				}
				if node.BubbleSemantics != "floating_sfx" && node.BubbleSemantics != "diegetic_surface" {
					panel.speech = append(panel.speech, dialogueTurn{ID: node.ID, Source: node.SourceText})
				}
			}
			sceneCtx = context.WithValue(sceneCtx, letteringSceneKey{}, panel)
		}
		sceneCtx = context.WithValue(sceneCtx, pageDraftKey{}, []NodeTranslationRequest(nil))
		sceneCtx = context.WithValue(sceneCtx, dialogueExchangesKey{}, [][]dialogueTurn{exchange})
		localized, err := c.translateComplete(sceneCtx, lang, turns, glossary, scene)
		if err != nil {
			return nil, fmt.Errorf("localize dialogue starting at %s: %w", scene[0].ID, err)
		}
		for _, result := range localized {
			if result.IsText != nil && !*result.IsText {
				return nil, fmt.Errorf("dialogue localization rejected transcribed turn %s", result.ID)
			}
			out[result.ID] = result
			if focus == nil && scene[0].BubbleSemantics != "floating_sfx" {
				turns = append(turns, store.DialogueTurn{SourceText: byID[result.ID].SourceText, TargetText: result.TargetText})
			}
		}
	}
	return out, nil
}

// Expand ellipsis in the source language before choosing target wording.
// The expanded text is ephemeral. PageDOM and fidelity checks retain the
// original transcription. Every response slot has one unambiguous owner.
func (b *OpenAICompatibleBackend) resolveExchange(ctx context.Context, exchange []dialogueTurn, preceding []nameEvidence, lettering bool) ([]dialogueTurn, error) {
	properties := make(map[string]any, len(exchange))
	ids := make([]string, 0, len(exchange))
	for _, t := range exchange {
		properties[t.ID] = map[string]any{"type": "string"}
		ids = append(ids, t.ID)
	}
	format := map[string]any{
		"type": "json_schema", "json_schema": map[string]any{
			"name": "resolved_source_dialogue", "strict": true,
			"schema": map[string]any{"type": "object", "additionalProperties": false, "properties": properties, "required": ids},
		},
	}
	input := any(exchange)
	if len(preceding) > 0 {
		input = map[string]any{"preceding_page_text": preceding, "exchange": exchange}
	}
	payload, err := json.Marshal(input)
	if err != nil {
		return nil, err
	}
	prompt := "You edit source-language comic dialogue. In its ORIGINAL language, write the complete utterance of each speaker in this ordered exchange. Reconstruct an omitted predicate or object only when supplied by another turn in the exchange. When speakers evaluate two different events in parallel, state the shared evaluation with each event. Retain the exact printed digits, who owns or modifies what, politeness, and unresolved subjects. Preserve intentional interruptions. Copy already complete utterances. Return each utterance as direct speech, without commentary or speaker labels, under its original id."
	if len(preceding) > 0 {
		prompt += " The preceding panels provide context only. In an observation or comparison recover the referent from the introduction or event the participants just witnessed. Express that interpretation in the original language. Distinguish seeing someone in person from looking at an object. Preserve whether a remark is narrative or spoken and leave an uncertain referent open."
	}
	if lettering {
		prompt = "As a source-language lexicographer, give the ordinary lexical senses of each transcribed comic word or phrase, in the source language. Distinguish an audible sound from a mimetic description of motion or sensation. Preserve meaningful prolongation and repetition. Give plausible alternatives where the word alone is ambiguous. Do not infer a scene or invent a cause. Return a short gloss under each original ID."
	}
	raw, err := b.completeJSON(ctx, prompt, string(payload), format, exchange)
	if err != nil {
		return nil, err
	}
	var expanded map[string]string
	if err := json.Unmarshal([]byte(extractJSONObject(raw)), &expanded); err != nil {
		return nil, err
	}
	if len(expanded) != len(exchange) {
		return nil, errors.New("source resolution returned an incomplete exchange")
	}
	resolved := slices.Clone(exchange)
	for i, t := range exchange {
		value := strings.TrimSpace(expanded[t.ID])
		if value == "" {
			return nil, fmt.Errorf("source resolution missing turn %s", t.ID)
		}
		if lettering {
			resolved[i].Sense = value
		} else if slices.Equal(writtenDigits.FindAllString(t.Source, -1), writtenDigits.FindAllString(value, -1)) {
			resolved[i].Source = value
		}
	}
	return resolved, nil
}

func dialogueExchanges(page []NodeTranslationRequest, includeSingle bool) [][]dialogueTurn {
	ordered := slices.Clone(page)
	sort.SliceStable(ordered, func(i, j int) bool { return ordered[i].ReadingOrder < ordered[j].ReadingOrder })
	var exchanges [][]dialogueTurn
	var current []dialogueTurn
	var panel int
	flush := func() {
		if len(current) > 1 || (includeSingle && len(current) == 1) {
			exchanges = append(exchanges, current)
		}
		current = nil
	}
	for i, node := range ordered {
		if node.DraftIsText != nil && !*node.DraftIsText {
			continue
		}
		if node.Track == "aside" || node.BubbleSemantics == "floating_sfx" || node.BubbleSemantics == "diegetic_surface" {
			continue
		}
		observation := false
		if node.BubbleSemantics == "narration_box" && node.CaptionGroup == "" && node.PanelIndex != nil {
			observation = len(node.Referents) > 0
			if i+1 < len(ordered) {
				reply := ordered[i+1]
				observation = observation || (reply.PanelIndex != nil && *reply.PanelIndex == *node.PanelIndex && reply.Track == "primary" &&
					(reply.BubbleSemantics == "speech_oval" || reply.BubbleSemantics == "shout_spiky") && (reply.DraftIsText == nil || *reply.DraftIsText))
			}
		}
		if node.PanelIndex == nil || node.Track != "primary" || (node.BubbleSemantics != "speech_oval" && node.BubbleSemantics != "shout_spiky" && !observation) {
			flush()
			continue
		}
		if *node.PanelIndex != panel {
			flush()
			panel = *node.PanelIndex
		}
		current = append(current, dialogueTurn{ID: node.ID, Source: node.SourceText, Draft: node.DraftTranslation})
	}
	flush()
	return exchanges
}

// The source and its owner have already been established. Generate the script
// as an ordered array: detector IDs can run backwards within a conversation.
func (b *OpenAICompatibleBackend) localizeExchange(ctx context.Context, lang string, prior []store.DialogueTurn, glossary []store.GlossaryTerm, nodes []NodeTranslationRequest) ([]NodeTranslationResult, error) {
	exchanges, _ := ctx.Value(dialogueExchangesKey{}).([][]dialogueTurn)
	if len(exchanges) != 1 {
		return nil, errors.New("dialogue localization requires one exchange")
	}
	slots := make([]map[string]any, 0, len(nodes))
	ids := make([]string, 0, len(nodes))
	for _, n := range nodes {
		slots = append(slots, map[string]any{"id": n.ID, "source_text": n.SourceText, "printed_numbers": writtenDigits.FindAllString(n.SourceText, -1), "required_names": n.Names, "implicit_referents": n.Referents, "capacity": n.CharBudgetMax, "kind": n.BubbleSemantics,
			"speaker": n.Speaker, "addressee": n.Addressee, "voice": n.SpeechStyleRule, "first_person": n.FirstPersonRule,
			"honorific": n.RelationHonorific, "rubies": n.RubyPairs, "correction": n.Correction})
		ids = append(ids, n.ID)
	}
	panel, _ := ctx.Value(letteringSceneKey{}).(letteringScene)
	if nodes[0].BubbleSemantics == "floating_sfx" {
		prior = nil
	}
	payload, err := json.Marshal(map[string]any{"target_language": lang, "exchange": exchanges[0], "requested_turns": slots, "glossary": glossary, "preceding_chapter_context": prior, "panel_speech": panel.speech})
	if err != nil {
		return nil, err
	}
	text := map[string]string{"type": "string"}
	ruby := map[string]any{
		"type": "object", "additionalProperties": false,
		"properties": map[string]any{"target_base": text, "target_ruby": text},
		"required":   []string{"target_base", "target_ruby"},
	}
	rubies := map[string]any{"type": "array", "items": ruby}
	if !slices.ContainsFunc(nodes, func(n NodeTranslationRequest) bool { return len(n.RubyPairs) > 0 }) {
		rubies["maxItems"] = 0
	}
	turn := map[string]any{
		"type": "object", "additionalProperties": false,
		"properties": map[string]any{
			"id":                 map[string]any{"type": "string", "enum": ids},
			"target_segments":    map[string]any{"type": "array", "items": text},
			"meaning_in_context": text,
			"rubies":             rubies,
		},
		"required": []string{"id", "meaning_in_context", "target_segments", "rubies"},
	}
	ordered := map[string]any{"type": "array", "items": turn, "minItems": len(nodes), "maxItems": len(nodes)}
	format := map[string]any{
		"type": "json_schema",
		"json_schema": map[string]any{
			"name": "dialogue_script", "strict": true,
			"schema": map[string]any{
				"type": "object", "additionalProperties": false,
				"properties": map[string]any{"turns": ordered}, "required": []string{"turns"},
			},
		},
	}
	prompt := fmt.Sprintf("Write this comic exchange as natural spoken %s. Read exchange in order. Resolve who did what and the scope of names and modifiers before writing. When one speaker evaluates an event and the next adds another event elliptically, express the shared evaluation explicitly in the reply when needed for idiomatic speech. Ground any inherited predicate in this exchange. Keep deliberate interruptions. Use chapter context for established names and voices. Respect each speaker's register, ruby annotations, literal printed digits and text capacity. Return turns in requested_turns order. Each turn contains its original id, the complete spoken line in target_segments and translated rubies. Segments concatenate without spaces. Apply any supplied correction.", lang)
	if isChineseTargetLang(lang) {
		prompt += " 你是漫画对白译者。把 exchange 当成一段完整的对话读懂，按原发言顺序写出自然的中文译文。另一人接话时，要把上文省略的评价落在他正在谈的新事情上。原文没有点明动作主体时，中文也可以省略。每个 target_segments 只写目标语言的台词；只有原文明确提供双关注音时才填 rubies。"
	}
	var sceneJPEG []byte
	raw, _ := ctx.Value(pageImageKey{}).([]byte)
	if nodes[0].BubbleSemantics == "floating_sfx" {
		prompt = fmt.Sprintf("Localize the transcribed lettering in this comic panel into %s. In meaning_in_context identify what the writing conveys in this scene: speech, a sound and its source, or a silent physical movement or sensation. Translate speech as speech. For a silent action use a short target-language expression that conveys that specific motion. For a sound choose idiomatic sound lettering. If multiple instances caption the same repeated action with the same source, use the same target wording. Keep each occurrence at its own id in requested_turns order. Translate only the lettering into target_segments; include rubies only when supplied.", lang)
		if isChineseTargetLang(lang) {
			prompt += " 用中文写 meaning_in_context，先说明画中发生了什么，再写印在画上的中文。在中文里，表现身体动作或状态的漫画效果字可用精短动词。"
		}
		prompt += " Use the printed word and its source_language_sense to determine what kinds of event it denotes. Use panel_speech and the marked position in the picture to choose among those senses. An unrelated gesture elsewhere in the picture cannot change the lexical meaning of the printed word."
		if len(raw) > 0 {
			source, err := decodePageImage(ctx, raw)
			if err != nil {
				return nil, err
			}
			bounds := panel.bounds
			for _, n := range nodes {
				if r, ok := scaleBBox(n.BBox, 1, source.Bounds()); ok {
					bounds = bounds.Union(r.Inset(-max(r.Dx(), r.Dy())))
				}
			}
			bounds = bounds.Intersect(source.Bounds())
			if !bounds.Empty() {
				crop := image.NewRGBA(image.Rect(0, 0, bounds.Dx(), bounds.Dy()))
				draw.Draw(crop, crop.Bounds(), source, bounds.Min, draw.Src)
				labels := slices.Clone(nodes)
				for i, n := range labels {
					if len(n.BBox) == 4 {
						labels[i].BBox = []int{n.BBox[0] - bounds.Min.X, n.BBox[1] - bounds.Min.Y, n.BBox[2], n.BBox[3]}
					}
				}
				sceneJPEG, err = buildSceneOverviewJPEG(crop, labels)
				if err != nil {
					return nil, err
				}
			}
		}
	} else {
		if len(raw) > 0 {
			source, err := decodePageImage(ctx, raw)
			if err != nil {
				return nil, err
			}
			sceneJPEG, err = buildSceneOverviewJPEG(source, nodes)
			if err != nil {
				return nil, err
			}
			prompt += " Read the full original page in panel order. The numbered boxes locate requested_turns in order. Use the depicted actions, expressions and introductions to resolve what each speaker means, including whom they are looking at. Treat the printed source and visible scene as primary evidence when a proposed interpretation conflicts. Preserve uncertainty about anything absent from the page."
		}
		prompt += " For every required_names entry, print the specified target spelling in this turn, retaining titles and grammatical relations."
		prompt += " Interpret the printed source_text using the resolved exchange. When an earlier introduction makes the referent clear, choose appropriate person, group, place or object wording in the target language. Keep a name that was only inferred implicit. Preserve narrative voice for a caption and direct address for speech. In a comparison retain what the speaker contrasts; in a following short response distinguish agreement from a question. Translate repeated or ongoing actions with one natural target-language construction."
		prompt += " In meaning_in_context explicitly restate the full proposition of each speaker, recovering an elliptical predicate from the preceding speaker. Write target_segments from that resolved meaning."
		if len(exchanges[0]) == 1 {
			prompt += " This speaker has one standalone utterance in the panel. A speaker reporting an action is not necessarily the person performing it. When the source leaves the agent unstated, keep the agent unexpressed in the translation wherever the target language permits. Base personal pronouns on this source, not a speaker inferred from another panel."
		}
	}
	var content any = string(payload)
	if len(sceneJPEG) > 0 {
		content = []map[string]any{
			{"type": "text", "text": string(payload)},
			{"type": "image_url", "image_url": map[string]string{"url": "data:image/jpeg;base64," + base64.StdEncoding.EncodeToString(sceneJPEG), "detail": "high"}},
		}
	}
	body, err := b.completeJSON(ctx, prompt, content, format, nodes)
	if err != nil {
		return nil, err
	}
	var script struct {
		Turns []NodeTranslationResult `json:"turns"`
	}
	if err := json.Unmarshal([]byte(extractJSONObject(body)), &script); err != nil {
		return nil, err
	}
	if len(script.Turns) != len(nodes) {
		return nil, fmt.Errorf("dialogue script returned %d of %d turns", len(script.Turns), len(nodes))
	}
	isText := true
	for i := range script.Turns {
		t := &script.Turns[i]
		if t.ID != nodes[i].ID {
			return nil, fmt.Errorf("dialogue turn %d belongs to %q, got %q", i, nodes[i].ID, t.ID)
		}
		t.SourceText, t.IsText, t.TargetText = nodes[i].SourceText, &isText, strings.Join(t.TargetSegments, "")
	}
	return script.Turns, nil
}
