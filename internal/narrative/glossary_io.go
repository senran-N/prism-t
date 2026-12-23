package narrative

import (
	"bytes"
	"encoding/csv"
	"encoding/json"
	"fmt"
	"io"
	"strings"

	"prism-t/internal/store"
)

// NormalizeGlossaryFormat validates and normalizes a glossary serialization format (json, csv, tsv).
func NormalizeGlossaryFormat(raw string) (string, error) {
	f := strings.ToLower(strings.TrimSpace(raw))
	if f == "" {
		return "json", nil
	}
	switch f {
	case "json", "csv", "tsv":
		return f, nil
	default:
		return "", fmt.Errorf("unsupported glossary format %q (valid: json, csv, tsv)", raw)
	}
}

// ExportGlossary serializes glossary terms to json, csv, or tsv.
func ExportGlossary(terms []store.GlossaryTerm, format string) ([]byte, string, error) {
	norm, err := NormalizeGlossaryFormat(format)
	if err != nil {
		return nil, "", err
	}
	switch norm {
	case "json":
		if terms == nil {
			terms = []store.GlossaryTerm{}
		}
		data, err := json.MarshalIndent(terms, "", "  ")
		if err != nil {
			return nil, "", err
		}
		return append(data, '\n'), "application/json; charset=utf-8", nil
	case "csv", "tsv":
		var buf bytes.Buffer
		w := csv.NewWriter(&buf)
		contentType := "text/csv; charset=utf-8"
		if norm == "tsv" {
			w.Comma = '\t'
			contentType = "text/tab-separated-values; charset=utf-8"
		}
		if err := w.Write([]string{"source_term", "target_term", "ruby_override", "notes"}); err != nil {
			return nil, "", err
		}
		for _, t := range terms {
			if err := w.Write([]string{t.SourceTerm, t.TargetTerm, t.RubyOverride, t.Notes}); err != nil {
				return nil, "", err
			}
		}
		w.Flush()
		if err := w.Error(); err != nil {
			return nil, "", err
		}
		return buf.Bytes(), contentType, nil
	default:
		return nil, "", fmt.Errorf("unsupported glossary format %q", format)
	}
}

// ParseGlossary parses glossary terms from json, csv, or tsv input.
// Deduplicates by trimmed source_term (last entry wins) and rejects rows with empty source or target.
func ParseGlossary(raw []byte, format string) ([]store.GlossaryTerm, error) {
	norm, err := NormalizeGlossaryFormat(format)
	if err != nil {
		return nil, err
	}
	trimmed := bytes.TrimSpace(bytes.TrimPrefix(raw, []byte{0xEF, 0xBB, 0xBF}))
	if len(trimmed) == 0 {
		return []store.GlossaryTerm{}, nil
	}

	var parsed []store.GlossaryTerm
	switch norm {
	case "json":
		// Support both bare JSON array `[...]` and wrapper object `{"terms":[...]}`.
		if bytes.HasPrefix(trimmed, []byte("{")) {
			var wrapper struct {
				Terms []store.GlossaryTerm `json:"terms"`
			}
			if err := json.Unmarshal(trimmed, &wrapper); err != nil {
				return nil, fmt.Errorf("parse glossary JSON: %w", err)
			}
			parsed = wrapper.Terms
		} else {
			if err := json.Unmarshal(trimmed, &parsed); err != nil {
				return nil, fmt.Errorf("parse glossary JSON: %w", err)
			}
		}
	case "csv", "tsv":
		r := csv.NewReader(bytes.NewReader(trimmed))
		if norm == "tsv" {
			r.Comma = '\t'
		}
		r.FieldsPerRecord = -1
		r.TrimLeadingSpace = norm == "csv"
		rowIdx := 0
		colSource, colTarget, colRuby, colNotes := 0, 1, 2, 3
		for {
			rec, err := r.Read()
			if err == io.EOF {
				break
			}
			if err != nil {
				return nil, fmt.Errorf("parse glossary %s row %d: %w", norm, rowIdx+1, err)
			}
			if rowIdx == 0 && isGlossaryHeaderRow(rec) {
				colSource, colTarget, colRuby, colNotes = mapGlossaryHeaderColumns(rec)
				rowIdx++
				continue
			}
			rowIdx++
			if len(rec) < 2 {
				continue
			}
			getCol := func(idx int) string {
				if idx >= 0 && idx < len(rec) {
					return strings.TrimSpace(rec[idx])
				}
				return ""
			}
			parsed = append(parsed, store.GlossaryTerm{
				SourceTerm:   getCol(colSource),
				TargetTerm:   getCol(colTarget),
				RubyOverride: getCol(colRuby),
				Notes:        getCol(colNotes),
			})
		}
	}

	// Normalize, validate, and deduplicate by source_term preserving order.
	indexBySource := make(map[string]int, len(parsed))
	out := make([]store.GlossaryTerm, 0, len(parsed))
	for i, t := range parsed {
		t.SourceTerm = strings.TrimSpace(t.SourceTerm)
		t.TargetTerm = strings.TrimSpace(t.TargetTerm)
		t.RubyOverride = strings.TrimSpace(t.RubyOverride)
		t.Notes = strings.TrimSpace(t.Notes)
		if t.SourceTerm == "" || t.TargetTerm == "" {
			return nil, fmt.Errorf("glossary entry %d requires non-empty source_term and target_term", i+1)
		}
		if prevIdx, exists := indexBySource[t.SourceTerm]; exists {
			out[prevIdx] = t
		} else {
			indexBySource[t.SourceTerm] = len(out)
			out = append(out, t)
		}
	}
	return out, nil
}

func isGlossaryHeaderRow(rec []string) bool {
	if len(rec) < 2 {
		return false
	}
	c0 := strings.ToLower(strings.TrimSpace(rec[0]))
	c1 := strings.ToLower(strings.TrimSpace(rec[1]))
	return (c0 == "source_term" || c0 == "source") && (c1 == "target_term" || c1 == "target")
}

func mapGlossaryHeaderColumns(rec []string) (src, tgt, ruby, notes int) {
	src, tgt, ruby, notes = 0, 1, -1, -1
	for i, h := range rec {
		switch strings.ToLower(strings.TrimSpace(h)) {
		case "source_term", "source":
			src = i
		case "target_term", "target":
			tgt = i
		case "ruby_override", "ruby":
			ruby = i
		case "notes", "note":
			notes = i
		}
	}
	return src, tgt, ruby, notes
}
