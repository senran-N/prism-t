package server

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"net/http"
	"net/url"
	"strconv"
	"strings"

	"prism-t/internal/apperr"
	"prism-t/internal/dom"
	"prism-t/internal/narrative"
	"prism-t/internal/source"
	"prism-t/internal/store"
)

func (s *Server) sourceClient() *source.Client {
	s.mu.RLock()
	cl := s.srcClient
	s.mu.RUnlock()
	if cl != nil {
		return cl
	}
	return source.NewClient()
}

// ==================== Work & Page Deletion / Rename ====================

func (s *Server) handleDeleteWork(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	if err := s.store.DeleteWork(r.Context(), workID); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			writeErr(w, http.StatusNotFound, "work not found")
			return
		}
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true, "work_id": workID})
}

func (s *Server) handleRenameWork(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	var req struct {
		Title string `json:"title"`
	}
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid json: "+err.Error())
		return
	}
	work, err := s.store.RenameWork(r.Context(), workID, req.Title)
	if err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			writeErr(w, http.StatusNotFound, "work not found")
			return
		}
		writeFailure(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, http.StatusOK, work)
}

func (s *Server) handleDeletePage(w http.ResponseWriter, r *http.Request) {
	pageID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return
	}
	workID, err := s.store.DeletePage(r.Context(), pageID)
	if err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			writeErr(w, http.StatusNotFound, "page not found")
			return
		}
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true, "page_id": pageID, "work_id": workID})
}

// handleTranslateSingleBox translates one user-drawn bounding box on a stored page using vision LLM.
func (s *Server) handleTranslateSingleBox(w http.ResponseWriter, r *http.Request) {
	pageID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return
	}
	if !s.compiler.HasBackend() {
		writeJSON(w, narrative.ErrNoTranslationBackend.Status, narrative.ErrNoTranslationBackend)
		return
	}
	var req struct {
		BBox        []int  `json:"bbox"`
		Orientation string `json:"orientation"`
		TargetLang  string `json:"target_lang"`
	}
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid json: "+err.Error())
		return
	}
	if len(req.BBox) != 4 || req.BBox[2] < 6 || req.BBox[3] < 6 {
		writeErr(w, http.StatusBadRequest, "bbox must be [x, y, w, h] with w,h >= 6")
		return
	}
	rec, err := s.store.GetPage(r.Context(), pageID)
	if err != nil {
		writeFailure(w, http.StatusNotFound, err)
		return
	}
	lang := strings.TrimSpace(req.TargetLang)
	if lang == "" {
		lang = s.currentConfig().TargetLang
	}
	orient := strings.TrimSpace(req.Orientation)
	if orient == "" {
		if req.BBox[3] > req.BBox[2] {
			orient = "vertical"
		} else {
			orient = "horizontal"
		}
	}
	tempDOM := rec.DOM
	tempDOM.Nodes = []dom.TextNode{{
		ID:           "manual_probe",
		ReadingOrder: 0,
		BBox:         req.BBox,
		BubbleKind:   "speech_oval",
		Style: dom.StyleSpec{
			Orientation:  orient,
			FontCategory: "gothic",
		},
	}}
	if err := s.compiler.CompilePageTranslations(
		r.Context(),
		s.store,
		rec.Summary.WorkID,
		rec.Summary.ChapterTitle,
		rec.Summary.PageIndex,
		lang,
		&tempDOM,
		rec.RawPNG,
	); err != nil {
		writeFailure(w, http.StatusBadGateway, err)
		return
	}
	if len(tempDOM.Nodes) == 0 {
		writeJSON(w, http.StatusOK, map[string]any{
			"is_text":     false,
			"source_text": "",
			"target_text": "",
		})
		return
	}
	n := tempDOM.Nodes[0]
	writeJSON(w, http.StatusOK, map[string]any{
		"is_text":         true,
		"source_text":     n.SourceText,
		"target_text":     n.TargetText,
		"target_segments": n.TargetSegments,
	})
}

