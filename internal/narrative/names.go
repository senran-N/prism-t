package narrative

import (
	"context"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"slices"
	"strings"
	"unicode"

	"prism-t/internal/dom"
	"prism-t/internal/store"
)

type nameEvidence struct {
	ID     string `json:"id"`
	Source string `json:"source"`
	Panel  *int   `json:"panel,omitempty"`
}

// A script run selects pages for the lexical pass, never the names themselves.
// The model must distinguish personal names from ordinary loanwords and sounds.
func possibleForeignName(text string) bool {
	kana, latin := 0, 0
	for _, r := range text {
		switch {
		case unicode.Is(unicode.Katakana, r):
			kana++
			latin = 0
		case unicode.Is(unicode.Latin, r):
			latin++
			kana = 0
		case r == 'ー' || r == '\n':
			continue
		default:
			kana, latin = 0, 0
		}
		if kana >= 2 || latin >= 2 {
			return true
		}
	}
	return false
}

func (c *Compiler) pageNames(ctx context.Context, st *store.Store, workID int64, chapter string, index int, lang string, page []NodeTranslationRequest, glossary []store.GlossaryTerm, turns []store.DialogueTurn) ([]dom.NameBinding, error) {
	b, ok := c.backend.(*OpenAICompatibleBackend)
	if !ok || !isChineseTargetLang(lang) {
		return nil, nil
	}
	history, err := st.PreviousNameSpellings(ctx, workID, chapter, index, lang)
	if err != nil {
		return nil, err
	}
	var lines []nameEvidence
	identify := false
	for _, n := range page {
		if n.DraftIsText != nil && !*n.DraftIsText || strings.TrimSpace(n.SourceText) == "" || n.BubbleSemantics == "floating_sfx" {
			continue
		}
		lines = append(lines, nameEvidence{n.ID, n.SourceText, n.PanelIndex})
		identify = identify || possibleForeignName(n.SourceText) || len(n.RubyPairs) > 0
	}
	applies := func(term string) bool {
		return slices.ContainsFunc(lines, func(l nameEvidence) bool { return dom.ContainsName(l.Source, term) })
	}
	history = slices.DeleteFunc(history, func(n dom.NameBinding) bool { return !applies(n.Source) })
	terms := slices.DeleteFunc(slices.Clone(glossary), func(g store.GlossaryTerm) bool { return !applies(g.SourceTerm) })
	if len(lines) == 0 || (!identify && len(history) == 0 && len(terms) == 0) {
		return nil, nil
	}
	limit := c.cfg.LLMBatchSize
	if limit <= 0 {
		limit = len(lines)
	}
	var proposed []dom.NameBinding
	priorPages := history
	for start := 0; start < len(lines); {
		end := min(start+limit, len(lines))
		found, err := b.identifyNames(ctx, lang, lines[start:end], terms, history, turns)
		if errors.Is(err, errTranslationBatchLimit) && end-start > 1 {
			limit = (end - start) / 2
			continue
		}
		if err != nil {
			return nil, err
		}
		proposed = append(proposed, found...)
		history = append(history, found...)
		start = end
	}
	return groundNames(proposed, lines, terms, priorPages), nil
}

