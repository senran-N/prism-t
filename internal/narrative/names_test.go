package narrative

import (
	"context"
	"testing"

	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/store"
)

func TestNameBindingsAreGroundedAndGlossaryWins(t *testing.T) {
	lines := []nameEvidence{{ID: "intro", Source: "ミロとレナのギルドが勝った。"}, {ID: "aside", Source: "本人のほうが若い。"}}
	names := groundNames([]dom.NameBinding{
		{Source: "ミロ", Target: "wrong", Nodes: []string{"intro", "aside", "absent"}, References: []string{"aside", "intro", "absent"}, Kind: "person"},
		{Source: "レナのギルド", Target: "虚构公会", Nodes: []string{"intro"}, Kind: "group"},
		{Source: "ミロとレナのギルド", Target: "两人的公会", Nodes: []string{"intro"}, Kind: "group"},
		{Source: "not present", Target: "幽灵", Nodes: []string{"intro"}},
	}, lines, []store.GlossaryTerm{{SourceTerm: "ミロ", TargetTerm: "米洛"}}, []dom.NameBinding{{Source: "ミロ", Target: "旧译"}})
	if len(names) != 1 || names[0].Target != "米洛" || len(names[0].Nodes) != 1 || len(names[0].References) != 1 {
		t.Fatalf("unexpected evidence: %+v", names)
	}
	page := []NodeTranslationRequest{{ID: "intro"}, {ID: "aside"}}
	bindNames(page, names)
	if nameIssue(page[0], "有人赢了。") == "" || nameIssue(page[0], "米洛赢了。") != "" {
		t.Fatal("explicit name was not preserved")
	}
	if len(page[1].Referents) != 1 || nameIssue(page[1], "本人更年轻。") != "" {
		t.Fatal("implicit reference became mandatory printed text")
	}
}

func TestTranslationRewritesLostPrintedName(t *testing.T) {
	const source = "ミロが来た"
	backend := &responseBackend{responses: [][]NodeTranslationResult{
		{{ID: "arrival", SourceText: source, TargetText: "他来了。"}},
		{{ID: "arrival", SourceText: source, TargetText: "米洛来了。"}},
	}}
	req := NodeTranslationRequest{ID: "arrival", SourceText: source, SourceTextLocked: true,
		Names: []dom.NameBinding{{Source: "ミロ", Target: "米洛"}}}
	c := NewCompilerWithBackend(config.Config{}, backend)
	got, err := c.translateComplete(context.Background(), "zh-CN", nil, nil, []NodeTranslationRequest{req})
	if err != nil || backend.calls != 2 || len(got) != 1 || got[0].TargetText != "米洛来了。" {
		t.Fatalf("name repair: result=%v calls=%d err=%v", got, backend.calls, err)
	}
}