// ==================== Comic Sources CRUD & Probe ====================

func (s *Server) handleListSources(w http.ResponseWriter, r *http.Request) {
	saved, err := s.store.ListComicSources(r.Context())
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	if saved == nil {
		saved = []store.ComicSource{}
	}
	for i := range saved {
		saved[i] = publicSource(saved[i])
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"sources": saved,
		"builtin": []map[string]any{
			{
				"kind":        "mangadex",
				"name":        "MangaDex 公开漫源 (API v5)",
				"base_url":    source.DefaultMangaDexBase,
				"description": "按书名搜索或粘贴 MangaDex 漫画/章节链接，支持边下载边翻译。",
			},
			{
				"kind":        "opds",
				"name":        "OPDS / JSON 自定义书源",
				"base_url":    "",
				"description": "浏览 OPDS 目录、CBZ 获取链接或包含章节和图片的 JSON 清单。",
			},
			{
				"kind":        "direct_urls",
				"name":        "直链 / 远程 CBZ / 图集网页",
				"base_url":    "",
				"description": "直接粘贴图片 URL 列表、远程 .cbz/.zip 链接或单话图集网页。",
			},
		},
	})
}

func publicSource(cs store.ComicSource) store.ComicSource {
	cs.Headers = nil
	// The daemon resolves the original URL from source_id, including a signed query if present.
	cs.BaseURL = apperr.SafeMessage(cs.BaseURL)
	return cs
}

func validSourceProfile(profile string) bool {
	switch profile {
	case "", "auto", "webtoon_vertical", "manga_rtl", "comic_ltr":
		return true
	}
	return false
}

func (s *Server) sourceSession(ctx context.Context, id int64, requestHeaders map[string]string, entryURL string) (*source.Client, store.ComicSource, error) {
	var cs store.ComicSource
	if id < 0 {
		return nil, cs, apperr.New(400, "invalid_request", "invalid source id")
	}
	client := s.sourceClient()
	if id > 0 {
		var err error
		cs, err = s.store.GetComicSource(ctx, id)
		if errors.Is(err, sql.ErrNoRows) {
			return nil, cs, apperr.New(404, "source_not_found", "saved source no longer exists")
		}
		if err != nil {
			return nil, cs, err
		}
		if len(requestHeaders) == 0 {
			requestHeaders = cs.Headers
		}
		entryURL = cs.BaseURL
		// Relative links in an older catalog URL must not copy its Basic credentials.
		if u, err := url.Parse(cs.BaseURL); err == nil && u.User != nil {
			u.User = nil
			cs.BaseURL = u.String()
		}
	}
	first, _, _ := strings.Cut(strings.TrimSpace(entryURL), "\n")
	if len(requestHeaders) > 0 {
		if _, err := source.ValidateHTTPURL(first); err != nil {
			return nil, cs, apperr.New(400, "invalid_request", "source headers require an HTTP source address")
		}
	}
	client = client.WithOriginHeaders(first, requestHeaders)
	return client, cs, nil
}

func (s *Server) handleCreateSource(w http.ResponseWriter, r *http.Request) {
	var req store.ComicSource
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid json: "+err.Error())
		return
	}
	if _, err := source.ValidateHTTPURL(req.BaseURL); err != nil {
		writeFailure(w, http.StatusBadRequest, err)
		return
	}
	req.Kind = strings.ToLower(strings.TrimSpace(req.Kind))
	switch req.Kind {
	case "", "opds", "json_manifest", "direct", "direct_urls", "mangadex":
	default:
		writeErr(w, http.StatusBadRequest, "unsupported saved source kind")
		return
	}
	if !validSourceProfile(req.DefaultProfile) {
		writeErr(w, http.StatusBadRequest, "unsupported source reading format")
		return
	}
	created, err := s.store.CreateComicSource(r.Context(), req)
	if err != nil {
		writeFailure(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, http.StatusOK, publicSource(created))
}

