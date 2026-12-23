package server

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"io"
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
	if !s.compiler.Config().LLMVision {
		writeFailure(w, http.StatusUnprocessableEntity, apperr.New(422, "vision_required", "请在模型设置中选择支持图片的模型并开启「结合画面翻译」"))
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
	// This crop is a preview. Do not reuse the page's checkpoints or mutate its nodes.
	tempDOM := dom.PageDOM{Width: rec.DOM.Width, Height: rec.DOM.Height, FormatProfile: rec.DOM.FormatProfile}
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
		narrative.WithPageCompileOptions(r.Context(), narrative.PageCompileOptions{Preview: true, TargetLang: lang}),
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
		"is_text":              true,
		"source_text":          n.SourceText,
		"target_text":          n.TargetText,
		"target_segments":      n.TargetSegments,
		"detected_source_lang": narrative.DetectSourceLanguage(n.SourceText),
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
		if cs.Kind == "plugin" {
			plugin, e := source.ParsePlugin(cs.PluginScript)
			if e != nil {
				return nil, cs, e
			}
			return plugin.Client(client), cs, nil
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

func (s *Server) handleInstallPlugin(w http.ResponseWriter, r *http.Request) {
	script, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 256<<10))
	if err != nil {
		writeErr(w, 413, "plugin exceeds 256 KiB")
		return
	}
	plugin, err := source.ParsePlugin(string(script))
	if err != nil {
		writeErr(w, 400, err.Error())
		return
	}
	if !validSourceProfile(plugin.Profile) {
		writeErr(w, 400, "unsupported plugin @profile")
		return
	}
	if r.URL.Query().Get("inspect") == "1" {
		origins := make([]string, 0, len(plugin.Origins))
		for _, u := range plugin.Origins {
			origins = append(origins, u.Scheme+"://"+u.Host)
		}
		writeJSON(w, 200, map[string]any{"name": plugin.Name, "origins": origins})
		return
	}
	if err = plugin.Validate(r.Context()); err != nil {
		writeErr(w, 400, "JavaScript: "+err.Error())
		return
	}
	cs, err := s.store.CreateComicSource(r.Context(), store.ComicSource{Name: plugin.Name, Kind: "plugin", BaseURL: plugin.BaseURL, DefaultProfile: plugin.Profile, PluginScript: plugin.Script})
	if err != nil {
		writeFailure(w, 500, err)
		return
	}
	writeJSON(w, 200, publicSource(cs))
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
	case "", "opds", "json_manifest", "direct", "direct_urls":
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
		Action   string            `json:"action"`
		ItemID   string            `json:"id"`
		Kind     string            `json:"kind"`
		Query    string            `json:"query"`
		URL      string            `json:"url"`
		Language string            `json:"language"`
		Headers  map[string]string `json:"headers"`
		SourceID int64             `json:"source_id"`
		Offset   int               `json:"offset"`
	}
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid json: "+err.Error())
		return
	}

	kind := strings.ToLower(strings.TrimSpace(req.Kind))
	targetURL := strings.TrimSpace(req.URL)
	if req.Action == "search" && req.SourceID <= 0 {
		writeErr(w, 400, "select a saved source to search")
		return
	}
	cl, saved, err := s.sourceSession(r.Context(), req.SourceID, req.Headers, targetURL)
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
	var res source.BrowseResult
	if saved.Kind == "plugin" {
		kind = "plugin"
	}
	switch kind {
	case "plugin":
		plugin, e := source.ParsePlugin(saved.PluginScript)
		if e != nil {
			writeErr(w, 400, "select an installed plugin")
			return
		}
		res, err = plugin.Browse(r.Context(), s.sourceClient(), source.PluginRequest{Action: req.Action, ID: req.ItemID, Query: req.Query, Offset: req.Offset, Language: req.Language})
	case "opds", "json_manifest":
		if _, err := source.ValidateHTTPURL(targetURL); err != nil {
			writeFailure(w, 400, err)
			return
		}
		res, err = cl.BrowseOPDSOrJSON(r.Context(), targetURL, nil)
	case "", "direct", "direct_urls", "direct_archive", "direct_gallery":
		res, err = cl.ResolveDirectInput(r.Context(), targetURL, nil)
	default:
		writeErr(w, 400, "unsupported source probe kind")
		return
	}
	if err != nil {
		writeFailure(w, http.StatusBadGateway, err)
		return
	}
	// Saved OPDS feeds and direct catalogs may have no search API. Filter the
	// current feed page locally; keep its next link and never send search terms as URLs.
	if req.Action == "search" && saved.ID > 0 && saved.Kind != "plugin" {
		q := strings.ToLower(strings.TrimSpace(req.Query))
		comics := res.Comics[:0]
		for _, v := range res.Comics {
			if strings.Contains(strings.ToLower(v.Title), q) {
				comics = append(comics, v)
			}
		}
		res.Comics = comics
		chapters := res.Chapters[:0]
		for _, v := range res.Chapters {
			if strings.Contains(strings.ToLower(v.Title), q) {
				chapters = append(chapters, v)
			}
		}
		res.Chapters = chapters
		if (len(res.Pages) > 0 || res.ArchiveURL != "") && !strings.Contains(strings.ToLower(res.Title+" "+saved.Name), q) {
			res = source.BrowseResult{Kind: "comics", SourceKind: res.SourceKind}
		}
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
