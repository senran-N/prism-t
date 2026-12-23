package narrative

import (
	"strings"
	"testing"

	"prism-t/internal/store"
)

func TestGlossaryExportAndParseRoundTrips(t *testing.T) {
	terms := []store.GlossaryTerm{
		{SourceTerm: "黒崎一護", TargetTerm: "黑崎一护", RubyOverride: "草莓", Notes: "主角"},
		{SourceTerm: "斬魄刀", TargetTerm: "斩魄刀", Notes: "武器,含逗号"},
	}

	for _, format := range []string{"json", "csv", "tsv"} {
		data, ct, err := ExportGlossary(terms, format)
		if err != nil {
			t.Fatalf("ExportGlossary(%s) error: %v", format, err)
		}
		if ct == "" {
			t.Fatalf("ExportGlossary(%s) returned empty content-type", format)
		}
		parsed, err := ParseGlossary(data, format)
		if err != nil {
			t.Fatalf("ParseGlossary(%s) error: %v", format, err)
		}
		if len(parsed) != len(terms) {
			t.Fatalf("format %s: expected %d terms, got %d", format, len(terms), len(parsed))
		}
		for i := range terms {
			if parsed[i].SourceTerm != terms[i].SourceTerm ||
				parsed[i].TargetTerm != terms[i].TargetTerm ||
				parsed[i].RubyOverride != terms[i].RubyOverride ||
				parsed[i].Notes != terms[i].Notes {
				t.Fatalf("format %s term %d mismatch: got %+v want %+v", format, i, parsed[i], terms[i])
			}
		}
	}
}

func TestParseGlossaryWrapperBOMDedupAndValidation(t *testing.T) {
	// UTF-8 BOM + wrapper object + duplicate source_term (last wins)
	rawJSON := append([]byte{0xEF, 0xBB, 0xBF}, []byte(`{
		"terms": [
			{"source_term": "桜", "target_term": "樱花"},
			{"source_term": " 桜 ", "target_term": "小樱", "notes": "人名"}
		]
	}`)...)
	got, err := ParseGlossary(rawJSON, "json")
	if err != nil {
		t.Fatalf("ParseGlossary wrapper JSON failed: %v", err)
	}
	if len(got) != 1 || got[0].SourceTerm != "桜" || got[0].TargetTerm != "小樱" || got[0].Notes != "人名" {
		t.Fatalf("unexpected deduped glossary: %+v", got)
	}

	// CSV with custom header order
	rawCSV := "source,target,notes,ruby\n魔法,Magic,Spell,Mahou\n"
	gotCSV, err := ParseGlossary([]byte(rawCSV), "csv")
	if err != nil {
		t.Fatalf("ParseGlossary CSV failed: %v", err)
	}
	if len(gotCSV) != 1 || gotCSV[0].RubyOverride != "Mahou" || gotCSV[0].Notes != "Spell" {
		t.Fatalf("unexpected CSV header mapping: %+v", gotCSV)
	}

	// Reject missing target_term
	if _, err := ParseGlossary([]byte(`[{"source_term":"X","target_term":""}]`), "json"); err == nil {
		t.Fatal("expected error for empty target_term")
	}

	// Reject unsupported format
	if _, err := NormalizeGlossaryFormat("xml"); err == nil || !strings.Contains(err.Error(), "unsupported") {
		t.Fatalf("expected unsupported format error, got %v", err)
	}
}
