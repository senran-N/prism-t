package store

import (
	"context"
	"crypto/rand"
	"database/sql"
	"encoding/binary"
	"math"
	"strings"
)

type WorkPersonas struct {
	Characters []Character         `json:"characters"`
	Relations  []CharacterRelation `json:"relations"`
	Glossary   []GlossaryTerm      `json:"glossary"`
}

type personaReader interface {
	QueryContext(context.Context, string, ...any) (*sql.Rows, error)
}

// One read transaction prevents mixing characters from one revision with
// relations from another when an editor saves or deletes a character.
func (s *Store) Personas(ctx context.Context, workID int64) (WorkPersonas, error) {
	tx, err := s.readDB.BeginTx(ctx, &sql.TxOptions{ReadOnly: true})
	if err != nil {
		return WorkPersonas{}, err
	}
	defer tx.Rollback()
	var p WorkPersonas
	if p.Characters, err = listCharacters(ctx, tx, workID); err != nil {
		return WorkPersonas{}, err
	}
	if p.Relations, err = listRelations(ctx, tx, workID); err != nil {
		return WorkPersonas{}, err
	}
	if p.Glossary, err = listGlossary(ctx, tx, workID); err != nil {
		return WorkPersonas{}, err
	}
	return p, tx.Commit()
}

func (s *Store) ListCharacters(ctx context.Context, workID int64) ([]Character, error) {
	return listCharacters(ctx, s.readDB, workID)
}

func listCharacters(ctx context.Context, db personaReader, workID int64) ([]Character, error) {
	rows, err := db.QueryContext(ctx, `
		SELECT id, work_id, cluster_key, name_raw, name_target, first_person, speech_style, appearance_blob
		FROM characters WHERE work_id = ? ORDER BY id ASC
	`, workID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]Character, 0)
	for rows.Next() {
		var c Character
		var blob []byte
		if err := rows.Scan(&c.ID, &c.WorkID, &c.ClusterKey, &c.NameRaw, &c.NameTarget, &c.FirstPerson, &c.SpeechStyle, &blob); err != nil {
			return nil, err
		}
		if len(blob) >= 4 && len(blob)%4 == 0 {
			dim := len(blob) / 4
			c.Appearance = make([]float32, dim)
			for k := 0; k < dim; k++ {
				c.Appearance[k] = math.Float32frombits(binary.LittleEndian.Uint32(blob[k*4 : (k+1)*4]))
			}
		}
		out = append(out, c)
	}
	return out, rows.Err()
}

func (s *Store) UpsertCharacter(ctx context.Context, c Character) (int64, error) {
	if c.ID > 0 {
		res, err := s.db.ExecContext(ctx, `
			UPDATE characters SET name_raw = ?, name_target = ?, first_person = ?, speech_style = ?
			WHERE id = ? AND work_id = ?
		`, c.NameRaw, c.NameTarget, c.FirstPerson, c.SpeechStyle, c.ID, c.WorkID)
		if err := requireMatch(res, err); err != nil {
			return 0, err
		}
		return c.ID, nil
	}
	if c.ClusterKey == "" {
		c.ClusterKey = "manual_" + rand.Text()
	}
	res, err := s.db.ExecContext(ctx, `
		INSERT INTO characters(work_id, cluster_key, name_raw, name_target, first_person, speech_style)
		VALUES(?, ?, ?, ?, ?, ?)
	`, c.WorkID, c.ClusterKey, c.NameRaw, c.NameTarget, c.FirstPerson, c.SpeechStyle)
	if err != nil {
		return 0, err
	}
	return res.LastInsertId()
}

func (s *Store) DeleteCharacter(ctx context.Context, workID, charID int64) error {
	res, err := s.db.ExecContext(ctx, `DELETE FROM characters WHERE id = ? AND work_id = ?`, charID, workID)
	return requireMatch(res, err)
}

func (s *Store) UpsertGlossaryTerm(ctx context.Context, t GlossaryTerm) error {
	_, err := s.db.ExecContext(ctx, `
		INSERT INTO glossary_terms(work_id, source_term, target_term, ruby_override, notes)
		VALUES(?, ?, ?, ?, ?)
		ON CONFLICT(work_id, source_term) DO UPDATE SET
			target_term = excluded.target_term,
			ruby_override = excluded.ruby_override,
			notes = excluded.notes
	`, t.WorkID, t.SourceTerm, t.TargetTerm, t.RubyOverride, t.Notes)
	return err
}

func (s *Store) DeleteGlossaryTerm(ctx context.Context, workID, termID int64) error {
	res, err := s.db.ExecContext(ctx, `DELETE FROM glossary_terms WHERE id = ? AND work_id = ?`, termID, workID)
	return requireMatch(res, err)
}

