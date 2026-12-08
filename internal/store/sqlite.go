package store

import (
	"context"
	"database/sql"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode"
	"unicode/utf8"

	"github.com/zeebo/blake3"
	_ "modernc.org/sqlite"

	"prism-t/internal/archive"
	"prism-t/internal/dom"
)

const SchemaVersion = 1

const blobRefPrefix = "@blob:"

var ErrPageNotReviewable = errors.New("page needs a completed translation and rendered composite before review")

type Store struct {
	db          *sql.DB
	readDB      *sql.DB
	speakerMu   sync.Mutex
	syncedWorks sync.Map
}

type Work struct {
	ID            int64  `json:"id"`
	Title         string `json:"title"`
	SourceLang    string `json:"source_lang"`
	TargetLang    string `json:"target_lang"`
	FormatProfile string `json:"format_profile"`
	PageCount     int    `json:"page_count"`
	ReviewCount   int    `json:"review_count"`
	ReviewedCount int    `json:"reviewed_count"`
	ChapterCount  int    `json:"chapter_count"`
	CoverPageID   int64  `json:"cover_page_id"`
	UpdatedAt     string `json:"updated_at"`
	CreatedAt     string `json:"created_at"`
}

type ComicSource struct {
	ID             int64             `json:"id"`
	Name           string            `json:"name"`
	Kind           string            `json:"kind"`
	BaseURL        string            `json:"base_url"`
	Headers        map[string]string `json:"headers,omitempty"`
	DefaultProfile string            `json:"default_profile"`
	CreatedAt      string            `json:"created_at"`
}

type Character struct {
	ID          int64     `json:"id"`
	WorkID      int64     `json:"work_id"`
	ClusterKey  string    `json:"cluster_key"`
	NameRaw     string    `json:"name_raw"`
	NameTarget  string    `json:"name_target"`
	FirstPerson string    `json:"first_person"`
	SpeechStyle string    `json:"speech_style"`
	Appearance  []float32 `json:"-"`
}

type CharacterRelation struct {
	WorkID          int64  `json:"work_id"`
	FromCharID      int64  `json:"from_char_id"`
	ToCharID        int64  `json:"to_char_id"`
	HonorificTarget string `json:"honorific_target"`
	RegisterNote    string `json:"register_note"`
}

type GlossaryTerm struct {
	ID           int64  `json:"id"`
	WorkID       int64  `json:"work_id"`
	SourceTerm   string `json:"source_term"`
	TargetTerm   string `json:"target_term"`
	RubyOverride string `json:"ruby_override"`
	Notes        string `json:"notes"`
}

type PageSummary struct {
	ID                    int64   `json:"id"`
	WorkID                int64   `json:"work_id"`
	ChapterTitle          string  `json:"chapter_title"`
	PageIndex             int     `json:"page_index"`
	Filename              string  `json:"filename"`
	Width                 int     `json:"width"`
	Height                int     `json:"height"`
	FormatProfile         string  `json:"format_profile"`
	Status                string  `json:"status"`
	NeedsReview           bool    `json:"needs_review"`
	TotalNodes            int     `json:"total_nodes"`
	BitExactUnmaskedRatio float64 `json:"bit_exact_unmasked_ratio"`
	UpdatedAt             string  `json:"updated_at"`
}

type PageRecord struct {
	Revision     string
	Summary      PageSummary
	Blake3Hash   string
	DOM          dom.PageDOM
	RawPNG       []byte
	CompositePNG []byte
}

func (p PageRecord) HasExportableComposite() bool {
	if len(p.CompositePNG) == 0 {
		return false
	}
	if p.Summary.Status == "analyzed" {
		return p.DOM.TranslationProgress == nil && p.DOM.RecognitionProgress == nil
	}
	return p.HasCompletedTranslation()
}

func (p PageRecord) HasCompletedTranslation() bool {
	if (p.Summary.Status != "translated" && p.Summary.Status != "reviewed") || p.DOM.TranslationProgress != nil {
		return false
	}
	// Older versions allowed review of a clean preview even before the first
	// checkpoint. A completed rendering can legitimately contain erased lettering.
	return p.DOM.Metrics.RenderMs > 0 || allTargetsResolved(p.DOM)
}

func allTargetsResolved(page dom.PageDOM) bool {
	for _, node := range page.Nodes {
		if !node.KeepOriginal && strings.TrimSpace(node.TargetText) == "" {
			return false
		}
	}
	return true
}

type Stats struct {
	Works        int `json:"works"`
	Pages        int `json:"pages"`
	NeedsReview  int `json:"needs_review"`
	Characters   int `json:"characters"`
	GlossarySize int `json:"glossary_size"`
}

func Open(dbPath string) (*Store, error) {
	isMem := dbPath == ":memory:" || strings.Contains(dbPath, ":memory:") || strings.Contains(dbPath, "mode=memory")
	if !isMem {
		if err := os.MkdirAll(filepath.Dir(dbPath), 0o755); err != nil {
			return nil, fmt.Errorf("mkdir db dir: %w", err)
		}
	}
	var dsn string
	if isMem {
		dsn = dbPath
		if !strings.HasPrefix(dsn, "file:") {
			dsn = "file:" + dsn
		}
		sep := "?"
		if strings.Contains(dsn, "?") {
			sep = "&"
		}
		dsn += sep + "_pragma=foreign_keys(1)&_pragma=busy_timeout(5000)"
	} else {
		dsn = fmt.Sprintf("file:%s?_pragma=journal_mode(WAL)&_pragma=synchronous(NORMAL)&_pragma=foreign_keys(1)&_pragma=busy_timeout(5000)&_txlock=immediate", filepath.ToSlash(dbPath))
	}
	db, err := sql.Open("sqlite", dsn)
	if err != nil {
		return nil, fmt.Errorf("open sqlite: %w", err)
	}
	db.SetMaxOpenConns(1)
	s := &Store{db: db, readDB: db}
	if err := s.migrate(); err != nil {
		_ = db.Close()
		return nil, err
	}
	if !isMem {
		readDSN := fmt.Sprintf("file:%s?_pragma=query_only(1)&_pragma=foreign_keys(1)&_pragma=busy_timeout(5000)", filepath.ToSlash(dbPath))
		readDB, err := sql.Open("sqlite", readDSN)
		if err != nil {
			_ = db.Close()
			return nil, fmt.Errorf("open sqlite read pool: %w", err)
		}
		maxReadConns := runtime.NumCPU()
		if maxReadConns < 4 {
			maxReadConns = 4
		}
		readDB.SetMaxOpenConns(maxReadConns)
		if err := readDB.Ping(); err != nil {
			_ = readDB.Close()
			_ = db.Close()
			return nil, fmt.Errorf("ping sqlite read pool: %w", err)
		}
		s.readDB = readDB
	}
	return s, nil
}

func (s *Store) Close() error {
	var errs []error
	if s.readDB != nil && s.readDB != s.db {
		if err := s.readDB.Close(); err != nil {
			errs = append(errs, err)
		}
	}
	if s.db != nil {
		if err := s.db.Close(); err != nil {
			errs = append(errs, err)
		}
	}
	return errors.Join(errs...)
}

