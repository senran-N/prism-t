package store

import (
	"context"
	"database/sql"
	"errors"
	"testing"
)

func TestCharacterWritesStayWithinWork(t *testing.T) {
	s, err := Open(":memory:")
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	ctx := context.Background()
	create := func(title string) (int64, int64) {
		w, err := s.EnsureWork(ctx, title, "ja", "zh-CN", "auto")
		if err != nil {
			t.Fatal(err)
		}
		id, err := s.UpsertCharacter(ctx, Character{WorkID: w.ID, NameRaw: title})
		if err != nil {
			t.Fatal(err)
		}
		return w.ID, id
	}
	work, a := create("A")
	_, b := create("B")
	if _, err := s.UpsertCharacter(ctx, Character{WorkID: work, ID: b, NameRaw: "wrong"}); !errors.Is(err, sql.ErrNoRows) {
		t.Fatalf("foreign character update: %v", err)
	}
	for _, pair := range [][2]int64{{a, b}, {b, a}} {
		rel := CharacterRelation{WorkID: work, FromCharID: pair[0], ToCharID: pair[1], HonorificTarget: "test"}
		if err := s.UpsertRelation(ctx, rel); !errors.Is(err, sql.ErrNoRows) {
			t.Fatalf("foreign relation: %v", err)
		}
		if err := s.UpsertRelationIfAbsent(ctx, rel); err != nil {
			t.Fatal(err)
		}
	}
	if rels, err := s.ListRelations(ctx, work); err != nil || len(rels) != 0 {
		t.Fatalf("cross-work relations: %+v %v", rels, err)
	}
	c, err := s.UpsertCharacter(ctx, Character{WorkID: work, NameRaw: "C"})
	if err != nil {
		t.Fatal(err)
	}
	rel := CharacterRelation{WorkID: work, FromCharID: a, ToCharID: c, HonorificTarget: "manual"}
	if err := s.UpsertRelation(ctx, rel); err != nil {
		t.Fatal(err)
	}
	rel.HonorificTarget = "inferred"
	if err := s.UpsertRelationIfAbsent(ctx, rel); err != nil {
		t.Fatal(err)
	}
	p, err := s.Personas(ctx, work)
	if err != nil || len(p.Characters) != 2 || len(p.Relations) != 1 || p.Glossary == nil {
		t.Fatalf("bad snapshot: %+v %v", p, err)
	}
	canceled, cancel := context.WithCancel(ctx)
	cancel()
	if _, err := s.Personas(canceled, work); !errors.Is(err, context.Canceled) {
		t.Fatalf("lost cancellation: %v", err)
	}
	if rels, err := s.ListRelations(ctx, work); err != nil || len(rels) != 1 || rels[0].HonorificTarget != "manual" {
		t.Fatalf("lost manual edit: %+v %v", rels, err)
	}
}