func (b *OpenAICompatibleBackend) identifyNames(ctx context.Context, lang string, lines []nameEvidence, terms []store.GlossaryTerm, history []dom.NameBinding, turns []store.DialogueTurn) ([]dom.NameBinding, error) {
	input, err := json.Marshal(map[string]any{"target_language": lang, "page": lines, "previous_spellings": history, "work_glossary": terms, "previous_dialogue": turns})
	if err != nil {
		return nil, err
	}
	key := fmt.Sprintf("names:%x", sha256.Sum256(input))
	cp, _ := ctx.Value(translationCheckpointKey{}).(*translationCheckpoint)
	var names []dom.NameBinding
	if cp != nil && cp.progress.Results[key] != nil {
		err := json.Unmarshal(cp.progress.Results[key], &names)
		return names, err
	}
	text := map[string]string{"type": "string"}
	mention := map[string]any{
		"type": "object", "additionalProperties": false,
		"properties": map[string]any{"source": text, "target": text, "nodes": map[string]any{"type": "array", "items": text},
			"kind":       map[string]any{"type": "string", "enum": []string{"person", "group", "place"}},
			"references": map[string]any{"type": "array", "items": text}},
		"required": []string{"source", "target", "nodes", "kind", "references"},
	}
	format := map[string]any{"type": "json_schema", "json_schema": map[string]any{"name": "comic_proper_names", "strict": true, "schema": map[string]any{
		"type": "object", "additionalProperties": false, "properties": map[string]any{"names": map[string]any{"type": "array", "items": mention}}, "required": []string{"names"},
	}}}
	prompt := "You are the name editor for the requested Chinese localization. Identify explicit names of people, named teams, guilds and places. Return their exact source spelling, one print-ready target spelling and the IDs where that very entity is explicitly named. Exclude generic ranks, descriptions, ordinary loanwords, unnamed groups and sound effects. Separate an adjacent title or honorific from the name unless it is part of an approved glossary entry. Respect the work glossary first, then an established complete spelling. For a newly invented foreign personal name, preserve the identity and the sound of the ENTIRE name in Chinese, even if part of it resembles a common word. Use original Chinese characters for Japanese surnames originally written with kanji, localized for the target script. Preserve meaningful short vs full forms and consistent components. Reject incomplete renderings and common-noun substitutions for personal names. Keep an explicitly named event distinct from the person or group it describes. Return an empty list if there are no names."
	prompt += " Read the source syntax before selecting name spans. A group belonging to two named people is a description: register the two people's individual name spans and leave the possessive, conjunction and common noun to the sentence translator. For familiar real names use the established Chinese form of each component; do not invent original kanji or an unspecified written given name from kana. In references list only other IDs where the source unmistakably refers back to this entity using a pronoun, an elliptical noun phrase or comparison. Consider the preceding introduction and the next speaker's response. Shared location or panel alone is insufficient. Leave the list empty when the referent is uncertain."
	body, err := b.completeJSON(ctx, prompt, string(input), format, lines)
	if err != nil {
		return nil, err
	}
	var reply struct {
		Names *[]dom.NameBinding `json:"names"`
	}
	if err := json.Unmarshal([]byte(extractJSONObject(body)), &reply); err != nil {
		return nil, err
	}
	if reply.Names == nil {
		return nil, fmt.Errorf("name editor did not return a names list")
	}
	names = groundNames(*reply.Names, lines, terms, history)
	if cp != nil {
		encoded, err := json.Marshal(names)
		if err != nil {
			return nil, err
		}
		cp.progress.Results[key] = encoded
		if err := cp.save(); err != nil {
			return nil, err
		}
	}
	return names, nil
}

func groundNames(proposed []dom.NameBinding, lines []nameEvidence, glossary []store.GlossaryTerm, previous []dom.NameBinding) []dom.NameBinding {
	canonical := make(map[string]string)
	for _, n := range previous {
		canonical[n.Source] = n.Target
	}
	for _, g := range glossary {
		if strings.TrimSpace(g.TargetTerm) != "" {
			canonical[g.SourceTerm] = g.TargetTerm
		}
	}
	var out []dom.NameBinding
	for _, n := range proposed {
		n.Source, n.Target = strings.TrimSpace(n.Source), strings.TrimSpace(n.Target)
		if target := canonical[n.Source]; target != "" {
			n.Target = target
		}
		if n.Source == "" || n.Target == "" {
			continue
		}
		var owners []string
		for _, l := range lines {
			// An unestablished possessive nested inside a coordination does not
			// establish an organization name. Let the dialogue translator resolve
			// the ownership instead of freezing one possible parse in the glossary.
			ownersPhrase, _, possessive := strings.Cut(n.Source, "の")
			if n.Kind == "group" && canonical[n.Source] == "" && possessive &&
				(strings.Contains(ownersPhrase, "と") || dom.ContainsName(l.Source, "と"+n.Source)) {
				continue
			}
			if slices.Contains(n.Nodes, l.ID) && dom.ContainsName(l.Source, n.Source) {
				owners = append(owners, l.ID)
			}
		}
		if len(owners) == 0 {
			continue
		}
		var references []string
		for _, l := range lines {
			if slices.Contains(n.References, l.ID) && !slices.Contains(owners, l.ID) {
				references = append(references, l.ID)
			}
		}
		canonical[n.Source] = n.Target
		i := slices.IndexFunc(out, func(other dom.NameBinding) bool { return other.Source == n.Source })
		if i < 0 {
			out = append(out, dom.NameBinding{Source: n.Source, Target: n.Target, Nodes: owners, Kind: n.Kind, References: references})
			continue
		}
		for _, id := range owners {
			if !slices.Contains(out[i].Nodes, id) {
				out[i].Nodes = append(out[i].Nodes, id)
			}
		}
		for _, id := range references {
			if !slices.Contains(out[i].References, id) {
				out[i].References = append(out[i].References, id)
			}
		}
	}
	return out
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