func (s *Store) migrate() error {
	ddl := `
	CREATE TABLE IF NOT EXISTS prism_t_meta (
		key TEXT PRIMARY KEY,
		value TEXT NOT NULL
	);
	CREATE TABLE IF NOT EXISTS works (
		id INTEGER PRIMARY KEY AUTOINCREMENT,
		title TEXT NOT NULL UNIQUE,
		source_lang TEXT NOT NULL DEFAULT 'ja',
		target_lang TEXT NOT NULL DEFAULT 'zh-CN',
		format_profile TEXT NOT NULL DEFAULT 'auto',
		created_at TEXT NOT NULL
	);
	CREATE TABLE IF NOT EXISTS pages (
		id INTEGER PRIMARY KEY AUTOINCREMENT,
		work_id INTEGER NOT NULL REFERENCES works(id) ON DELETE CASCADE,
		chapter_title TEXT NOT NULL DEFAULT 'Chapter 1',
		page_index INTEGER NOT NULL,
		filename TEXT NOT NULL,
		blake3_hash TEXT NOT NULL,
		width INTEGER NOT NULL,
		height INTEGER NOT NULL,
		format_profile TEXT NOT NULL,
		status TEXT NOT NULL DEFAULT 'translated',
		needs_review INTEGER NOT NULL DEFAULT 0,
		total_nodes INTEGER NOT NULL DEFAULT 0,
		bit_exact_ratio REAL NOT NULL DEFAULT 1.0,
		dom_json TEXT NOT NULL,
		raw_png BLOB NOT NULL,
		composite_png BLOB NOT NULL,
		updated_at TEXT NOT NULL
	);
	CREATE INDEX IF NOT EXISTS idx_pages_work_chap ON pages(work_id, chapter_title, page_index);

	CREATE TABLE IF NOT EXISTS page_revisions (
		page_id INTEGER PRIMARY KEY REFERENCES pages(id) ON DELETE CASCADE,
		revision INTEGER NOT NULL
	);
	CREATE TRIGGER IF NOT EXISTS advance_page_revision AFTER UPDATE ON pages BEGIN
		INSERT INTO page_revisions(page_id, revision) VALUES(NEW.id, 1)
		ON CONFLICT(page_id) DO UPDATE SET revision = revision + 1;
	END;

	CREATE TABLE IF NOT EXISTS patch_blobs (
		hash TEXT PRIMARY KEY,
		data BLOB NOT NULL
	);

	CREATE TABLE IF NOT EXISTS page_dialogue_turns (
		id INTEGER PRIMARY KEY AUTOINCREMENT,
		page_id INTEGER NOT NULL REFERENCES pages(id) ON DELETE CASCADE,
		work_id INTEGER NOT NULL REFERENCES works(id) ON DELETE CASCADE,
		chapter_title TEXT NOT NULL,
		page_index INTEGER NOT NULL,
		reading_order INTEGER NOT NULL,
		track TEXT NOT NULL,
		speaker_cluster_id TEXT NOT NULL DEFAULT '',
		source_text TEXT NOT NULL,
		target_text TEXT NOT NULL
	);
	CREATE INDEX IF NOT EXISTS idx_turns_work_chap_page ON page_dialogue_turns(work_id, chapter_title, page_index, reading_order);
	CREATE INDEX IF NOT EXISTS idx_turns_work_spk ON page_dialogue_turns(work_id, speaker_cluster_id, page_index);
	CREATE INDEX IF NOT EXISTS idx_turns_page ON page_dialogue_turns(page_id);

	CREATE TABLE IF NOT EXISTS page_name_spellings (
		page_id INTEGER NOT NULL REFERENCES pages(id) ON DELETE CASCADE,
		target_lang TEXT NOT NULL COLLATE NOCASE,
		source_name TEXT NOT NULL,
		target_name TEXT NOT NULL,
		PRIMARY KEY(page_id, source_name, target_name)
	);

	CREATE TABLE IF NOT EXISTS characters (
		id INTEGER PRIMARY KEY AUTOINCREMENT,
		work_id INTEGER NOT NULL REFERENCES works(id) ON DELETE CASCADE,
		cluster_key TEXT NOT NULL,
		name_raw TEXT NOT NULL DEFAULT '',
		name_target TEXT NOT NULL DEFAULT '',
		first_person TEXT NOT NULL DEFAULT '',
		speech_style TEXT NOT NULL DEFAULT '',
		appearance_blob BLOB
	);
	CREATE INDEX IF NOT EXISTS idx_chars_work ON characters(work_id);

	CREATE TABLE IF NOT EXISTS character_relations (
		work_id INTEGER NOT NULL REFERENCES works(id) ON DELETE CASCADE,
		from_char_id INTEGER NOT NULL REFERENCES characters(id) ON DELETE CASCADE,
		to_char_id INTEGER NOT NULL REFERENCES characters(id) ON DELETE CASCADE,
		honorific_target TEXT NOT NULL DEFAULT '',
		register_note TEXT NOT NULL DEFAULT '',
		PRIMARY KEY (work_id, from_char_id, to_char_id)
	);

	CREATE TABLE IF NOT EXISTS glossary_terms (
		id INTEGER PRIMARY KEY AUTOINCREMENT,
		work_id INTEGER NOT NULL REFERENCES works(id) ON DELETE CASCADE,
		source_term TEXT NOT NULL,
		target_term TEXT NOT NULL,
		ruby_override TEXT NOT NULL DEFAULT '',
		notes TEXT NOT NULL DEFAULT '',
		UNIQUE(work_id, source_term)
	);

	CREATE TABLE IF NOT EXISTS comic_sources (
		id INTEGER PRIMARY KEY AUTOINCREMENT,
		name TEXT NOT NULL,
		kind TEXT NOT NULL,
		base_url TEXT NOT NULL,
		headers_json TEXT NOT NULL DEFAULT '{}',
		default_profile TEXT NOT NULL DEFAULT 'auto',
		created_at TEXT NOT NULL
	);

	CREATE TABLE IF NOT EXISTS chapter_summaries (
		work_id INTEGER NOT NULL REFERENCES works(id) ON DELETE CASCADE,
		chapter_title TEXT NOT NULL,
		summary TEXT NOT NULL DEFAULT '',
		updated_at TEXT NOT NULL,
		PRIMARY KEY (work_id, chapter_title)
	);
	`
	if _, err := s.db.Exec(ddl); err != nil {
		return fmt.Errorf("migrate schema: %w", err)
	}
	_, err := s.db.Exec(`INSERT OR REPLACE INTO prism_t_meta(key, value) VALUES('schema_version', '1')`)
	return err
}

const workSelectCols = `
	w.id, w.title, w.source_lang, w.target_lang, w.format_profile, w.created_at,
	(SELECT COUNT(*) FROM pages p WHERE p.work_id = w.id),
	(SELECT COUNT(*) FROM pages p WHERE p.work_id = w.id AND p.needs_review = 1),
	(SELECT COUNT(*) FROM pages p WHERE p.work_id = w.id AND p.status = 'reviewed'),
	(SELECT COUNT(DISTINCT p.chapter_title) FROM pages p WHERE p.work_id = w.id),
	COALESCE((SELECT p.id FROM pages p WHERE p.work_id = w.id ORDER BY p.chapter_title ASC, p.page_index ASC, p.id ASC LIMIT 1), 0),
	COALESCE((SELECT MAX(p.updated_at) FROM pages p WHERE p.work_id = w.id), w.created_at)
`

func scanWork(scanner interface{ Scan(dest ...any) error }) (Work, error) {
	var w Work
	err := scanner.Scan(
		&w.ID, &w.Title, &w.SourceLang, &w.TargetLang, &w.FormatProfile, &w.CreatedAt,
		&w.PageCount, &w.ReviewCount, &w.ReviewedCount, &w.ChapterCount, &w.CoverPageID, &w.UpdatedAt,
	)
	return w, err
}

func (s *Store) EnsureWork(ctx context.Context, title, sourceLang, targetLang, profile string) (Work, error) {
	if title == "" {
		title = "Untitled Work"
	}
	if sourceLang == "" {
		sourceLang = "auto"
	}
	if targetLang == "" {
		targetLang = "zh-CN"
	}
	if profile == "" {
		profile = "auto"
	}
	now := time.Now().UTC().Format(time.RFC3339)
	_, err := s.db.ExecContext(ctx, `
		INSERT INTO works(title, source_lang, target_lang, format_profile, created_at)
		VALUES(?, ?, ?, ?, ?)
		ON CONFLICT(title) DO UPDATE SET target_lang = excluded.target_lang
	`, title, sourceLang, targetLang, profile, now)
	if err != nil {
		return Work{}, err
	}
	return scanWork(s.db.QueryRowContext(ctx, `SELECT `+workSelectCols+` FROM works w WHERE w.title = ?`, title))
}

func (s *Store) GetWork(ctx context.Context, workID int64) (Work, error) {
	return scanWork(s.readDB.QueryRowContext(ctx, `SELECT `+workSelectCols+` FROM works w WHERE w.id = ?`, workID))
}

