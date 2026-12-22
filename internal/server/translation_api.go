package server

import (
	"bytes"
	"encoding/csv"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"sort"
	"strconv"
	"strings"

	"prism-t/internal/apperr"
	"prism-t/internal/dom"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

func (s *Server) handleListTranslationStyles(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"styles": narrative.BuiltinTranslationStyles(),
	})
}

func (s *Server) handleDetectLanguage(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Text string `json:"text"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 2<<20)).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid JSON payload: "+err.Error())
		return
	}
	if strings.TrimSpace(req.Text) == "" {
		writeErr(w, http.StatusBadRequest, "text is required")
		return
	}
	detected := narrative.DetectSourceLanguage(req.Text)
	writeJSON(w, http.StatusOK, map[string]any{
		"detected_source_lang": detected,
	})
}

func (s *Server) loadWorkGlossaryBriefs(r *http.Request, workID int64, extra []narrative.GlossaryBrief) []narrative.GlossaryBrief {
	merged := make([]narrative.GlossaryBrief, 0, len(extra))
	if workID > 0 && s.store != nil {
		if terms, err := s.store.ListGlossary(r.Context(), workID); err == nil {
			for _, g := range terms {
				merged = append(merged, narrative.GlossaryBrief{
					Source: g.SourceTerm,
					Target: g.TargetTerm,
					Notes:  g.Notes,
				})
			}
		}
	}
	merged = append(merged, extra...)
	return merged
}

// handleTranslateText translates free-form text or a batch of segments with optional SSE streaming.
func (s *Server) handleTranslateText(w http.ResponseWriter, r *http.Request) {
	var req struct {
		narrative.TextTranslationRequest
		WorkID int64 `json:"work_id,omitempty"`
		Stream bool  `json:"stream,omitempty"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 4<<20)).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid JSON payload: "+err.Error())
		return
	}
	req.Glossary = s.loadWorkGlossaryBriefs(r, req.WorkID, req.Glossary)

	wantStream := req.Stream || r.URL.Query().Get("stream") == "1" || strings.EqualFold(r.URL.Query().Get("stream"), "true")
	if !wantStream {
		res, err := s.compiler.TranslateText(r.Context(), req.TextTranslationRequest)
		if err != nil {
			writeFailure(w, http.StatusBadGateway, err)
			return
		}
		writeJSON(w, http.StatusOK, res)
		return
	}

	if _, ok := w.(http.Flusher); !ok {
		writeErr(w, http.StatusInternalServerError, "streaming unsupported")
		return
	}
	stream := http.NewResponseController(w)
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache, no-transform")
	w.Header().Set("Connection", "keep-alive")
	w.Header().Set("X-Accel-Buffering", "no")

	sendEvent := func(eventName string, payload any) {
		raw, err := json.Marshal(payload)
		if err != nil {
			return
		}
		_, _ = fmt.Fprintf(w, "event: %s\ndata: %s\n\n", eventName, raw)
		_ = stream.Flush()
	}

	ctx := narrative.WithStreamDeltaCallback(r.Context(), func(delta string) {
		sendEvent("delta", map[string]string{"content": delta})
	})
	res, err := s.compiler.TranslateText(ctx, req.TextTranslationRequest)
	if err != nil {
		failure := apperr.From(err, http.StatusBadGateway)
		sendEvent("error", failure)
		return
	}
	sendEvent("result", res)
}

