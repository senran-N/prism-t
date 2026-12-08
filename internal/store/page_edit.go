package store

import (
	"context"
	"database/sql"
	"errors"
	"sync"
)

var ErrPageConflict = errors.New("the page changed; reload it before submitting your edits")

// A pre-existing page starts at revision zero. Its first update creates the
// counter, including updates made by older daemon versions.
const pageRevisionSQL = "COALESCE((SELECT revision FROM page_revisions WHERE page_id=pages.id),0)"

type pageEdit struct {
	mu       sync.Mutex
	id       int64
	revision string
}
type pageEditKey struct{}

// WithPageEdit scopes reads, checkpoints and the final render of one editor
// command to the version it loaded. An empty base starts at the current version.
func WithPageEdit(ctx context.Context, pageID int64, base string) context.Context {
	return context.WithValue(ctx, pageEditKey{}, &pageEdit{id: pageID, revision: base})
}

func (e *pageEdit) check(pageID int64, revision string) error {
	if e.id != pageID || (e.revision != "" && e.revision != revision) {
		return ErrPageConflict
	}
	e.revision = revision
	return nil
}

func (s *Store) writePage(ctx context.Context, pageID int64, write func(*sql.Tx) error) error {
	edit, _ := ctx.Value(pageEditKey{}).(*pageEdit)
	if edit != nil {
		edit.mu.Lock()
		defer edit.mu.Unlock()
	}
	tx, err := s.db.BeginTx(ctx, nil)
	if err != nil {
		return err
	}
	defer tx.Rollback()
	var revision string
	const readVersion = "SELECT " + pageRevisionSQL + " FROM pages WHERE id=?"
	if edit != nil {
		if err := tx.QueryRowContext(ctx, readVersion, pageID).Scan(&revision); err != nil {
			return err
		}
		if err := edit.check(pageID, revision); err != nil {
			return err
		}
	}
	if err := write(tx); err != nil {
		return err
	}
	if edit != nil {
		if err := tx.QueryRowContext(ctx, readVersion, pageID).Scan(&revision); err != nil {
			return err
		}
	}
	if err := tx.Commit(); err != nil {
		return err
	}
	if edit != nil {
		edit.revision = revision
	}
	return nil
}