func (s *Server) handleDeleteSource(w http.ResponseWriter, r *http.Request) {
	id, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil {
		writeErr(w, http.StatusBadRequest, "invalid source id")
		return
	}
	if err := s.store.DeleteComicSource(r.Context(), id); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			writeErr(w, http.StatusNotFound, "source not found")
			return
		}
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true, "id": id})
}

func (s *Server) handleProbeSource(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Kind      string            `json:"kind"` // "mangadex_search" | "mangadex_chapters" | "opds" | "direct"
		Query     string            `json:"query"`
		URL       string            `json:"url"`
		MangaID   string            `json:"manga_id"`
		Language  string            `json:"language"`
		Headers   map[string]string `json:"headers"`
		SourceID  int64             `json:"source_id"`
		DataSaver bool              `json:"data_saver"`
		Offset    int               `json:"offset"`
	}
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid json: "+err.Error())
		return
	}

	kind := strings.ToLower(strings.TrimSpace(req.Kind))
	targetURL := strings.TrimSpace(req.URL)
	entry := targetURL
	if entry == "" {
		entry = strings.TrimSpace(req.Query)
	}
	if kind == "mangadex_search" || kind == "mangadex_chapters" || kind == "mangadex" {
		entry = source.DefaultMangaDexBase
	}
	cl, saved, err := s.sourceSession(r.Context(), req.SourceID, req.Headers, entry)
	if err != nil {
		writeFailure(w, 500, err)
		return
	}
	if targetURL == "" {
		targetURL = saved.BaseURL
	}
	if kind == "" {
		kind = saved.Kind
	}
	if req.Offset < 0 {
		writeErr(w, 400, "offset must be non-negative")
		return
	}
	opts := source.BrowseOptions{Language: strings.TrimSpace(req.Language), DataSaver: req.DataSaver, Offset: req.Offset}
	var res source.BrowseResult
	switch kind {
	case "mangadex_search", "mangadex":
		q := strings.TrimSpace(req.Query)
		if q == "" {
			q = targetURL
		}
		opts.Limit = 12
		res, err = cl.BrowseMangaDex(r.Context(), q, opts)
	case "mangadex_chapters":
		id := strings.TrimSpace(req.MangaID)
		if id == "" {
			id = targetURL
		}
		res, err = cl.BrowseMangaDexChapters(r.Context(), id, opts)
	case "opds", "json_manifest":
		if _, err := source.ValidateHTTPURL(targetURL); err != nil {
			writeFailure(w, 400, err)
			return
		}
		res, err = cl.BrowseOPDSOrJSON(r.Context(), targetURL, nil)
	case "", "direct", "direct_urls", "direct_archive", "direct_gallery", "webtoon", "xkcd":
		input := strings.TrimSpace(req.URL)
		if input == "" {
			input = strings.TrimSpace(req.Query)
		}
		if input == "" {
			input = saved.BaseURL
		}
		if input == "" {
			writeErr(w, 400, "enter a chapter, catalog, archive or image URL")
			return
		}
		res, err = cl.BrowseDirect(r.Context(), input, nil, opts)
	default:
		writeErr(w, 400, "unsupported source probe kind")
		return
	}
	if err != nil {
		writeFailure(w, http.StatusBadGateway, err)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleProxyCover(w http.ResponseWriter, r *http.Request) {
	imgURL := strings.TrimSpace(r.URL.Query().Get("url"))
	if imgURL == "" {
		writeErr(w, http.StatusBadRequest, "url query parameter is required")
		return
	}
	data, ct, err := s.sourceClient().ProxyImage(r.Context(), imgURL, nil)
	if err != nil {
		writeFailure(w, http.StatusBadGateway, err)
		return
	}
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.Header().Set("Content-Type", ct)
	w.Header().Set("Cache-Control", "public, max-age=3600")
	_, _ = w.Write(data)
}