func (s *Server) handleTranslateAlternatives(w http.ResponseWriter, r *http.Request) {
	var req struct {
		narrative.AlternativesRequest
		WorkID int64 `json:"work_id,omitempty"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 2<<20)).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid JSON payload: "+err.Error())
		return
	}
	req.Glossary = s.loadWorkGlossaryBriefs(r, req.WorkID, req.Glossary)
	res, err := s.compiler.SuggestAlternatives(r.Context(), req.AlternativesRequest)
	if err != nil {
		writeFailure(w, http.StatusBadGateway, err)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleRefinePageNode(w http.ResponseWriter, r *http.Request) {
	pageID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || pageID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return
	}
	nodeID := strings.TrimSpace(r.PathValue("nodeId"))
	if nodeID == "" {
		writeErr(w, http.StatusBadRequest, "invalid node id")
		return
	}
	var req narrative.NodeRefineRequest
	if r.Body != nil {
		if dErr := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&req); dErr != nil && dErr != io.EOF {
			writeErr(w, http.StatusBadRequest, "invalid JSON payload: "+dErr.Error())
			return
		}
	}
	req.NodeID = nodeID
	rec, err := s.store.GetPage(r.Context(), pageID)
	if err != nil {
		writeErr(w, http.StatusNotFound, "page not found")
		return
	}
	res, err := s.compiler.RefineNode(
		r.Context(),
		s.store,
		rec.Summary.WorkID,
		rec.Summary.ChapterTitle,
		rec.Summary.PageIndex,
		&rec.DOM,
		req,
	)
	if err != nil {
		writeFailure(w, http.StatusBadGateway, err)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handlePageNodeAlternatives(w http.ResponseWriter, r *http.Request) {
	pageID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || pageID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return
	}
	nodeID := strings.TrimSpace(r.PathValue("nodeId"))
	if nodeID == "" {
		writeErr(w, http.StatusBadRequest, "invalid node id")
		return
	}
	var req struct {
		TargetLang string `json:"target_lang,omitempty"`
		Style      string `json:"style,omitempty"`
		Context    string `json:"context,omitempty"`
		Count      int    `json:"count,omitempty"`
		SkipCache  bool   `json:"skip_cache,omitempty"`
	}
	if r.Body != nil {
		if dErr := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&req); dErr != nil && dErr != io.EOF {
			writeErr(w, http.StatusBadRequest, "invalid JSON payload: "+dErr.Error())
			return
		}
	}
	rec, err := s.store.GetPage(r.Context(), pageID)
	if err != nil {
		writeErr(w, http.StatusNotFound, "page not found")
		return
	}
	var targetNode *dom.TextNode
	for i := range rec.DOM.Nodes {
		if rec.DOM.Nodes[i].ID == nodeID {
			targetNode = &rec.DOM.Nodes[i]
			break
		}
	}
	if targetNode == nil {
		writeErr(w, http.StatusNotFound, "node not found on page")
		return
	}
	targetLang := strings.TrimSpace(req.TargetLang)
	if targetLang == "" {
		targetLang = rec.DOM.TargetLang
	}
	res, err := s.compiler.SuggestAlternatives(r.Context(), narrative.AlternativesRequest{
		SourceText:  targetNode.SourceText,
		CurrentText: targetNode.TargetText,
		SourceLang:  rec.DOM.SourceLang,
		TargetLang:  targetLang,
		Style:       req.Style,
		Context:     req.Context,
		Glossary:    s.loadWorkGlossaryBriefs(r, rec.Summary.WorkID, nil),
		Count:       req.Count,
		SkipCache:   req.SkipCache,
	})
	if err != nil {
		writeFailure(w, http.StatusBadGateway, err)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleExportGlossary(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	format := r.URL.Query().Get("format")
	normFormat, err := narrative.NormalizeGlossaryFormat(format)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	terms, err := s.store.ListGlossary(r.Context(), workID)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	data, contentType, err := narrative.ExportGlossary(terms, normFormat)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	filename := fmt.Sprintf("work_%d_glossary.%s", workID, normFormat)
	w.Header().Set("Content-Type", contentType)
	w.Header().Set("Content-Disposition", fmt.Sprintf("attachment; filename=%q", filename))
	w.WriteHeader(http.StatusOK)
	_, _ = w.Write(data)
}

func (s *Server) handleImportGlossary(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	format := r.URL.Query().Get("format")
	if format == "" {
		ct := strings.ToLower(r.Header.Get("Content-Type"))
		switch {
		case strings.Contains(ct, "text/tab-separated-values"):
			format = "tsv"
		case strings.Contains(ct, "text/csv"):
			format = "csv"
		default:
			format = "json"
		}
	}
	normFormat, err := narrative.NormalizeGlossaryFormat(format)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	replace := r.URL.Query().Get("replace") == "1" || strings.EqualFold(r.URL.Query().Get("replace"), "true")
	raw, err := io.ReadAll(io.LimitReader(r.Body, 4<<20))
	if err != nil {
		writeErr(w, http.StatusBadRequest, "read glossary payload: "+err.Error())
		return
	}
	terms, err := narrative.ParseGlossary(raw, normFormat)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	imported, err := s.store.ImportGlossaryTerms(r.Context(), workID, terms, replace)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	s.compiler.ClearCache()
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":       true,
		"work_id":  workID,
		"imported": imported,
		"replace":  replace,
		"format":   normFormat,
	})
}

type bilingualScriptEntry struct {
	PageID       int64  `json:"page_id"`
	ChapterTitle string `json:"chapter_title"`
	PageIndex    int    `json:"page_index"`
	Filename     string `json:"filename"`
	NodeID       string `json:"node_id"`
	ReadingOrder int    `json:"reading_order"`
	Panel        *int   `json:"panel,omitempty"`
	Role         string `json:"role"`
	Speaker      string `json:"speaker,omitempty"`
	SourceLang   string `json:"source_lang,omitempty"`
	TargetLang   string `json:"target_lang,omitempty"`
	SourceText   string `json:"source_text"`
	TargetText   string `json:"target_text"`
	KeepOriginal bool   `json:"keep_original,omitempty"`
}

func extractPageScriptEntries(rec store.PageRecord) []bilingualScriptEntry {
	nodes := append([]dom.TextNode(nil), rec.DOM.Nodes...)
	sort.SliceStable(nodes, func(i, j int) bool {
		return nodes[i].ReadingOrder < nodes[j].ReadingOrder
	})
	srcLang := rec.DOM.SourceLang
	if srcLang == "" {
		if det := narrative.DetectPageSourceLanguage(nodes); det.Code != "" && det.Code != "und" {
			srcLang = det.Code
		}
	}
	out := make([]bilingualScriptEntry, 0, len(nodes))
	for _, n := range nodes {
		role := strings.TrimSpace(n.VisualRole)
		if role == "" {
			role = n.BubbleKind
		}
		speaker := strings.TrimSpace(n.SpeakerCue)
		if speaker == "" {
			speaker = strings.TrimSpace(n.SpeakerClusterID)
		}
		out = append(out, bilingualScriptEntry{
			PageID:       rec.Summary.ID,
			ChapterTitle: rec.Summary.ChapterTitle,
			PageIndex:    rec.Summary.PageIndex,
			Filename:     rec.Summary.Filename,
			NodeID:       n.ID,
			ReadingOrder: n.ReadingOrder,
			Panel:        n.PanelIndex,
			Role:         role,
			Speaker:      speaker,
			SourceLang:   srcLang,
			TargetLang:   rec.DOM.TargetLang,
			SourceText:   n.SourceText,
			TargetText:   n.TargetText,
			KeepOriginal: n.KeepOriginal,
		})
	}
	return out
}

func writeBilingualScriptResponse(w http.ResponseWriter, format, baseName string, entries []bilingualScriptEntry) {
	norm := strings.ToLower(strings.TrimSpace(format))
	if norm == "" {
		norm = "json"
	}
	switch norm {
	case "json":
		writeJSON(w, http.StatusOK, map[string]any{
			"count":   len(entries),
			"entries": entries,
		})
	case "markdown", "md":
		var sb strings.Builder
		sb.WriteString("| Page | Order | Role | Speaker | Source | Target |\n")
		sb.WriteString("| --- | --- | --- | --- | --- | --- |\n")
		esc := func(s string) string {
			s = strings.ReplaceAll(s, "\r\n", "\n")
			s = strings.ReplaceAll(s, "\n", "<br>")
			return strings.ReplaceAll(s, "|", "\\|")
		}
		for _, e := range entries {
			fmt.Fprintf(&sb, "| %s | %d | %s | %s | %s | %s |\n",
				esc(e.Filename), e.ReadingOrder+1, esc(e.Role), esc(e.Speaker), esc(e.SourceText), esc(e.TargetText))
		}
		w.Header().Set("Content-Type", "text/markdown; charset=utf-8")
		w.Header().Set("Content-Disposition", fmt.Sprintf("attachment; filename=%q", baseName+".md"))
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte(sb.String()))
	case "tsv":
		var buf bytes.Buffer
		cw := csv.NewWriter(&buf)
		cw.Comma = '\t'
		_ = cw.Write([]string{"page_id", "chapter", "filename", "node_id", "reading_order", "role", "speaker", "source_lang", "target_lang", "source_text", "target_text"})
		for _, e := range entries {
			_ = cw.Write([]string{
				strconv.FormatInt(e.PageID, 10), e.ChapterTitle, e.Filename, e.NodeID,
				strconv.Itoa(e.ReadingOrder), e.Role, e.Speaker, e.SourceLang, e.TargetLang,
				e.SourceText, e.TargetText,
			})
		}
		cw.Flush()
		w.Header().Set("Content-Type", "text/tab-separated-values; charset=utf-8")
		w.Header().Set("Content-Disposition", fmt.Sprintf("attachment; filename=%q", baseName+".tsv"))
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write(buf.Bytes())
	default:
		writeErr(w, http.StatusBadRequest, fmt.Sprintf("unsupported script export format %q (valid: json, markdown, tsv)", format))
	}
}

func (s *Server) handleExportPageScript(w http.ResponseWriter, r *http.Request) {
	id, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || id <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return
	}
	rec, err := s.store.GetPage(r.Context(), id)
	if err != nil {
		writeErr(w, http.StatusNotFound, "page not found")
		return
	}
	entries := extractPageScriptEntries(rec)
	writeBilingualScriptResponse(w, r.URL.Query().Get("format"), fmt.Sprintf("page_%d_script", id), entries)
}

func (s *Server) handleExportWorkScript(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	summaries, err := s.store.ListPages(r.Context(), workID, false)
	if err != nil || len(summaries) == 0 {
		writeErr(w, http.StatusNotFound, "no pages found for work")
		return
	}
	var all []bilingualScriptEntry
	for _, sm := range summaries {
		rec, gErr := s.store.GetPage(r.Context(), sm.ID)
		if gErr != nil {
			writeFailure(w, http.StatusInternalServerError, gErr)
			return
		}
		all = append(all, extractPageScriptEntries(rec)...)
	}
	writeBilingualScriptResponse(w, r.URL.Query().Get("format"), fmt.Sprintf("work_%d_script", workID), all)
}