// ImportGlossaryTerms atomically upserts terms for workID, optionally clearing existing terms first when replace is true.
func (s *Store) ImportGlossaryTerms(ctx context.Context, workID int64, terms []GlossaryTerm, replace bool) (int, error) {
	tx, err := s.db.BeginTx(ctx, nil)
	if err != nil {
		return 0, err
	}
	defer func() { _ = tx.Rollback() }()
	if replace {
		if _, err := tx.ExecContext(ctx, `DELETE FROM glossary_terms WHERE work_id = ?`, workID); err != nil {
			return 0, err
		}
	}
	stmt, err := tx.PrepareContext(ctx, `
		INSERT INTO glossary_terms(work_id, source_term, target_term, ruby_override, notes)
		VALUES(?, ?, ?, ?, ?)
		ON CONFLICT(work_id, source_term) DO UPDATE SET
			target_term = excluded.target_term,
			ruby_override = excluded.ruby_override,
			notes = excluded.notes
	`)
	if err != nil {
		return 0, err
	}
	defer stmt.Close()
	imported := 0
	for _, t := range terms {
		src := strings.TrimSpace(t.SourceTerm)
		tgt := strings.TrimSpace(t.TargetTerm)
		if src == "" || tgt == "" {
			continue
		}
		if _, err := stmt.ExecContext(ctx, workID, src, tgt, strings.TrimSpace(t.RubyOverride), strings.TrimSpace(t.Notes)); err != nil {
			return 0, err
		}
		imported++
	}
	if err := tx.Commit(); err != nil {
		return 0, err
	}
	return imported, nil
}

// InsertAutoGlossaryTermIfAbsent records an automatically discovered term only
// when no manual or previously recorded glossary entry exists for SourceTerm.
func (s *Store) InsertAutoGlossaryTermIfAbsent(ctx context.Context, t GlossaryTerm) error {
	if strings.TrimSpace(t.SourceTerm) == "" || strings.TrimSpace(t.TargetTerm) == "" {
		return nil
	}
	_, err := s.db.ExecContext(ctx, `
		INSERT OR IGNORE INTO glossary_terms(work_id, source_term, target_term, ruby_override, notes)
		VALUES(?, ?, ?, ?, ?)
	`, t.WorkID, t.SourceTerm, t.TargetTerm, t.RubyOverride, t.Notes)
	return err
}

func (s *Store) ListGlossary(ctx context.Context, workID int64) ([]GlossaryTerm, error) {
	return listGlossary(ctx, s.readDB, workID)
}

func listGlossary(ctx context.Context, db personaReader, workID int64) ([]GlossaryTerm, error) {
	rows, err := db.QueryContext(ctx, `
		SELECT id, work_id, source_term, target_term, ruby_override, notes
		FROM glossary_terms WHERE work_id = ? ORDER BY length(source_term) DESC, id ASC
	`, workID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]GlossaryTerm, 0)
	for rows.Next() {
		var g GlossaryTerm
		if err := rows.Scan(&g.ID, &g.WorkID, &g.SourceTerm, &g.TargetTerm, &g.RubyOverride, &g.Notes); err != nil {
			return nil, err
		}
		out = append(out, g)
	}
	return out, rows.Err()
}

// Both endpoints must belong to the work. SQLite's individual foreign keys only
// check that each ID exists. Check ownership in the same statement as the write.
const insertRelation = `
 INSERT INTO character_relations(work_id, from_char_id, to_char_id, honorific_target, register_note)
 SELECT a.work_id, a.id, b.id, ?, ?
 FROM characters AS a JOIN characters AS b ON a.work_id = b.work_id
 WHERE a.work_id = ? AND a.id = ? AND b.id = ?
 ON CONFLICT(work_id, from_char_id, to_char_id) `

func (s *Store) UpsertRelation(ctx context.Context, r CharacterRelation) error {
	res, err := s.db.ExecContext(ctx, insertRelation+`DO UPDATE SET
     honorific_target = excluded.honorific_target, register_note = excluded.register_note`,
		r.HonorificTarget, r.RegisterNote, r.WorkID, r.FromCharID, r.ToCharID)
	return requireMatch(res, err)
}

func (s *Store) DeleteRelation(ctx context.Context, workID, fromCharID, toCharID int64) error {
	res, err := s.db.ExecContext(ctx, `
		DELETE FROM character_relations
		WHERE work_id = ? AND from_char_id = ? AND to_char_id = ?
	`, workID, fromCharID, toCharID)
	return requireMatch(res, err)
}

// UpsertRelationIfAbsent records an automatically inferred character relation without
// overwriting a user-edited or previously established relation.
func (s *Store) UpsertRelationIfAbsent(ctx context.Context, r CharacterRelation) error {
	if r.FromCharID <= 0 || r.ToCharID <= 0 || r.FromCharID == r.ToCharID {
		return nil
	}
	if strings.TrimSpace(r.HonorificTarget) == "" && strings.TrimSpace(r.RegisterNote) == "" {
		return nil
	}
	_, err := s.db.ExecContext(ctx, insertRelation+"DO NOTHING", strings.TrimSpace(r.HonorificTarget), strings.TrimSpace(r.RegisterNote), r.WorkID, r.FromCharID, r.ToCharID)
	return err
}

func (s *Store) ListRelations(ctx context.Context, workID int64) ([]CharacterRelation, error) {
	return listRelations(ctx, s.readDB, workID)
}

func listRelations(ctx context.Context, db personaReader, workID int64) ([]CharacterRelation, error) {
	rows, err := db.QueryContext(ctx, `
		SELECT work_id, from_char_id, to_char_id, honorific_target, register_note
		FROM character_relations WHERE work_id = ?
	`, workID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]CharacterRelation, 0)
	for rows.Next() {
		var r CharacterRelation
		if err := rows.Scan(&r.WorkID, &r.FromCharID, &r.ToCharID, &r.HonorificTarget, &r.RegisterNote); err != nil {
			return nil, err
		}
		out = append(out, r)
	}
	return out, rows.Err()
}