func (s *Store) ListWorks(ctx context.Context) ([]Work, error) {
	rows, err := s.readDB.QueryContext(ctx, `SELECT `+workSelectCols+` FROM works w ORDER BY w.id DESC`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []Work
	for rows.Next() {
		w, err := scanWork(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, w)
	}
	return out, rows.Err()
}

func (s *Store) RenameWork(ctx context.Context, workID int64, title string) (Work, error) {
	title = strings.TrimSpace(title)
	if title == "" {
		return Work{}, fmt.Errorf("work title cannot be empty")
	}
	res, err := s.db.ExecContext(ctx, `UPDATE works SET title = ? WHERE id = ?`, title, workID)
	if err != nil {
		return Work{}, err
	}
	n, _ := res.RowsAffected()
	if n == 0 {
		return Work{}, sql.ErrNoRows
	}
	return s.GetWork(ctx, workID)
}

func (s *Store) DeleteWork(ctx context.Context, workID int64) error {
	_, err := s.deleteAndPrunePatchBlobs(ctx, `DELETE FROM works WHERE id = ? RETURNING id`, workID)
	if err != nil {
		return err
	}
	s.syncedWorks.Delete(workID)
	return nil
}

func (s *Store) DeletePage(ctx context.Context, pageID int64) (int64, error) {
	return s.deleteAndPrunePatchBlobs(ctx, `DELETE FROM pages WHERE id = ? RETURNING work_id`, pageID)
}

func (s *Store) ListComicSources(ctx context.Context) ([]ComicSource, error) {
	rows, err := s.readDB.QueryContext(ctx, `
		SELECT id, name, kind, base_url, default_profile, created_at
		FROM comic_sources ORDER BY id DESC
	`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []ComicSource
	for rows.Next() {
		var cs ComicSource
		if err := rows.Scan(&cs.ID, &cs.Name, &cs.Kind, &cs.BaseURL, &cs.DefaultProfile, &cs.CreatedAt); err != nil {
			return nil, err
		}
		out = append(out, cs)
	}
	return out, rows.Err()
}

func (s *Store) GetComicSource(ctx context.Context, id int64) (ComicSource, error) {
	var cs ComicSource
	var headerJSON string
	err := s.readDB.QueryRowContext(ctx, `SELECT id, name, kind, base_url, headers_json, default_profile, created_at
		FROM comic_sources WHERE id = ?`, id).Scan(&cs.ID, &cs.Name, &cs.Kind, &cs.BaseURL, &headerJSON, &cs.DefaultProfile, &cs.CreatedAt)
	if err != nil {
		return ComicSource{}, err
	}
	if err := json.Unmarshal([]byte(headerJSON), &cs.Headers); err != nil {
		return ComicSource{}, fmt.Errorf("read saved source headers: %w", err)
	}
	return cs, nil
}

func (s *Store) CreateComicSource(ctx context.Context, cs ComicSource) (ComicSource, error) {
	cs.Name = strings.TrimSpace(cs.Name)
	cs.Kind = strings.TrimSpace(cs.Kind)
	cs.BaseURL = strings.TrimSpace(cs.BaseURL)
	if cs.Name == "" || cs.BaseURL == "" {
		return ComicSource{}, fmt.Errorf("source name and base_url are required")
	}
	if cs.Kind == "" {
		cs.Kind = "opds"
	}
	if cs.DefaultProfile == "" {
		cs.DefaultProfile = "auto"
	}
	hdrBytes := []byte("{}")
	if len(cs.Headers) > 0 {
		if b, err := json.Marshal(cs.Headers); err == nil {
			hdrBytes = b
		}
	}
	cs.CreatedAt = time.Now().UTC().Format(time.RFC3339)
	res, err := s.db.ExecContext(ctx, `
		INSERT INTO comic_sources(name, kind, base_url, headers_json, default_profile, created_at)
		VALUES(?, ?, ?, ?, ?, ?)
	`, cs.Name, cs.Kind, cs.BaseURL, string(hdrBytes), cs.DefaultProfile, cs.CreatedAt)
	if err != nil {
		return ComicSource{}, err
	}
	cs.ID, _ = res.LastInsertId()
	return cs, nil
}

func (s *Store) DeleteComicSource(ctx context.Context, id int64) error {
	res, err := s.db.ExecContext(ctx, `DELETE FROM comic_sources WHERE id = ?`, id)
	if err != nil {
		return err
	}
	n, _ := res.RowsAffected()
	if n == 0 {
		return sql.ErrNoRows
	}
	return nil
}

func computeNeedsReview(pageDOM dom.PageDOM, status string) int {
	if status == "reviewed" {
		return 0
	}
	for _, n := range pageDOM.Nodes {
		if n.Uncertainty.NeedsReview {
			return 1
		}
	}
	return 0
}

type patchBlobEntry struct {
	hash string
	data []byte
}

func patchLayerFieldPtrs(p *dom.PatchLayers) []*string {
	return []*string{
		&p.CleanZ0PNGB64,
		&p.StrokeAlphaPNGB64,
		&p.SourceObservedInkPNGB64,
		&p.SourceDomainPNGB64,
		&p.LetteringDomainPNGB64,
		&p.RefinedStrokePNGB64,
		&p.InpaintUnknownPNGB64,
		&p.InferredBackgroundPNGB64,
		&p.BoundaryOpacityPNGB64,
		&p.Z2OccluderMaskB64,
		&p.ShadingMapPNGB64,
		&p.ExemplarPatchPNGB64,
		&p.RenderedZ1PNGB64,
		&p.RenderedZ2ExtensionB64,
	}
}

func dehydratePageDOM(pageDOM dom.PageDOM) (dom.PageDOM, []patchBlobEntry) {
	if len(pageDOM.Nodes) == 0 {
		return pageDOM, nil
	}
	slim := pageDOM
	slim.Nodes = make([]dom.TextNode, len(pageDOM.Nodes))
	copy(slim.Nodes, pageDOM.Nodes)

	seen := make(map[string]bool)
	var blobs []patchBlobEntry
	for i := range slim.Nodes {
		for _, fp := range patchLayerFieldPtrs(&slim.Nodes[i].Patches) {
			val := *fp
			if len(val) < 64 || strings.HasPrefix(val, blobRefPrefix) {
				continue
			}
			raw, err := base64.StdEncoding.DecodeString(val)
			if err != nil || len(raw) == 0 || base64.StdEncoding.EncodeToString(raw) != val {
				continue
			}
			sum := blake3.Sum256(raw)
			h := hex.EncodeToString(sum[:])
			if !seen[h] {
				seen[h] = true
				blobs = append(blobs, patchBlobEntry{hash: h, data: raw})
			}
			*fp = blobRefPrefix + h
		}
	}
	return slim, blobs
}

func hydratePageDOM(ctx context.Context, tx *sql.Tx, pageDOM *dom.PageDOM) error {
	if pageDOM == nil || len(pageDOM.Nodes) == 0 {
		return nil
	}
	seen := make(map[string]bool)
	var hashes []string
	for i := range pageDOM.Nodes {
		for _, fp := range patchLayerFieldPtrs(&pageDOM.Nodes[i].Patches) {
			if strings.HasPrefix(*fp, blobRefPrefix) {
				h := strings.TrimPrefix(*fp, blobRefPrefix)
				if h != "" && !seen[h] {
					seen[h] = true
					hashes = append(hashes, h)
				}
			}
		}
	}
	if len(hashes) == 0 {
		return nil
	}

	b64ByHash := make(map[string]string, len(hashes))
	const chunkSize = 200
	for start := 0; start < len(hashes); start += chunkSize {
		end := start + chunkSize
		if end > len(hashes) {
			end = len(hashes)
		}
		chunk := hashes[start:end]
		placeholders := strings.Repeat("?,", len(chunk))
		placeholders = placeholders[:len(placeholders)-1]
		args := make([]any, len(chunk))
		for i, h := range chunk {
			args[i] = h
		}
		rows, err := tx.QueryContext(ctx, `SELECT hash, data FROM patch_blobs WHERE hash IN (`+placeholders+`)`, args...)
		if err != nil {
			return fmt.Errorf("query patch_blobs: %w", err)
		}
		for rows.Next() {
			var h string
			var raw []byte
			if scanErr := rows.Scan(&h, &raw); scanErr != nil {
				_ = rows.Close()
				return scanErr
			}
			b64ByHash[h] = base64.StdEncoding.EncodeToString(raw)
		}
		if err := rows.Err(); err != nil {
			_ = rows.Close()
			return err
		}
		_ = rows.Close()
	}

	for i := range pageDOM.Nodes {
		for _, fp := range patchLayerFieldPtrs(&pageDOM.Nodes[i].Patches) {
			if strings.HasPrefix(*fp, blobRefPrefix) {
				h := strings.TrimPrefix(*fp, blobRefPrefix)
				b64, ok := b64ByHash[h]
				if !ok {
					return fmt.Errorf("missing patch blob %q", h)
				}
				*fp = b64
			}
		}
	}
	return nil
}

func insertPatchBlobsTx(ctx context.Context, tx *sql.Tx, blobs []patchBlobEntry) error {
	if len(blobs) == 0 {
		return nil
	}
	stmt, err := tx.PrepareContext(ctx, `INSERT OR IGNORE INTO patch_blobs(hash, data) VALUES(?, ?)`)
	if err != nil {
		return err
	}
	defer stmt.Close()
	for _, b := range blobs {
		if _, err := stmt.ExecContext(ctx, b.hash, b.data); err != nil {
			return err
		}
	}
	return nil
}

func syncPageDialogueTurnsTx(ctx context.Context, tx *sql.Tx, pageID, workID int64, chapterTitle string, pageIndex int, pageDOM dom.PageDOM) error {
	if _, err := tx.ExecContext(ctx, `DELETE FROM page_name_spellings WHERE page_id = ?`, pageID); err != nil {
		return err
	}
	if pageDOM.TargetLang != "" {
		for _, name := range dom.PrintedNames(pageDOM.Nodes, pageDOM.NameBindings) {
			if _, err := tx.ExecContext(ctx, `INSERT OR IGNORE INTO page_name_spellings(page_id,target_lang,source_name,target_name) VALUES(?,?,?,?)`, pageID, pageDOM.TargetLang, name.Source, name.Target); err != nil {
				return err
			}
		}
	}
	if _, err := tx.ExecContext(ctx, `DELETE FROM page_dialogue_turns WHERE page_id = ?`, pageID); err != nil {
		return err
	}
	if len(pageDOM.Nodes) == 0 {
		return nil
	}
	indices := make([]int, 0, len(pageDOM.Nodes))
	for i, n := range pageDOM.Nodes {
		if n.Track == "primary" && n.SourceText != "" && n.TargetText != "" {
			indices = append(indices, i)
		}
	}
	if len(indices) == 0 {
		return nil
	}
	sort.SliceStable(indices, func(a, b int) bool {
		return pageDOM.Nodes[indices[a]].ReadingOrder < pageDOM.Nodes[indices[b]].ReadingOrder
	})
	stmt, err := tx.PrepareContext(ctx, `
		INSERT INTO page_dialogue_turns(
			page_id, work_id, chapter_title, page_index, reading_order,
			track, speaker_cluster_id, source_text, target_text
		) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?)
	`)
	if err != nil {
		return err
	}
	defer stmt.Close()
	for _, idx := range indices {
		n := pageDOM.Nodes[idx]
		speaker := strings.TrimSpace(n.SpeakerClusterID)
		if speaker == "" {
			speaker = strings.TrimSpace(n.SpeakerCue)
		}
		if _, err := stmt.ExecContext(ctx, pageID, workID, chapterTitle, pageIndex, n.ReadingOrder, n.Track, speaker, n.SourceText, n.TargetText); err != nil {
			return err
		}
	}
	return nil
}

func (s *Store) deleteAndPrunePatchBlobs(ctx context.Context, deleteSQL string, id int64) (int64, error) {
	tx, err := s.db.BeginTx(ctx, nil)
	if err != nil {
		return 0, err
	}
	defer func() { _ = tx.Rollback() }()
	var workID int64
	if err := tx.QueryRowContext(ctx, deleteSQL, id).Scan(&workID); err != nil {
		return 0, err
	}
	_, err = tx.ExecContext(ctx, `
		DELETE FROM patch_blobs WHERE hash NOT IN (
			SELECT substr(layer.atom, ?)
			FROM pages, json_each(pages.dom_json, '$.nodes') AS node,
			     json_tree(node.value, '$.patches') AS layer
			WHERE layer.type = 'text' AND layer.atom GLOB ?
		)`, len(blobRefPrefix)+1, blobRefPrefix+"*")
	if err != nil {
		return 0, fmt.Errorf("prune orphan patch blobs: %w", err)
	}
	if err := tx.Commit(); err != nil {
		return 0, err
	}
	return workID, nil
}

func (s *Store) SavePage(
	ctx context.Context,
	workID int64,
	chapterTitle string,
	pageIndex int,
	filename string,
	blake3Hash string,
	pageDOM dom.PageDOM,
	rawPNG []byte,
	compositePNG []byte,
	status string,
) (int64, error) {
	slimDOM, blobs := dehydratePageDOM(pageDOM)
	domBytes, err := json.Marshal(slimDOM)
	if err != nil {
		return 0, fmt.Errorf("marshal PageDOM: %w", err)
	}
	needsRev := computeNeedsReview(pageDOM, status)
	now := time.Now().UTC().Format(time.RFC3339)

	tx, err := s.db.BeginTx(ctx, nil)
	if err != nil {
		return 0, err
	}
	defer func() { _ = tx.Rollback() }()

	if err := insertPatchBlobsTx(ctx, tx, blobs); err != nil {
		return 0, err
	}

	// Upsert if (work_id, chapter_title, filename) already exists
	var existingID int64
	qErr := tx.QueryRowContext(ctx, `
		SELECT id FROM pages WHERE work_id = ? AND chapter_title = ? AND filename = ?
	`, workID, chapterTitle, filename).Scan(&existingID)

	var pageID int64
	if qErr == nil && existingID > 0 {
		_, err = tx.ExecContext(ctx, `
			UPDATE pages SET
				page_index = ?, blake3_hash = ?, width = ?, height = ?, format_profile = ?,
				status = ?, needs_review = ?, total_nodes = ?, bit_exact_ratio = ?,
				dom_json = ?, raw_png = ?, composite_png = ?, updated_at = ?
			WHERE id = ?
		`, pageIndex, blake3Hash, pageDOM.Width, pageDOM.Height, pageDOM.FormatProfile,
			status, needsRev, len(pageDOM.Nodes), pageDOM.Metrics.BitExactUnmaskedRatio,
			string(domBytes), rawPNG, compositePNG, now, existingID)
		if err != nil {
			return 0, err
		}
		pageID = existingID
	} else {
		res, err := tx.ExecContext(ctx, `
			INSERT INTO pages(
				work_id, chapter_title, page_index, filename, blake3_hash,
				width, height, format_profile, status, needs_review, total_nodes,
				bit_exact_ratio, dom_json, raw_png, composite_png, updated_at
			) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
		`, workID, chapterTitle, pageIndex, filename, blake3Hash,
			pageDOM.Width, pageDOM.Height, pageDOM.FormatProfile, status, needsRev, len(pageDOM.Nodes),
			pageDOM.Metrics.BitExactUnmaskedRatio, string(domBytes), rawPNG, compositePNG, now)
		if err != nil {
			return 0, err
		}
		pageID, err = res.LastInsertId()
		if err != nil {
			return 0, err
		}
	}

	if err := syncPageDialogueTurnsTx(ctx, tx, pageID, workID, chapterTitle, pageIndex, pageDOM); err != nil {
		return 0, err
	}
	if err := tx.Commit(); err != nil {
		return 0, err
	}
	return pageID, nil
}

func (s *Store) SaveTranslationProgress(ctx context.Context, workID int64, chapter string, pageIndex int, progress *dom.TranslationProgress) error {
	return s.savePageProgress(ctx, workID, chapter, pageIndex, "translation_progress", progress)
}

func (s *Store) SaveRecognitionProgress(ctx context.Context, workID int64, chapter string, pageIndex int, progress *dom.RecognitionProgress) error {
	return s.savePageProgress(ctx, workID, chapter, pageIndex, "recognition_progress", progress)
}

func (s *Store) savePageProgress(ctx context.Context, workID int64, chapter string, pageIndex int, field string, progress any) error {
	payload, err := json.Marshal(progress)
	if err != nil {
		return err
	}
	const query = `UPDATE pages SET dom_json=json_set(dom_json,?,json(?)),updated_at=?
		WHERE work_id=? AND chapter_title=? AND page_index=?`
	args := []any{"$." + field, string(payload), time.Now().UTC().Format(time.RFC3339), workID, chapter, pageIndex}
	if edit, _ := ctx.Value(pageEditKey{}).(*pageEdit); edit != nil {
		return s.writePage(ctx, edit.id, func(tx *sql.Tx) error {
			res, err := tx.ExecContext(ctx, query+" AND id=?", append(args, edit.id)...)
			if err != nil {
				return err
			}
			n, err := res.RowsAffected()
			if err == nil && n != 1 {
				return ErrPageConflict
			}
			return err
		})
	}
	_, err = s.db.ExecContext(ctx, query, args...)
	return err
}

func (s *Store) UpdatePageDOMAndStatus(
	ctx context.Context,
	pageID int64,
	pageDOM dom.PageDOM,
	compositePNG []byte,
	status string,
) error {
	slimDOM, blobs := dehydratePageDOM(pageDOM)
	domBytes, err := json.Marshal(slimDOM)
	if err != nil {
		return fmt.Errorf("marshal PageDOM: %w", err)
	}
	needsRev := computeNeedsReview(pageDOM, status)
	now := time.Now().UTC().Format(time.RFC3339)

	return s.writePage(ctx, pageID, func(tx *sql.Tx) error {

		var workID int64
		var chapterTitle string
		var pageIndex int
		if err := tx.QueryRowContext(ctx, `SELECT work_id, chapter_title, page_index FROM pages WHERE id = ?`, pageID).Scan(&workID, &chapterTitle, &pageIndex); err != nil {
			return err
		}
		if err := insertPatchBlobsTx(ctx, tx, blobs); err != nil {
			return err
		}

		if compositePNG != nil {
			_, err = tx.ExecContext(ctx, `
			UPDATE pages SET
				width = ?, height = ?, format_profile = ?,
				status = ?, needs_review = ?, total_nodes = ?, bit_exact_ratio = ?,
				dom_json = ?, composite_png = ?, updated_at = ?
			WHERE id = ?
		`, pageDOM.Width, pageDOM.Height, pageDOM.FormatProfile,
				status, needsRev, len(pageDOM.Nodes), pageDOM.Metrics.BitExactUnmaskedRatio,
				string(domBytes), compositePNG, now, pageID)
		} else {
			_, err = tx.ExecContext(ctx, `
			UPDATE pages SET
				width = ?, height = ?, format_profile = ?,
				status = ?, needs_review = ?, total_nodes = ?, bit_exact_ratio = ?,
				dom_json = ?, updated_at = ?
			WHERE id = ?
		`, pageDOM.Width, pageDOM.Height, pageDOM.FormatProfile,
				status, needsRev, len(pageDOM.Nodes), pageDOM.Metrics.BitExactUnmaskedRatio,
				string(domBytes), now, pageID)
		}
		if err != nil {
			return err
		}
		if err := syncPageDialogueTurnsTx(ctx, tx, pageID, workID, chapterTitle, pageIndex, pageDOM); err != nil {
			return err
		}
		return nil
	})
}

func (s *Store) MarkPageReviewed(ctx context.Context, pageID int64) error {
	return s.writePage(ctx, pageID, func(tx *sql.Tx) error {

		var page PageRecord
		var domBytes []byte
		var hasComposite bool
		if err := tx.QueryRowContext(ctx, `SELECT status, dom_json, coalesce(length(composite_png),0)>0 FROM pages WHERE id=?`, pageID).
			Scan(&page.Summary.Status, &domBytes, &hasComposite); err != nil {
			return err
		}
		if err := json.Unmarshal(domBytes, &page.DOM); err != nil {
			return err
		}
		if !hasComposite || !page.HasCompletedTranslation() {
			return ErrPageNotReviewable
		}
		for i := range page.DOM.Nodes {
			page.DOM.Nodes[i].Uncertainty.NeedsReview = false
		}
		page.DOM.Metrics.NeedsReviewNodes = 0
		domBytes, err := json.Marshal(page.DOM)
		if err != nil {
			return err
		}
		if _, err = tx.ExecContext(ctx, `UPDATE pages SET status='reviewed', needs_review=0, dom_json=?, updated_at=? WHERE id=?`,
			string(domBytes), time.Now().UTC().Format(time.RFC3339), pageID); err != nil {
			return err
		}
		return nil
	})
}

func (s *Store) UpdatePageRender(ctx context.Context, pageID int64, pageDOM dom.PageDOM, compositePNG []byte, markReviewed bool) error {
	if len(compositePNG) == 0 {
		return errors.New("renderer returned an empty composite")
	}
	now := time.Now().UTC().Format(time.RFC3339)

	return s.writePage(ctx, pageID, func(tx *sql.Tx) error {

		var workID int64
		var chapterTitle string
		var pageIndex int
		var previous PageRecord
		var storedDOM []byte
		if err := tx.QueryRowContext(ctx, `SELECT work_id, chapter_title, page_index, status, dom_json FROM pages WHERE id = ?`, pageID).
			Scan(&workID, &chapterTitle, &pageIndex, &previous.Summary.Status, &storedDOM); err != nil {
			return err
		}
		if err := json.Unmarshal(storedDOM, &previous.DOM); err != nil {
			return err
		}
		status := "translated"
		if previous.Summary.Status != "render_pending" && !previous.HasCompletedTranslation() {
			if allTargetsResolved(pageDOM) {
				pageDOM.TranslationProgress = nil
			} else {
				status = "translation_pending"
			}
		}
		if markReviewed {
			if status != "translated" || pageDOM.TranslationProgress != nil {
				return ErrPageNotReviewable
			}
			status = "reviewed"
		}
		needsRev := computeNeedsReview(pageDOM, status)
		slimDOM, blobs := dehydratePageDOM(pageDOM)
		domBytes, err := json.Marshal(slimDOM)
		if err != nil {
			return err
		}
		if err := insertPatchBlobsTx(ctx, tx, blobs); err != nil {
			return err
		}
		if _, err := tx.ExecContext(ctx, `
		UPDATE pages SET
			status = ?, needs_review = ?, total_nodes = ?, bit_exact_ratio = ?,
			dom_json = ?, composite_png = ?, updated_at = ?
		WHERE id = ?
	`, status, needsRev, len(pageDOM.Nodes), pageDOM.Metrics.BitExactUnmaskedRatio, string(domBytes), compositePNG, now, pageID); err != nil {
			return err
		}
		if err := syncPageDialogueTurnsTx(ctx, tx, pageID, workID, chapterTitle, pageIndex, pageDOM); err != nil {
			return err
		}
		return nil
	})
}

// PageImage reads only the displayed pixels. A page without a composite is shown as raw.
func (s *Store) PageImage(ctx context.Context, pageID int64, composite bool) ([]byte, bool, error) {
	query := "SELECT raw_png, 0 FROM pages WHERE id = ?"
	if composite {
		query = `SELECT CASE WHEN length(composite_png) > 0 THEN composite_png ELSE raw_png END,
			coalesce(length(composite_png), 0) = 0 FROM pages WHERE id = ?`
	}
	var pixels []byte
	var rawFallback bool
	err := s.readDB.QueryRowContext(ctx, query, pageID).Scan(&pixels, &rawFallback)
	return pixels, rawFallback, err
}

func (s *Store) GetPage(ctx context.Context, pageID int64) (PageRecord, error) {
	edit, _ := ctx.Value(pageEditKey{}).(*pageEdit)
	if edit != nil {
		edit.mu.Lock()
		defer edit.mu.Unlock()
	}
	var rec PageRecord
	var needsRev int
	var domStr string
	tx, err := s.readDB.BeginTx(ctx, &sql.TxOptions{ReadOnly: true})
	if err != nil {
		return PageRecord{}, err
	}
	defer tx.Rollback()
	err = tx.QueryRowContext(ctx, `
		SELECT id, work_id, chapter_title, page_index, filename, blake3_hash,
		       width, height, format_profile, status, needs_review, total_nodes,
		       bit_exact_ratio, dom_json, raw_png, composite_png, updated_at, `+pageRevisionSQL+`
		FROM pages WHERE id = ?
	`, pageID).Scan(
		&rec.Summary.ID, &rec.Summary.WorkID, &rec.Summary.ChapterTitle, &rec.Summary.PageIndex,
		&rec.Summary.Filename, &rec.Blake3Hash, &rec.Summary.Width, &rec.Summary.Height,
		&rec.Summary.FormatProfile, &rec.Summary.Status, &needsRev, &rec.Summary.TotalNodes,
		&rec.Summary.BitExactUnmaskedRatio, &domStr, &rec.RawPNG, &rec.CompositePNG, &rec.Summary.UpdatedAt, &rec.Revision,
	)
	if err != nil {
		return PageRecord{}, err
	}
	if edit != nil {
		if err := edit.check(pageID, rec.Revision); err != nil {
			return PageRecord{}, err
		}
	}
	rec.Summary.NeedsReview = needsRev != 0
	if err := json.Unmarshal([]byte(domStr), &rec.DOM); err != nil {
		return PageRecord{}, fmt.Errorf("unmarshal PageDOM: %w", err)
	}
	if err := hydratePageDOM(ctx, tx, &rec.DOM); err != nil {
		return PageRecord{}, fmt.Errorf("hydrate PageDOM: %w", err)
	}
	return rec, tx.Commit()
}

func (s *Store) ListPages(ctx context.Context, workID int64, onlyReview bool) ([]PageSummary, error) {
	query := `
		SELECT id, work_id, chapter_title, page_index, filename, width, height,
		       format_profile, status, needs_review, total_nodes, bit_exact_ratio, updated_at
		FROM pages WHERE 1=1
	`
	var args []any
	if workID > 0 {
		query += ` AND work_id = ?`
		args = append(args, workID)
	}
	if onlyReview {
		query += ` AND needs_review = 1`
	}
	query += ` ORDER BY work_id DESC, id ASC`

	rows, err := s.readDB.QueryContext(ctx, query, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []PageSummary
	for rows.Next() {
		var p PageSummary
		var nr int
		if err := rows.Scan(
			&p.ID, &p.WorkID, &p.ChapterTitle, &p.PageIndex, &p.Filename, &p.Width, &p.Height,
			&p.FormatProfile, &p.Status, &nr, &p.TotalNodes, &p.BitExactUnmaskedRatio, &p.UpdatedAt,
		); err != nil {
			return nil, err
		}
		p.NeedsReview = nr != 0
		out = append(out, p)
	}
	sort.SliceStable(out, func(i, j int) bool {
		a, b := out[i], out[j]
		if a.WorkID != b.WorkID {
			return a.WorkID > b.WorkID
		}
		if a.ChapterTitle != b.ChapterTitle {
			return archive.NaturalLess(a.ChapterTitle, b.ChapterTitle)
		}
		if a.PageIndex != b.PageIndex {
			return a.PageIndex < b.PageIndex
		}
		return a.ID < b.ID
	})
	return out, rows.Err()
}

// MatchOrRegisterSpeaker matches a 64D float32 appearance vector against the Work's persisted characters
// via cosine similarity (>= cos(pi/7) ~ 0.901), creating or updating the persistent Character state machine!
func (s *Store) MatchOrRegisterSpeaker(ctx context.Context, workID int64, appearanceB64 string) (Character, error) {
	s.speakerMu.Lock()
	defer s.speakerMu.Unlock()
	rawBytes, err := base64.StdEncoding.DecodeString(appearanceB64)
	if err != nil || len(rawBytes) < 16 || len(rawBytes)%4 != 0 {
		return Character{}, fmt.Errorf("invalid appearance vector")
	}
	dim := len(rawBytes) / 4
	vec := make([]float32, dim)
	for i := 0; i < dim; i++ {
		bits := binary.LittleEndian.Uint32(rawBytes[i*4 : (i+1)*4])
		vec[i] = math.Float32frombits(bits)
	}

	chars, err := s.ListCharacters(ctx, workID)
	if err != nil {
		return Character{}, err
	}

	bestIdx := -1
	bestSim := float64(-1.0)
	secondBestSim := float64(-1.0)
	for idx, ch := range chars {
		if len(ch.Appearance) == dim {
			var dot float64
			for k := 0; k < dim; k++ {
				dot += float64(vec[k]) * float64(ch.Appearance[k])
			}
			if dot > bestSim {
				secondBestSim = bestSim
				bestSim = dot
				bestIdx = idx
			} else if dot > secondBestSim {
				secondBestSim = dot
			}
		}
	}

	cosThresh := math.Cos(math.Pi / 7.0)
	tightThresh := math.Cos(math.Pi / 9.0)
	if bestIdx >= 0 && bestSim >= cosThresh {
		matched := chars[bestIdx]
		// Only update the hypersphere centroid when the sample is tightly consistent
		// and cleanly separated from runner-up speakers, preventing centroid drift.
		clearMargin := len(chars) < 2 || (bestSim-secondBestSim) >= 0.025
		if bestSim >= tightThresh && clearMargin {
			merged := make([]float32, dim)
			var normSq float64
			for k := 0; k < dim; k++ {
				v := 0.85*matched.Appearance[k] + 0.15*vec[k]
				merged[k] = v
				normSq += float64(v) * float64(v)
			}
			inv := float32(1.0 / math.Max(math.Sqrt(normSq), 1e-8))
			blob := make([]byte, dim*4)
			for k := 0; k < dim; k++ {
				merged[k] *= inv
				binary.LittleEndian.PutUint32(blob[k*4:(k+1)*4], math.Float32bits(merged[k]))
			}
			if _, uErr := s.db.ExecContext(ctx, `UPDATE characters SET appearance_blob = ? WHERE id = ?`, blob, matched.ID); uErr != nil {
				return Character{}, uErr
			}
			matched.Appearance = merged
		}
		return matched, nil
	}

	nextOrdinal := 1
	for _, ch := range chars {
		if strings.HasPrefix(ch.ClusterKey, "char_") {
			if n, pErr := strconv.Atoi(strings.TrimPrefix(ch.ClusterKey, "char_")); pErr == nil && n >= nextOrdinal {
				nextOrdinal = n + 1
			}
		}
	}
	if len(chars)+1 > nextOrdinal {
		nextOrdinal = len(chars) + 1
	}
	clusterKey := fmt.Sprintf("char_%02d", nextOrdinal)
	defaultName := fmt.Sprintf("角色#%d", nextOrdinal)
	res, err := s.db.ExecContext(ctx, `
		INSERT INTO characters(work_id, cluster_key, name_raw, name_target, first_person, speech_style, appearance_blob)
		VALUES(?, ?, '', ?, '', '', ?)
	`, workID, clusterKey, defaultName, rawBytes)
	if err != nil {
		return Character{}, err
	}
	id, err := res.LastInsertId()
	if err != nil {
		return Character{}, err
	}
	return Character{
		ID:         id,
		WorkID:     workID,
		ClusterKey: clusterKey,
		NameTarget: defaultName,
		Appearance: vec,
	}, nil
}

func (s *Store) ListCharacters(ctx context.Context, workID int64) ([]Character, error) {
	rows, err := s.readDB.QueryContext(ctx, `
		SELECT id, work_id, cluster_key, name_raw, name_target, first_person, speech_style, appearance_blob
		FROM characters WHERE work_id = ? ORDER BY id ASC
	`, workID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []Character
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
		_, err := s.db.ExecContext(ctx, `
			UPDATE characters SET name_raw = ?, name_target = ?, first_person = ?, speech_style = ?
			WHERE id = ? AND work_id = ?
		`, c.NameRaw, c.NameTarget, c.FirstPerson, c.SpeechStyle, c.ID, c.WorkID)
		return c.ID, err
	}
	if c.ClusterKey == "" {
		c.ClusterKey = fmt.Sprintf("manual_%d", time.Now().UnixNano()%100000)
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
	if err != nil {
		return err
	}
	n, _ := res.RowsAffected()
	if n == 0 {
		return sql.ErrNoRows
	}
	return nil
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
	if err != nil {
		return err
	}
	n, _ := res.RowsAffected()
	if n == 0 {
		return sql.ErrNoRows
	}
	return nil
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
	rows, err := s.readDB.QueryContext(ctx, `
		SELECT id, work_id, source_term, target_term, ruby_override, notes
		FROM glossary_terms WHERE work_id = ? ORDER BY length(source_term) DESC, id ASC
	`, workID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []GlossaryTerm
	for rows.Next() {
		var g GlossaryTerm
		if err := rows.Scan(&g.ID, &g.WorkID, &g.SourceTerm, &g.TargetTerm, &g.RubyOverride, &g.Notes); err != nil {
			return nil, err
		}
		out = append(out, g)
	}
	return out, rows.Err()
}

func (s *Store) UpsertRelation(ctx context.Context, r CharacterRelation) error {
	_, err := s.db.ExecContext(ctx, `
		INSERT INTO character_relations(work_id, from_char_id, to_char_id, honorific_target, register_note)
		VALUES(?, ?, ?, ?, ?)
		ON CONFLICT(work_id, from_char_id, to_char_id) DO UPDATE SET
			honorific_target = excluded.honorific_target,
			register_note = excluded.register_note
	`, r.WorkID, r.FromCharID, r.ToCharID, r.HonorificTarget, r.RegisterNote)
	return err
}

func (s *Store) DeleteRelation(ctx context.Context, workID, fromCharID, toCharID int64) error {
	res, err := s.db.ExecContext(ctx, `
		DELETE FROM character_relations
		WHERE work_id = ? AND from_char_id = ? AND to_char_id = ?
	`, workID, fromCharID, toCharID)
	if err != nil {
		return err
	}
	n, _ := res.RowsAffected()
	if n == 0 {
		return sql.ErrNoRows
	}
	return nil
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
	_, err := s.db.ExecContext(ctx, `
		INSERT OR IGNORE INTO character_relations(work_id, from_char_id, to_char_id, honorific_target, register_note)
		VALUES(?, ?, ?, ?, ?)
	`, r.WorkID, r.FromCharID, r.ToCharID, strings.TrimSpace(r.HonorificTarget), strings.TrimSpace(r.RegisterNote))
	return err
}

// UpsertCharacterByName records or enriches a named character discovered during chapter
// planning. Manually populated fields on an existing character are preserved.
func (s *Store) UpsertCharacterByName(
	ctx context.Context,
	workID int64,
	nameRaw, nameTarget, firstPerson, speechStyle string,
) (Character, error) {
	s.speakerMu.Lock()
	defer s.speakerMu.Unlock()

	nameRaw = strings.TrimSpace(nameRaw)
	nameTarget = strings.TrimSpace(nameTarget)
	firstPerson = strings.TrimSpace(firstPerson)
	speechStyle = strings.TrimSpace(speechStyle)
	if nameRaw == "" && nameTarget == "" {
		return Character{}, nil
	}
	chars, err := s.ListCharacters(ctx, workID)
	if err != nil {
		return Character{}, err
	}
	for _, ch := range chars {
		rawMatch := nameRaw != "" && strings.EqualFold(strings.TrimSpace(ch.NameRaw), nameRaw)
		tgtMatch := nameTarget != "" && strings.EqualFold(strings.TrimSpace(ch.NameTarget), nameTarget)
		if !rawMatch && !tgtMatch {
			continue
		}
		updated := ch
		changed := false
		if strings.TrimSpace(updated.NameRaw) == "" && nameRaw != "" {
			updated.NameRaw = nameRaw
			changed = true
		}
		if (strings.TrimSpace(updated.NameTarget) == "" || strings.HasPrefix(updated.NameTarget, "角色#")) && nameTarget != "" {
			updated.NameTarget = nameTarget
			changed = true
		}
		if strings.TrimSpace(updated.FirstPerson) == "" && firstPerson != "" {
			updated.FirstPerson = firstPerson
			changed = true
		}
		if strings.TrimSpace(updated.SpeechStyle) == "" && speechStyle != "" {
			updated.SpeechStyle = speechStyle
			changed = true
		}
		if changed {
			if _, err := s.UpsertCharacter(ctx, updated); err != nil {
				return Character{}, err
			}
		}
		return updated, nil
	}
	seed := nameRaw
	if seed == "" {
		seed = nameTarget
	}
	sum := blake3.Sum256([]byte(strings.ToLower(seed)))
	clusterKey := "cast_" + hex.EncodeToString(sum[:4])
	if nameTarget == "" {
		nameTarget = nameRaw
	}
	ch := Character{
		WorkID:      workID,
		ClusterKey:  clusterKey,
		NameRaw:     nameRaw,
		NameTarget:  nameTarget,
		FirstPerson: firstPerson,
		SpeechStyle: speechStyle,
	}
	id, err := s.UpsertCharacter(ctx, ch)
	if err != nil {
		return Character{}, err
	}
	ch.ID = id
	return ch, nil
}

// GetChapterSummary returns the persisted rolling story summary for a work chapter,
// falling back to the most recent summary in the same work when starting a new chapter.
func (s *Store) GetChapterSummary(ctx context.Context, workID int64, chapterTitle string) (string, error) {
	var summary string
	err := s.readDB.QueryRowContext(ctx, `
		SELECT summary FROM chapter_summaries WHERE work_id = ? AND chapter_title = ?
	`, workID, chapterTitle).Scan(&summary)
	if err == nil {
		return strings.TrimSpace(summary), nil
	}
	if !errors.Is(err, sql.ErrNoRows) {
		return "", err
	}
	err = s.readDB.QueryRowContext(ctx, `
		SELECT summary FROM chapter_summaries WHERE work_id = ? AND summary <> '' ORDER BY updated_at DESC LIMIT 1
	`, workID).Scan(&summary)
	if errors.Is(err, sql.ErrNoRows) {
		return "", nil
	}
	if err != nil {
		return "", err
	}
	return strings.TrimSpace(summary), nil
}

// UpsertChapterSummary persists the rolling narrative summary for a chapter.
func (s *Store) UpsertChapterSummary(ctx context.Context, workID int64, chapterTitle, summary string) error {
	summary = strings.TrimSpace(summary)
	if summary == "" {
		return nil
	}
	now := time.Now().UTC().Format(time.RFC3339)
	_, err := s.db.ExecContext(ctx, `
		INSERT INTO chapter_summaries(work_id, chapter_title, summary, updated_at)
		VALUES(?, ?, ?, ?)
		ON CONFLICT(work_id, chapter_title) DO UPDATE SET
			summary = excluded.summary,
			updated_at = excluded.updated_at
	`, workID, chapterTitle, summary, now)
	return err
}

// Only completed pages contribute spellings. Prefer a reviewed occurrence,
// then this chapter. Reading a different target language cannot seed names.
func (s *Store) PreviousNameSpellings(ctx context.Context, workID int64, chapter string, before int, lang string) ([]dom.NameBinding, error) {
	rows, err := s.readDB.QueryContext(ctx, `
		SELECT n.source_name,n.target_name
		FROM pages p JOIN page_name_spellings n ON n.page_id=p.id
		WHERE p.work_id=? AND n.target_lang=? AND p.status IN ('translated','reviewed')
			AND (p.chapter_title<>? OR p.page_index<?)
		ORDER BY (p.status='reviewed') DESC,(p.chapter_title=?) DESC,p.page_index DESC,p.id DESC,n.source_name,n.target_name`, workID, lang, chapter, before, chapter)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	seen := make(map[string]bool)
	var names []dom.NameBinding
	for rows.Next() {
		var name dom.NameBinding
		if err := rows.Scan(&name.Source, &name.Target); err != nil {
			return nil, err
		}
		if !seen[name.Source] {
			names = append(names, name)
			seen[name.Source] = true
		}
	}
	return names, rows.Err()
}

type DialogueTurn struct {
	PageIndex  int    `json:"page_index"`
	Speaker    string `json:"speaker"`
	SourceText string `json:"source_text"`
	TargetText string `json:"target_text"`
}

func (s *Store) ensureDialogueTurnsSynced(ctx context.Context, workID int64) error {
	if _, ok := s.syncedWorks.Load(workID); ok {
		return nil
	}
	rows, err := s.readDB.QueryContext(ctx, `
		SELECT p.id, p.chapter_title, p.page_index, p.dom_json
		FROM pages p
		WHERE p.work_id = ? AND p.status IN ('translated', 'reviewed') AND p.total_nodes > 0
		  AND NOT EXISTS (SELECT 1 FROM page_dialogue_turns t WHERE t.page_id = p.id)
	`, workID)
	if err != nil {
		return err
	}
	type legacyPage struct {
		id           int64
		chapterTitle string
		pageIndex    int
		pageDOM      dom.PageDOM
	}
	var toBackfill []legacyPage
	for rows.Next() {
		var lp legacyPage
		var domStr string
		if scanErr := rows.Scan(&lp.id, &lp.chapterTitle, &lp.pageIndex, &domStr); scanErr != nil {
			_ = rows.Close()
			return scanErr
		}
		if uErr := json.Unmarshal([]byte(domStr), &lp.pageDOM); uErr != nil {
			_ = rows.Close()
			return fmt.Errorf("unmarshal legacy dialogue dom for page_id=%d: %w", lp.id, uErr)
		}
		hasPrimary := false
		for _, n := range lp.pageDOM.Nodes {
			if n.Track == "primary" && n.SourceText != "" && n.TargetText != "" {
				hasPrimary = true
				break
			}
		}
		if hasPrimary {
			toBackfill = append(toBackfill, lp)
		}
	}
	if err := rows.Err(); err != nil {
		_ = rows.Close()
		return err
	}
	_ = rows.Close()

	if len(toBackfill) > 0 {
		tx, err := s.db.BeginTx(ctx, nil)
		if err != nil {
			return err
		}
		defer func() { _ = tx.Rollback() }()
		for _, lp := range toBackfill {
			if err := syncPageDialogueTurnsTx(ctx, tx, lp.id, workID, lp.chapterTitle, lp.pageIndex, lp.pageDOM); err != nil {
				return err
			}
		}
		if err := tx.Commit(); err != nil {
			return err
		}
	}
	s.syncedWorks.Store(workID, true)
	return nil
}

// GetRecentChapterDialogue retrieves up to `limit` preceding primary-track dialogue turns from the same
// work and chapter so cross-page sentences and speaker registers remain continuous across page boundaries.
func (s *Store) GetRecentChapterDialogue(ctx context.Context, workID int64, chapterTitle string, beforePageIdx int, limit int) ([]DialogueTurn, error) {
	if limit <= 0 {
		limit = 16
	}
	if err := s.ensureDialogueTurnsSynced(ctx, workID); err != nil {
		return nil, err
	}
	rows, err := s.readDB.QueryContext(ctx, `
		SELECT page_index, speaker_cluster_id, source_text, target_text
		FROM (
			SELECT page_index, reading_order, id, speaker_cluster_id, source_text, target_text
			FROM page_dialogue_turns
			WHERE work_id = ? AND chapter_title = ? AND page_index < ? AND track = 'primary'
			  AND page_index IN (
				  SELECT DISTINCT page_index FROM page_dialogue_turns
				  WHERE work_id = ? AND chapter_title = ? AND page_index < ? AND track = 'primary'
				  ORDER BY page_index DESC LIMIT 6
			  )
			ORDER BY page_index DESC, reading_order DESC, id DESC
			LIMIT ?
		) sub
		ORDER BY page_index ASC, reading_order ASC, id ASC
	`, workID, chapterTitle, beforePageIdx, workID, chapterTitle, beforePageIdx, limit)
	if err != nil {
		return nil, err
	}
	defer rows.Close()

	var turns []DialogueTurn
	for rows.Next() {
		var t DialogueTurn
		if err := rows.Scan(&t.PageIndex, &t.Speaker, &t.SourceText, &t.TargetText); err != nil {
			return nil, err
		}
		turns = append(turns, t)
	}
	return turns, rows.Err()
}

// RecallEpisodicDialogue retrieves recurring terms even within the recent page
// window, where a dense page can push its opening turns out of the dialogue budget.
// Speaker-only recall remains limited to the older context.
func (s *Store) RecallEpisodicDialogue(
	ctx context.Context,
	workID int64,
	chapterTitle string,
	beforePageIdx int,
	speakerIDs []string,
	queryTerms []string,
	limit int,
) ([]DialogueTurn, error) {
	if limit <= 0 {
		limit = 6
	}
	if len(speakerIDs) == 0 && len(queryTerms) == 0 {
		return nil, nil
	}
	if err := s.ensureDialogueTurnsSynced(ctx, workID); err != nil {
		return nil, err
	}

	spkSet := make(map[string]bool, len(speakerIDs))
	for _, id := range speakerIDs {
		if id != "" {
			spkSet[id] = true
		}
	}
	var cleanTerms []string
	seenTerm := make(map[string]bool, len(queryTerms))
	for _, term := range queryTerms {
		term = strings.ToLower(strings.TrimSpace(term))
		if len([]rune(term)) >= 2 && !seenTerm[term] {
			seenTerm[term] = true
			cleanTerms = append(cleanTerms, term)
		}
	}
	if len(spkSet) == 0 && len(cleanTerms) == 0 {
		return nil, nil
	}

	// Determine earliest page_index inside the recent 6-page window of the current chapter.
	cutoffPageIdx := beforePageIdx
	recentRows, err := s.readDB.QueryContext(ctx, `
		SELECT DISTINCT page_index FROM page_dialogue_turns
		WHERE work_id = ? AND chapter_title = ? AND page_index < ? AND track = 'primary'
		ORDER BY page_index DESC LIMIT 6
	`, workID, chapterTitle, beforePageIdx)
	if err != nil {
		return nil, err
	}
	for recentRows.Next() {
		var pIdx int
		if sErr := recentRows.Scan(&pIdx); sErr != nil {
			_ = recentRows.Close()
			return nil, sErr
		}
		if pIdx < cutoffPageIdx {
			cutoffPageIdx = pIdx
		}
	}
	if err := recentRows.Err(); err != nil {
		_ = recentRows.Close()
		return nil, err
	}
	_ = recentRows.Close()

	searchBefore := cutoffPageIdx
	if len(cleanTerms) > 0 {
		searchBefore = beforePageIdx
	}
	rows, err := s.readDB.QueryContext(ctx, `
		SELECT chapter_title, page_index, reading_order, speaker_cluster_id, source_text, target_text
		FROM page_dialogue_turns
		WHERE work_id = ? AND track = 'primary'
		  AND ((chapter_title = ? AND page_index < ?) OR (chapter_title != ?))
		ORDER BY page_index DESC, reading_order DESC, id DESC
		LIMIT 400
	`, workID, chapterTitle, searchBefore, chapterTitle)
	if err != nil {
		return nil, err
	}
	defer rows.Close()

	type scoredTurn struct {
		turn         DialogueTurn
		chapter      string
		readingOrder int
		score        int
		seq          int
	}
	var candidates []scoredTurn
	seq := 0
	for rows.Next() {
		var chTitle string
		var pIdx, rOrd int
		var spk, srcTxt, tgtTxt string
		if err := rows.Scan(&chTitle, &pIdx, &rOrd, &spk, &srcTxt, &tgtTxt); err != nil {
			return nil, err
		}
		if chTitle != chapterTitle && archive.NaturalLess(chapterTitle, chTitle) {
			continue
		}
		score := 0
		if spk != "" && spkSet[spk] && (chTitle != chapterTitle || pIdx < cutoffPageIdx) {
			score += 3
		}
		normalized := strings.ToLower(srcTxt)
		for _, term := range cleanTerms {
			if containsDialogueTerm(normalized, term) {
				score += 3 + utf8.RuneCountInString(term)
			}
		}
		if score > 0 {
			candidates = append(candidates, scoredTurn{
				turn: DialogueTurn{
					PageIndex:  pIdx,
					Speaker:    spk,
					SourceText: srcTxt,
					TargetText: tgtTxt,
				},
				chapter:      chTitle,
				readingOrder: rOrd,
				score:        score,
				seq:          seq,
			})
			seq++
		}
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	if len(candidates) == 0 {
		return nil, nil
	}

	sort.SliceStable(candidates, func(i, j int) bool {
		if candidates[i].score != candidates[j].score {
			return candidates[i].score > candidates[j].score
		}
		return candidates[i].seq < candidates[j].seq
	})
	if len(candidates) > limit {
		candidates = candidates[:limit]
	}
	sort.SliceStable(candidates, func(i, j int) bool {
		a, b := candidates[i], candidates[j]
		if a.chapter != b.chapter {
			return archive.NaturalLess(a.chapter, b.chapter)
		}
		if a.turn.PageIndex != b.turn.PageIndex {
			return a.turn.PageIndex < b.turn.PageIndex
		}
		return a.readingOrder < b.readingOrder
	})

	out := make([]DialogueTurn, len(candidates))
	for i, c := range candidates {
		out[i] = c.turn
	}
	return out, nil
}

func containsDialogueTerm(source, term string) bool {
	first, _ := utf8.DecodeRuneInString(term)
	if !unicode.In(first, unicode.Latin) {
		return strings.Contains(source, term)
	}
	for start := 0; start < len(source); {
		relative := strings.Index(source[start:], term)
		if relative < 0 {
			return false
		}
		left := start + relative
		right := left + len(term)
		prev, _ := utf8.DecodeLastRuneInString(source[:left])
		next, _ := utf8.DecodeRuneInString(source[right:])
		if !unicode.In(prev, unicode.Latin, unicode.Digit) && !unicode.In(next, unicode.Latin, unicode.Digit) {
			return true
		}
		_, size := utf8.DecodeRuneInString(source[left:])
		start = left + size
	}
	return false
}

func (s *Store) ListRelations(ctx context.Context, workID int64) ([]CharacterRelation, error) {
	rows, err := s.readDB.QueryContext(ctx, `
		SELECT work_id, from_char_id, to_char_id, honorific_target, register_note
		FROM character_relations WHERE work_id = ?
	`, workID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []CharacterRelation
	for rows.Next() {
		var r CharacterRelation
		if err := rows.Scan(&r.WorkID, &r.FromCharID, &r.ToCharID, &r.HonorificTarget, &r.RegisterNote); err != nil {
			return nil, err
		}
		out = append(out, r)
	}
	return out, rows.Err()
}

func (s *Store) GetStats(ctx context.Context) (Stats, error) {
	var st Stats
	if err := s.readDB.QueryRowContext(ctx, `SELECT COUNT(*) FROM works`).Scan(&st.Works); err != nil {
		return Stats{}, err
	}
	if err := s.readDB.QueryRowContext(ctx, `SELECT COUNT(*) FROM pages`).Scan(&st.Pages); err != nil {
		return Stats{}, err
	}
	if err := s.readDB.QueryRowContext(ctx, `SELECT COUNT(*) FROM pages WHERE needs_review = 1`).Scan(&st.NeedsReview); err != nil {
		return Stats{}, err
	}
	if err := s.readDB.QueryRowContext(ctx, `SELECT COUNT(*) FROM characters`).Scan(&st.Characters); err != nil {
		return Stats{}, err
	}
	if err := s.readDB.QueryRowContext(ctx, `SELECT COUNT(*) FROM glossary_terms`).Scan(&st.GlossarySize); err != nil {
		return Stats{}, err
	}
	return st, nil
}
