package server

import (
	"archive/zip"
	"bytes"
	"context"
	"crypto/subtle"
	"database/sql"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"image"
	"image/draw"
	_ "image/jpeg"
	"image/png"
	"io"
	"log"
	"mime/multipart"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"prism-t/internal/apperr"
	"prism-t/internal/archive"
	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/psd"
	"prism-t/internal/source"
	"prism-t/internal/store"
	"prism-t/internal/version"
)

type Server struct {
	books      bookCache
	settingsMu sync.Mutex
	mu         sync.RWMutex
	cfg        config.Config
	store      *store.Store
	client     *engine.Client
	sup        *engine.Supervisor
	orch       *engine.Orchestrator
	compiler   *narrative.Compiler
	jobs       *jobManager
	srcClient  *source.Client
	setup      *setupManager
}

func New(cfg config.Config, st *store.Store, client *engine.Client, orch *engine.Orchestrator, comp *narrative.Compiler) *Server {
	return &Server{
		cfg:       cfg,
		store:     st,
		client:    client,
		orch:      orch,
		compiler:  comp,
		jobs:      newJobManager(),
		srcClient: source.NewClientWithProxy(cfg.ProxyURL),
		setup:     newSetupManager(),
	}
}

// SetSupervisor attaches the engine process supervisor so Studio clients can hot-restart the engine on device switches.
func (s *Server) SetSupervisor(sup *engine.Supervisor) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.sup = sup
}

func (s *Server) currentConfig() config.Config {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.cfg
}

func (s *Server) setConfig(cfg config.Config) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.cfg = cfg
}

func (s *Server) supervisor() *engine.Supervisor {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.sup
}

func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/v1/health", s.handleHealth)
	mux.HandleFunc("GET /api/v1/setup/status", s.handleSetupStatus)
	mux.HandleFunc("GET /api/v1/update/check", s.handleUpdateCheck)
	mux.HandleFunc("GET /api/v1/stats", s.handleStats)
	mux.HandleFunc("GET /api/v1/works", s.handleListWorks)
	mux.HandleFunc("GET /api/v1/pages", s.handleListPages)
	mux.HandleFunc("GET /api/v1/pages/{id}/dom", s.handleGetPageDOM)
	mux.HandleFunc("GET /api/v1/pages/{id}/thumbnail", s.handleGetPageRaw)
	mux.HandleFunc("GET /api/v1/pages/{id}/raw", s.handleGetPageRaw)
	mux.HandleFunc("GET /api/v1/pages/{id}/clean", s.handleGetPageClean)
	mux.HandleFunc("GET /api/v1/pages/{id}/composite", s.handleGetPageComposite)
	mux.HandleFunc("GET /api/v1/pages/{id}/export/psd", s.handleExportPagePSD)
	mux.HandleFunc("GET /api/v1/pages/{id}/export/script", s.handleExportPageScript)
	mux.HandleFunc("GET /api/v1/works/{id}/export/cbz", s.handleExportWorkCBZ)
	mux.HandleFunc("GET /api/v1/works/{id}/export/script", s.handleExportWorkScript)
	mux.HandleFunc("GET /api/v1/works/{id}/glossary/export", s.handleExportGlossary)
	mux.HandleFunc("GET /api/v1/works/{id}/personas", s.handleGetPersonas)
	mux.HandleFunc("GET /api/v1/translation/styles", s.handleListTranslationStyles)
	mux.HandleFunc("GET /api/v1/jobs", s.handleListJobs)
	mux.HandleFunc("GET /api/v1/jobs/{id}", s.handleGetJob)
	mux.HandleFunc("GET /api/v1/events", s.handleEventsSSE)
	mux.HandleFunc("GET /api/v1/sources", s.handleListSources)
	mux.HandleFunc("GET /api/v1/sources/cover", s.handleProxyCover)

	// Protected write / studio mutation & settings routes (require admin token)
	mux.HandleFunc("GET /api/v1/admin/auth", s.requireAuth(s.handleAuthCheck))
	mux.HandleFunc("POST /api/v1/setup/install", s.requireAuth(s.handleSetupInstall))
	mux.HandleFunc("POST /api/v1/setup/cancel", s.requireAuth(s.handleSetupCancel))
	mux.HandleFunc("GET /api/v1/settings", s.requireAuth(s.handleGetSettings))
	mux.HandleFunc("POST /api/v1/settings", s.requireAuth(s.handleUpdateSettings))
	mux.HandleFunc("PATCH /api/v1/settings", s.requireAuth(s.handleUpdateSettings))
	mux.HandleFunc("POST /api/v1/settings/models", s.requireAuth(s.handleListModels))
	mux.HandleFunc("POST /api/v1/settings/test-llm", s.requireAuth(s.handleTestLLM))
	mux.HandleFunc("POST /api/v1/translate", s.requireAuth(s.handleTranslateUpload))
	mux.HandleFunc("POST /api/v1/translate/detect", s.requireAuth(s.handleDetectLanguage))
	mux.HandleFunc("POST /api/v1/translate/text", s.requireAuth(s.handleTranslateText))
	mux.HandleFunc("POST /api/v1/translate/alternatives", s.requireAuth(s.handleTranslateAlternatives))
	mux.HandleFunc("POST /api/v1/jobs/translate", s.requireAuth(s.handleStartTranslateJob))
	mux.HandleFunc("POST /api/v1/jobs/source-translate", s.requireAuth(s.handleStartSourceTranslateJob))
	mux.HandleFunc("POST /api/v1/jobs/{id}/cancel", s.requireAuth(s.handleCancelJob))
	mux.HandleFunc("POST /api/v1/pages/{id}/translate", s.requireAuth(s.handleRetranslatePage))
	mux.HandleFunc("POST /api/v1/pages/{id}/translate-box", s.requireAuth(s.handleTranslateSingleBox))
	mux.HandleFunc("POST /api/v1/pages/{id}/nodes/{nodeId}/refine", s.requireAuth(s.handleRefinePageNode))
	mux.HandleFunc("POST /api/v1/pages/{id}/nodes/{nodeId}/alternatives", s.requireAuth(s.handlePageNodeAlternatives))
	mux.HandleFunc("POST /api/v1/pages/{id}/preview", s.requireAuth(s.handlePreviewPage))
	mux.HandleFunc("POST /api/v1/pages/{id}/rerender", s.requireAuth(s.handleRerenderPage))
	mux.HandleFunc("POST /api/v1/pages/{id}/review", s.requireAuth(s.handleReviewPage))
	mux.HandleFunc("DELETE /api/v1/pages/{id}", s.requireAuth(s.handleDeletePage))
	mux.HandleFunc("PATCH /api/v1/works/{id}", s.requireAuth(s.handleRenameWork))
	mux.HandleFunc("DELETE /api/v1/works/{id}", s.requireAuth(s.handleDeleteWork))
	mux.HandleFunc("POST /api/v1/works/{id}/glossary", s.requireAuth(s.handleUpsertGlossary))
	mux.HandleFunc("POST /api/v1/works/{id}/glossary/import", s.requireAuth(s.handleImportGlossary))
	mux.HandleFunc("DELETE /api/v1/works/{id}/glossary/{termId}", s.requireAuth(s.handleDeleteGlossary))
	mux.HandleFunc("POST /api/v1/works/{id}/characters", s.requireAuth(s.handleUpsertCharacter))
	mux.HandleFunc("DELETE /api/v1/works/{id}/characters/{charId}", s.requireAuth(s.handleDeleteCharacter))
	mux.HandleFunc("POST /api/v1/works/{id}/relations", s.requireAuth(s.handleUpsertRelation))
	mux.HandleFunc("DELETE /api/v1/works/{id}/relations", s.requireAuth(s.handleDeleteRelation))
	mux.HandleFunc("GET /api/v1/fonts", s.requireAuth(s.handleFonts))
	mux.HandleFunc("POST /api/v1/fonts", s.requireAuth(s.handleFonts))
	mux.HandleFunc("POST /api/v1/sources/plugins", s.requireAuth(s.handleInstallPlugin))
	mux.HandleFunc("POST /api/v1/reader/books", s.requireAuth(s.handleOpenBook))
	mux.HandleFunc("GET /api/v1/reader/books/{book}/{index}", s.requireAuth(s.handleBookPage))
	mux.HandleFunc("DELETE /api/v1/reader/books/{book}", s.requireAuth(s.handleBookPage))
	mux.HandleFunc("POST /api/v1/sources/read", s.requireAuth(s.handleSourcePreview))
	mux.HandleFunc("POST /api/v1/sources", s.requireAuth(s.handleCreateSource))
	mux.HandleFunc("DELETE /api/v1/sources/{id}", s.requireAuth(s.handleDeleteSource))
	mux.HandleFunc("POST /api/v1/sources/probe", s.requireAuth(s.handleProbeSource))
	mux.HandleFunc("POST /api/v1/sources/preview", s.requireAuth(s.handleSourcePreview))

	mux.HandleFunc("GET /{$}", s.handleServiceInfo)
	return s.withCORS(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if fallback, pattern := mux.Handler(r); pattern == "" {
			fallback.ServeHTTP(&routeErrorWriter{ResponseWriter: w}, r)
			return
		}
		mux.ServeHTTP(w, r)
	}))
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	cfg := s.currentConfig()
	compCfg := s.compiler.Config()
	setupStatus := s.setupStatus(cfg)
	var engHealth engine.HealthStatus
	if !setupStatus.Installing || setupStatus.Stage != "starting_engine" {
		probe, cancel := context.WithTimeout(r.Context(), 2*time.Second)
		defer cancel()
		engHealth, _ = s.client.Health(probe)
	}
	llmReady := s.compiler.HasBackend()
	llmModel := ""
	if llmReady {
		llmModel = compCfg.LLMModel
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"status":               "ok",
		"version":              version.Version,
		"repo_url":             version.RepoURL,
		"releases_url":         version.ReleasesURL,
		"setup_required":       !setupStatus.Ready,
		"proxy_url":            apperr.SafeMessage(cfg.ProxyURL),
		"engine_connected":     engHealth.Status == "ok",
		"engine":               engHealth,
		"device":               cfg.Device,
		"max_concurrency":      cfg.MaxConcurrency,
		"llm_max_concurrency":  cfg.LLMMaxConcurrency,
		"llm_configured":       llmReady,
		"llm_model":            llmModel,
		"llm_vision":           compCfg.LLMVision,
		"llm_timeout_seconds":  int(compCfg.LLMRequestTimeout.Seconds()),
		"llm_reasoning_effort": config.FormatReasoningEffortSetting(compCfg.LLMReasoningEffort),
		"default_target_lang":  cfg.TargetLang,
		"translation_style":    compCfg.TranslationStyle,
		"translation_cache":    s.compiler.CacheStats(),
	})
}

func (s *Server) handleAuthCheck(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"authorized": true})
}

func (s *Server) handleStats(w http.ResponseWriter, r *http.Request) {
	st, err := s.store.GetStats(r.Context())
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, st)
}

func (s *Server) handleListWorks(w http.ResponseWriter, r *http.Request) {
	works, err := s.store.ListWorks(r.Context())
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	if works == nil {
		works = []store.Work{}
	}
	writeJSON(w, http.StatusOK, map[string]any{"works": works})
}

func (s *Server) handleListPages(w http.ResponseWriter, r *http.Request) {
	workID, _ := strconv.ParseInt(r.URL.Query().Get("work_id"), 10, 64)
	onlyRev := r.URL.Query().Get("needs_review") == "1" || r.URL.Query().Get("needs_review") == "true"
	pages, err := s.store.ListPages(r.Context(), workID, onlyRev)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	if pages == nil {
		pages = []store.PageSummary{}
	}
	writeJSON(w, http.StatusOK, map[string]any{"pages": pages})
}

func (s *Server) handleGetPageDOM(w http.ResponseWriter, r *http.Request) {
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
	writePageDocument(w, rec)
}

func writePageDocument(w http.ResponseWriter, rec store.PageRecord) {
	writeJSON(w, http.StatusOK, map[string]any{"summary": rec.Summary, "dom": rec.DOM, "revision": rec.Revision})
}

func (s *Server) handleGetPageRaw(w http.ResponseWriter, r *http.Request) {
	id, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || id <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return
	}
	s.writePageImage(w, r, id, false)
}

func (s *Server) writePageImage(w http.ResponseWriter, r *http.Request, id int64, composite bool) {
	pixels, rawFallback, err := s.store.PageImage(r.Context(), id, composite)
	if err != nil {
		writeErr(w, http.StatusNotFound, "page not found")
		return
	}
	if strings.HasSuffix(r.URL.Path, "/thumbnail") {
		pixels, err = source.ReaderPNG(pixels, 384)
		if err != nil {
			writeFailure(w, 422, err)
			return
		}
	}
	w.Header().Set("Content-Type", "image/png")
	w.Header().Set("Cache-Control", "no-cache")
	if rawFallback && len(pixels) != 0 {
		w.Header().Set("X-Prism-Image-State", "raw-fallback")
	}
	_, _ = w.Write(pixels)
}

func (s *Server) handleGetPageClean(w http.ResponseWriter, r *http.Request) {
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
	cleanPNG, err := buildCleanPlatePNG(rec.RawPNG, rec.DOM)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	w.Header().Set("Content-Type", "image/png")
	w.Header().Set("Cache-Control", "no-cache")
	_, _ = w.Write(cleanPNG)
}

func decodeNRGBABytes(imgBytes []byte) (*image.NRGBA, error) {
	im, _, err := image.Decode(bytes.NewReader(imgBytes))
	if err != nil {
		return nil, err
	}
	b := im.Bounds()
	out := image.NewNRGBA(image.Rect(0, 0, b.Dx(), b.Dy()))
	draw.Draw(out, out.Bounds(), im, b.Min, draw.Src)
	return out, nil
}

func decodeBase64PatchPNG(b64 string) (*image.NRGBA, error) {
	raw, err := base64.StdEncoding.DecodeString(b64)
	if err != nil {
		return nil, err
	}
	im, err := png.Decode(bytes.NewReader(raw))
	if err != nil {
		return nil, err
	}
	b := im.Bounds()
	out := image.NewNRGBA(image.Rect(0, 0, b.Dx(), b.Dy()))
	draw.Draw(out, out.Bounds(), im, b.Min, draw.Src)
	return out, nil
}

// buildCleanPlatePNG reconstructs the pure Z0 clean plate by compositing each node's
// CleanZ0 patch strictly where StrokeAlpha > 0 and Z2Occluder == 0, preserving L_inf == 0
// against RawPNG everywhere else and omitting all Z1 rendered text.
func buildCleanPlatePNG(rawPNG []byte, pageDOM dom.PageDOM) ([]byte, error) {
	if len(rawPNG) == 0 || len(pageDOM.Nodes) == 0 {
		return rawPNG, nil
	}
	hasAnyPatch := false
	for _, node := range pageDOM.Nodes {
		if node.UsesRenderLayers(pageDOM.TargetLang) && len(node.Patches.ROI) == 4 && node.Patches.CleanZ0PNGB64 != "" && node.Patches.StrokeAlphaPNGB64 != "" {
			hasAnyPatch = true
			break
		}
	}
	if !hasAnyPatch {
		return rawPNG, nil
	}

	canvas, err := decodeNRGBABytes(rawPNG)
	if err != nil {
		return nil, fmt.Errorf("decode raw image: %w", err)
	}
	W, H := canvas.Bounds().Dx(), canvas.Bounds().Dy()
	modified := false

	for _, node := range pageDOM.Nodes {
		if !node.UsesRenderLayers(pageDOM.TargetLang) || len(node.Patches.ROI) != 4 || node.Patches.CleanZ0PNGB64 == "" || node.Patches.StrokeAlphaPNGB64 == "" {
			continue
		}
		rx, ry, rw, rh := node.Patches.ROI[0], node.Patches.ROI[1], node.Patches.ROI[2], node.Patches.ROI[3]
		if rw <= 0 || rh <= 0 || rx < 0 || ry < 0 || rx+rw > W || ry+rh > H {
			continue
		}
		z0, err := decodeBase64PatchPNG(node.Patches.CleanZ0PNGB64)
		if err != nil || z0.Bounds().Dx() != rw || z0.Bounds().Dy() != rh {
			continue
		}
		alpha, err := decodeBase64PatchPNG(node.Patches.StrokeAlphaPNGB64)
		if err != nil || alpha.Bounds().Dx() != rw || alpha.Bounds().Dy() != rh {
			continue
		}
		var z2 *image.NRGBA
		if node.Patches.Z2OccluderMaskB64 != "" {
			if decoded, zErr := decodeBase64PatchPNG(node.Patches.Z2OccluderMaskB64); zErr == nil &&
				decoded.Bounds().Dx() == rw && decoded.Bounds().Dy() == rh {
				z2 = decoded
			}
		}
		for y := 0; y < rh; y++ {
			for x := 0; x < rw; x++ {
				si := (y*rw + x) * 4
				if alpha.Pix[si] == 0 {
					continue
				}
				if z2 != nil && z2.Pix[si] > 0 {
					continue
				}
				di := ((ry+y)*W + (rx + x)) * 4
				copy(canvas.Pix[di:di+3], z0.Pix[si:si+3])
				modified = true
			}
		}
	}

	if !modified {
		return rawPNG, nil
	}
	var buf bytes.Buffer
	if err := png.Encode(&buf, canvas); err != nil {
		return nil, fmt.Errorf("encode clean plate PNG: %w", err)
	}
	return buf.Bytes(), nil
}

func (s *Server) handleGetPageComposite(w http.ResponseWriter, r *http.Request) {
	id, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || id <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return
	}
	if dl := r.URL.Query().Get("download"); dl != "1" && dl != "true" {
		s.writePageImage(w, r, id, true)
		return
	}
	rec, err := s.store.GetPage(r.Context(), id)
	if err != nil {
		writeErr(w, http.StatusNotFound, "page not found")
		return
	}
	w.Header().Set("Content-Type", "image/png")
	w.Header().Set("Cache-Control", "no-cache")
	if !rec.HasExportableComposite() {
		writeFailure(w, http.StatusConflict, apperr.New(http.StatusConflict, "page_incomplete", "page has no completed composite"))
		return
	}
	dlName := strings.TrimSuffix(rec.Summary.Filename, filepath.Ext(rec.Summary.Filename)) + "_translated.png"
	w.Header().Set("Content-Disposition", fmt.Sprintf("attachment; filename=%q", dlName))
	_, _ = w.Write(rec.CompositePNG)
}

func (s *Server) handleExportPagePSD(w http.ResponseWriter, r *http.Request) {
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
	if !rec.HasExportableComposite() {
		writeFailure(w, http.StatusConflict, apperr.New(http.StatusConflict, "page_incomplete", "page has no completed composite"))
		return
	}
	doc, err := psd.BuildFromComicDOM(rec.RawPNG, rec.CompositePNG, rec.DOM)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	psdBytes, err := psd.Encode(doc)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	baseName := strings.TrimSuffix(rec.Summary.Filename, filepath.Ext(rec.Summary.Filename)) + ".psd"
	w.Header().Set("Content-Type", "image/vnd.adobe.photoshop")
	w.Header().Set("Content-Disposition", fmt.Sprintf("attachment; filename=%q", baseName))
	_, _ = w.Write(psdBytes)
}

func (s *Server) handleExportWorkCBZ(w http.ResponseWriter, r *http.Request) {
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
	tmpFile, err := os.CreateTemp("", "prism_t_export_*.cbz")
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	defer os.Remove(tmpFile.Name())
	defer tmpFile.Close()

	skipIncomplete := r.URL.Query().Get("skip_incomplete") == "1" || strings.EqualFold(r.URL.Query().Get("skip_incomplete"), "true")
	skippedPages := 0
	zw := archive.NewCBZWriter(tmpFile)
	entries := 0
	for ordinal, sm := range summaries {
		rec, err := s.store.GetPage(r.Context(), sm.ID)
		if err != nil {
			writeFailure(w, http.StatusInternalServerError, err)
			return
		}
		if !rec.HasExportableComposite() {
			if skipIncomplete {
				skippedPages++
				continue
			}
			writeFailure(w, http.StatusConflict, apperr.New(http.StatusConflict, "page_incomplete",
				fmt.Sprintf("page %d (%s) has no completed composite", sm.ID, sm.Filename)))
			return
		}
		if len(rec.DOM.SeamSlices) > 0 {
			slices, err := archive.SliceCompositePNG(rec.CompositePNG, rec.DOM.SeamSlices, sm.Filename)
			if err != nil {
				writeFailure(w, http.StatusInternalServerError, err)
				return
			}
			for idx, sl := range slices {
				sl.Filename = fmt.Sprintf("%06d_%02d_%s", ordinal+1, idx+1, sl.Filename)
				if err := zw.Add(sl); err != nil {
					writeFailure(w, http.StatusInternalServerError, err)
					return
				}
			}
			entries += len(slices)
		} else {
			name := fmt.Sprintf("%06d_%s.png", ordinal+1, strings.TrimSuffix(sm.Filename, filepath.Ext(sm.Filename)))
			if err := zw.Add(archive.OutputEntry{Filename: name, Data: rec.CompositePNG}); err != nil {
				writeFailure(w, http.StatusInternalServerError, err)
				return
			}
			entries++
		}
	}
	if entries == 0 {
		writeFailure(w, http.StatusConflict, apperr.New(http.StatusConflict, "page_incomplete", "no completed pages available to export"))
		return
	}
	if err := zw.Close(); err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	w.Header().Set("X-Prism-Skipped-Pages", strconv.Itoa(skippedPages))
	w.Header().Set("X-Prism-Exported-Pages", strconv.Itoa(len(summaries)-skippedPages))
	w.Header().Set("X-Prism-Archive-Entries", strconv.Itoa(entries))
	w.Header().Set("Content-Type", "application/vnd.comicbook+zip")
	name := fmt.Sprintf("work_%d_localized.cbz", workID)
	w.Header().Set("Content-Disposition", fmt.Sprintf("attachment; filename=%q", name))
	http.ServeContent(w, r, name, time.Time{}, tmpFile)
}

type parsedTranslateForm struct {
	pages         []archive.InputPage
	refPages      []archive.InputPage
	workTitle     string
	chapterTitle  string
	formatProfile string
	targetLang    string
	analyzeOnly   bool
}

func (s *Server) parseTranslateUploadForm(w http.ResponseWriter, r *http.Request) (parsedTranslateForm, bool) {
	if err := r.ParseMultipartForm(32 << 20); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid multipart upload: "+err.Error())
		return parsedTranslateForm{}, false
	}
	workTitle := strings.TrimSpace(r.FormValue("work_title"))
	chapterTitle := strings.TrimSpace(r.FormValue("chapter_title"))
	formatProfile := strings.TrimSpace(r.FormValue("format_profile"))
	targetLang := strings.TrimSpace(r.FormValue("target_lang"))
	analyzeOnly := r.FormValue("analyze_only") == "1" || r.FormValue("analyze_only") == "true"

	// If no LLM backend is configured and user didn't pass analyze_only, return a clear actionable 422!
	if !analyzeOnly && !s.compiler.HasBackend() {
		writeFailure(w, http.StatusUnprocessableEntity, narrative.ErrNoTranslationBackend)
		return parsedTranslateForm{}, false
	}

	files := r.MultipartForm.File["files"]
	if len(files) == 0 {
		writeErr(w, http.StatusBadRequest, "no files uploaded under `files`")
		return parsedTranslateForm{}, false
	}

	pages, err := extractUploadedPages(r.Context(), files)
	if err != nil {
		writeFailure(w, http.StatusBadRequest, err)
		return parsedTranslateForm{}, false
	}
	var refPages []archive.InputPage
	if refFiles := r.MultipartForm.File["ref_files"]; len(refFiles) > 0 {
		refPages, err = extractUploadedPages(r.Context(), refFiles)
		if err != nil {
			writeErr(w, http.StatusBadRequest, "reference files: "+err.Error())
			return parsedTranslateForm{}, false
		}
	}
	return parsedTranslateForm{
		pages:         pages,
		refPages:      refPages,
		workTitle:     workTitle,
		chapterTitle:  chapterTitle,
		formatProfile: formatProfile,
		targetLang:    targetLang,
		analyzeOnly:   analyzeOnly,
	}, true
}

func (s *Server) handleTranslateUpload(w http.ResponseWriter, r *http.Request) {
	form, ok := s.parseTranslateUploadForm(w, r)
	if !ok {
		return
	}
	work, results, err := s.orch.TranslatePages(r.Context(), form.pages, engine.TranslateBatchOptions{
		WorkTitle:     form.workTitle,
		ChapterTitle:  form.chapterTitle,
		FormatProfile: form.formatProfile,
		TargetLang:    form.targetLang,
		AnalyzeOnly:   form.analyzeOnly,
		RefPages:      form.refPages,
	})
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}

	pageIDs := make([]int64, len(results))
	for i, res := range results {
		pageIDs[i] = res.PageID
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"work":     work,
		"page_ids": pageIDs,
		"count":    len(results),
	})
}

func (s *Server) handleStartTranslateJob(w http.ResponseWriter, r *http.Request) {
	form, ok := s.parseTranslateUploadForm(w, r)
	if !ok {
		return
	}
	jobCtx, cancel := context.WithCancel(context.Background())
	title := form.workTitle
	if title == "" {
		title = "Untitled Comic"
	}
	chap := form.chapterTitle
	if chap == "" {
		chap = "Chapter 1"
	}
	snap := s.jobs.Start(title, chap, len(form.pages), cancel)
	jobID := snap.ID
	seedNames := make([]string, len(form.pages))
	for i, pg := range form.pages {
		seedNames[i] = pg.Filename
	}
	s.jobs.SeedUnits(jobID, seedNames)
	if refreshed, ok := s.jobs.Get(jobID); ok {
		snap = refreshed
	}
	go func() {
		work, results, err := s.orch.TranslatePages(jobCtx, form.pages, engine.TranslateBatchOptions{
			WorkTitle:     form.workTitle,
			ChapterTitle:  form.chapterTitle,
			FormatProfile: form.formatProfile,
			TargetLang:    form.targetLang,
			AnalyzeOnly:   form.analyzeOnly,
			RefPages:      form.refPages,
			OnProgress: func(ev engine.TranslateProgressEvent) {
				s.jobs.Update(jobID, ev)
			},
			OnPageError: func(idx int, filename string, pageErr error) {
				s.jobs.RecordUnitError(jobID, idx, filename, pageErr)
			},
		})
		pageIDs := make([]int64, len(results))
		for i, res := range results {
			pageIDs[i] = res.PageID
		}
		s.jobs.Finish(jobID, work.ID, pageIDs, err)
	}()
	writeJSON(w, http.StatusAccepted, map[string]any{"job": snap})
}

func (s *Server) handleEventsSSE(w http.ResponseWriter, r *http.Request) {
	if _, ok := w.(http.Flusher); !ok {
		writeErr(w, http.StatusInternalServerError, "streaming unsupported")
		return
	}
	stream := http.NewResponseController(w)
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache, no-transform")
	w.Header().Set("Connection", "keep-alive")
	w.Header().Set("X-Accel-Buffering", "no")

	ch, unsub := s.jobs.Subscribe()
	defer unsub()

	keepalive := time.NewTicker(20 * time.Second)
	defer keepalive.Stop()

	var lastVersion uint64
	for {
		select {
		case <-r.Context().Done():
			return
		case _, open := <-ch:
			if !open {
				return
			}
			feed := s.jobs.snapshot()
			if feed.Version == lastVersion {
				continue
			}
			payload, err := json.Marshal(feed)
			if err != nil {
				log.Printf("encode job feed: %v", err)
				return
			}
			if _, err = fmt.Fprintf(w, "event: jobs\ndata: %s\n\n", payload); err != nil {
				return
			}
			lastVersion = feed.Version
		case <-keepalive.C:
			if _, err := fmt.Fprint(w, ": keepalive\n\n"); err != nil {
				return
			}
		}
		if err := stream.Flush(); err != nil {
			return
		}
	}
}

func (s *Server) handleListJobs(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, s.jobs.snapshot())
}

func (s *Server) handleGetJob(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimSpace(r.PathValue("id"))
	snap, ok := s.jobs.Get(id)
	if !ok {
		writeErr(w, http.StatusNotFound, "job not found")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"job": snap})
}

func (s *Server) handleCancelJob(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimSpace(r.PathValue("id"))
	snap, ok := s.jobs.Cancel(id)
	if !ok {
		writeErr(w, http.StatusNotFound, "job not found")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"job": snap})
}

func (s *Server) handleRetranslatePage(w http.ResponseWriter, r *http.Request) {
	id, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || id <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return
	}
	var req struct {
		TargetLang   string `json:"target_lang"`
		BaseRevision string `json:"base_revision"`
	}
	if r.Body != nil {
		if dErr := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&req); dErr != nil && !errors.Is(dErr, io.EOF) {
			writeErr(w, http.StatusBadRequest, "invalid JSON payload: "+dErr.Error())
			return
		}
	}
	updated, err := s.orch.RetranslateStoredPage(r.Context(), id, req.TargetLang, req.BaseRevision)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writePageDocument(w, updated)
}

type settingsUpdateRequest struct {
	config.RuntimeSettings
	PresetProvider string `json:"preset_provider"`
	PresetModel    string `json:"preset_model"`
	ClearAPIKey    bool   `json:"clear_api_key"`
}

func readCandidate(curCfg config.Config, body io.Reader, discovery bool) (config.Config, error) {
	const maxSize = 1 << 20
	raw, err := io.ReadAll(io.LimitReader(body, maxSize+1))
	if err != nil {
		return curCfg, err
	}
	if len(raw) > maxSize {
		return curCfg, errors.New("settings payload exceeds 1 MiB")
	}
	var fields map[string]json.RawMessage
	if err := json.Unmarshal(raw, &fields); err != nil || fields == nil {
		return curCfg, errors.New("settings must contain a single JSON object")
	}
	for field, value := range fields {
		if bytes.Equal(value, []byte("null")) {
			return curCfg, fmt.Errorf("setting %s cannot be null", field)
		}
	}

	req := settingsUpdateRequest{RuntimeSettings: config.SettingsFromConfig(curCfg)}
	req.LLMAPIKey = ""
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&req); err != nil {
		return curCfg, fmt.Errorf("invalid setting: %w", err)
	}
	provider, preset := strings.TrimSpace(req.PresetProvider), strings.TrimSpace(req.PresetModel)
	if (provider == "") != (preset == "") {
		return curCfg, errors.New("preset_provider and preset_model must be specified together")
	}
	if preset != "" {
		base, key, model, vision, err := config.ResolveLocalPresetCredentials(provider, preset)
		if err != nil {
			return curCfg, err
		}
		if _, ok := fields["llm_base_url"]; ok {
			url, err := config.NormalizeLLMBaseURL(req.LLMBaseURL)
			presetURL, presetErr := config.NormalizeLLMBaseURL(base)
			if err != nil || presetErr != nil || url != presetURL {
				return curCfg, errors.New("llm_base_url does not match the selected model preset")
			}
		}
		req.LLMBaseURL = base
		if _, ok := fields["llm_model"]; !ok {
			req.LLMModel = model
		}
		if _, ok := fields["llm_vision"]; !ok {
			req.LLMVision = vision
		}
		if req.LLMAPIKey == "" {
			req.LLMAPIKey = key
		}
	}
	next := curCfg
	if discovery {
		next.LLMBaseURL, err = config.NormalizeLLMBaseURL(req.LLMBaseURL)
		if err != nil {
			return curCfg, err
		}
		next.ProxyURL, err = config.ValidateProxyURL(req.ProxyURL)
		if err != nil {
			return curCfg, err
		}
		next.LLMAPIKey = strings.TrimSpace(req.LLMAPIKey)
	} else if err := config.ApplyRuntimeSettings(&next, req.RuntimeSettings); err != nil {
		return curCfg, err
	}
	currentEndpoint, _ := config.NormalizeLLMBaseURL(curCfg.LLMBaseURL)
	if req.ClearAPIKey {
		next.LLMAPIKey = ""
	} else if next.LLMAPIKey == "" && next.LLMBaseURL == currentEndpoint {
		next.LLMAPIKey = curCfg.LLMAPIKey
	}
	return next, nil
}

func (s *Server) buildSettingsPayload(cfg config.Config, warning string) map[string]any {
	rs := config.SettingsFromConfig(cfg)
	hasKey := rs.LLMAPIKey != ""
	maskedKey := config.MaskSecret(rs.LLMAPIKey)
	rs.LLMAPIKey = ""
	return map[string]any{
		"settings":           rs,
		"llm_api_key_set":    hasKey,
		"llm_api_key_masked": maskedKey,
		"engine_managed":     s.supervisor().IsManaged(),
		"settings_file":      config.SettingsPath(cfg.DataDir),
		"local_presets":      config.DiscoverLocalModelPresets(),
		"warning":            warning,
	}
}

func (s *Server) handleGetSettings(w http.ResponseWriter, _ *http.Request) {
	cfg := s.currentConfig()
	writeJSON(w, http.StatusOK, s.buildSettingsPayload(cfg, ""))
}

func (s *Server) handleUpdateSettings(w http.ResponseWriter, r *http.Request) {
	s.settingsMu.Lock()
	defer s.settingsMu.Unlock()
	curCfg := s.currentConfig()
	nextCfg, err := readCandidate(curCfg, r.Body, false)
	if err != nil {
		writeFailure(w, http.StatusBadRequest, apperr.Wrap(http.StatusBadRequest, "invalid_settings", err.Error(), err))
		return
	}

	needsEngineRestart := !strings.EqualFold(nextCfg.Device, curCfg.Device) || nextCfg.MaxConcurrency != curCfg.MaxConcurrency
	if needsEngineRestart && s.jobs.HasActive() {
		writeErr(w, http.StatusConflict, "当前有翻译任务正在运行，请等待完成或中止后再切换计算设备或并发数")
		return
	}

	if err := config.SaveSettingsChanges(config.SettingsPath(nextCfg.DataDir), config.SettingsFromConfig(curCfg), config.SettingsFromConfig(nextCfg)); err != nil {
		writeErr(w, http.StatusInternalServerError, "保存配置文件失败: "+err.Error())
		return
	}
	s.setConfig(nextCfg)
	s.compiler.UpdateConfig(nextCfg)
	s.orch.UpdateConfig(nextCfg)
	if nextCfg.ProxyURL != curCfg.ProxyURL {
		s.sourceClient().SetProxy(nextCfg.ProxyURL)
	}

	warning := ""
	if needsEngineRestart {
		sup := s.supervisor()
		switch {
		case sup.IsDeferred():
			warning = "设置已保存，完成本地环境安装后生效。"
		case !sup.IsManaged():
			warning = "设置已保存，请在外部计算引擎应用相同的设备和并发配置并重启。"
		default:
			if err := sup.Restart(r.Context(), nextCfg); err != nil {
				warning = "设置已保存，但重启计算引擎失败：" + apperr.SafeMessage(err.Error())
			}
		}
	}

	engHealth, engErr := s.client.Health(r.Context())
	payload := s.buildSettingsPayload(nextCfg, warning)
	payload["engine_connected"] = engErr == nil
	payload["engine"] = engHealth
	payload["llm_configured"] = s.compiler.HasBackend()
	writeJSON(w, http.StatusOK, payload)
}

func (s *Server) handleTestLLM(w http.ResponseWriter, r *http.Request) {
	candCfg, err := readCandidate(s.currentConfig(), r.Body, false)
	if err != nil {
		writeFailure(w, http.StatusBadRequest, apperr.Wrap(http.StatusBadRequest, "invalid_settings", err.Error(), err))
		return
	}
	ctx, cancel := context.WithTimeout(r.Context(), 30*time.Second)
	defer cancel()
	latencyMS, usedEffort, probeErr := narrative.ProbeOpenAICompatibleEndpoint(ctx, candCfg)
	if probeErr != nil {
		failure := apperr.From(probeErr, http.StatusBadGateway)
		writeJSON(w, failure.Status, map[string]any{
			"ok":         false,
			"code":       failure.Code,
			"error":      failure.Message,
			"latency_ms": latencyMS,
		})
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":               true,
		"latency_ms":       latencyMS,
		"model":            candCfg.LLMModel,
		"reasoning_effort": usedEffort,
	})
}

func extractUploadedPages(ctx context.Context, headers []*multipart.FileHeader) ([]archive.InputPage, error) {
	var out []archive.InputPage
	for _, fh := range headers {
		ext := strings.ToLower(filepath.Ext(fh.Filename))
		f, err := fh.Open()
		if err != nil {
			return nil, err
		}
		if ext == ".cbz" || ext == ".zip" {
			zr, err := zip.NewReader(f, fh.Size)
			if err != nil {
				_ = f.Close()
				return nil, fmt.Errorf("%s: %w", fh.Filename, err)
			}
			pages, err := archive.ReadZIPPages(ctx, zr, 0, 0)
			_ = f.Close()
			if err != nil {
				return nil, fmt.Errorf("%s: %w", fh.Filename, err)
			}
			if len(pages) == 0 {
				return nil, fmt.Errorf("%s: archive contains no supported image pages", fh.Filename)
			}
			out = append(out, pages...)
			continue
		}
		raw, err := io.ReadAll(f)
		_ = f.Close()
		if err != nil {
			return nil, err
		}
		pBytes, hash, w, h, err := archive.NormalizeToPNG(raw)
		if err != nil {
			return nil, fmt.Errorf("%s: %w", fh.Filename, err)
		}
		out = append(out, archive.InputPage{
			Filename:   filepath.Base(fh.Filename),
			PNGBytes:   pBytes,
			Blake3Hash: hash,
			Width:      w,
			Height:     h,
		})
	}
	return out, nil
}

type pageEditRequest struct {
	DOM          dom.PageDOM `json:"dom"`
	TargetLang   string      `json:"target_lang"`
	MarkReviewed bool        `json:"mark_reviewed"`
	BaseRevision string      `json:"base_revision"`
}

func readPageEdit(w http.ResponseWriter, r *http.Request) (int64, pageEditRequest, bool) {
	var req pageEditRequest
	id, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || id <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return 0, req, false
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 64<<20)).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid JSON payload: "+err.Error())
		return 0, req, false
	}
	if req.BaseRevision == "" {
		writeFailure(w, http.StatusPreconditionRequired, apperr.New(http.StatusPreconditionRequired, "page_revision_required", "fetch the page DOM and include its revision as base_revision"))
		return 0, req, false
	}
	return id, req, true
}

// The preview route accepts the same edits as /rerender. It can never persist
// data, even if the caller supplies mark_reviewed or a stale page revision.
func (s *Server) handlePreviewPage(w http.ResponseWriter, r *http.Request) {
	id, req, ok := readPageEdit(w, r)
	if !ok {
		return
	}
	if req.MarkReviewed {
		writeErr(w, http.StatusBadRequest, "preview cannot mark a page reviewed")
		return
	}
	result, err := s.orch.PreviewStoredPage(r.Context(), id, req.DOM, req.TargetLang, req.BaseRevision)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	sizes := make([]float64, len(result.DOM.Nodes))
	for i, n := range result.DOM.Nodes {
		if !n.KeepOriginal && (n.Patches.RenderApplied == nil || *n.Patches.RenderApplied) {
			sizes[i] = n.Layout.FontSize
		}
	}
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("Content-Type", "image/png")
	if encoded, err := json.Marshal(sizes); err == nil && len(encoded) <= 4096 {
		w.Header().Set("X-Prism-Font-Sizes", string(encoded))
	}
	_, _ = w.Write(result.CompositePNG)
}

func (s *Server) handleRerenderPage(w http.ResponseWriter, r *http.Request) {
	id, req, ok := readPageEdit(w, r)
	if !ok {
		return
	}
	updated, err := s.orch.RerenderStoredPage(r.Context(), id, req.DOM, req.TargetLang, req.MarkReviewed, req.BaseRevision)
	if err != nil {
		if errors.Is(err, store.ErrPageNotReviewable) {
			writeFailure(w, http.StatusConflict, err)
			return
		}
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writePageDocument(w, updated)
}

func (s *Server) handleReviewPage(w http.ResponseWriter, r *http.Request) {
	id, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || id <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid page id")
		return
	}
	var req struct {
		BaseRevision string `json:"base_revision"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&req); err != nil && !errors.Is(err, io.EOF) {
		writeErr(w, http.StatusBadRequest, "invalid JSON payload: "+err.Error())
		return
	}
	updated, err := s.orch.MarkPageReviewed(r.Context(), id, req.BaseRevision)
	if err != nil {
		if errors.Is(err, store.ErrPageNotReviewable) {
			writeFailure(w, http.StatusConflict, err)
			return
		}
		if errors.Is(err, sql.ErrNoRows) {
			writeErr(w, http.StatusNotFound, "page not found")
			return
		}
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writePageDocument(w, updated)
}

func (s *Server) handleGetPersonas(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	p, err := s.store.Personas(r.Context(), workID)
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, p)
}

func (s *Server) handleUpsertGlossary(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	var term store.GlossaryTerm
	if err := json.NewDecoder(r.Body).Decode(&term); err != nil {
		writeFailure(w, http.StatusBadRequest, err)
		return
	}
	term.WorkID = workID
	if strings.TrimSpace(term.SourceTerm) == "" || strings.TrimSpace(term.TargetTerm) == "" {
		writeErr(w, http.StatusBadRequest, "source_term and target_term are required")
		return
	}
	if err := s.store.UpsertGlossaryTerm(r.Context(), term); err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	s.compiler.ClearCache()
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleDeleteGlossary(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	termID, err := strconv.ParseInt(r.PathValue("termId"), 10, 64)
	if err != nil || termID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid term id")
		return
	}
	if err := s.store.DeleteGlossaryTerm(r.Context(), workID, termID); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			writeErr(w, http.StatusNotFound, "glossary term not found")
			return
		}
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	s.compiler.ClearCache()
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true, "work_id": workID, "term_id": termID})
}

func (s *Server) handleUpsertCharacter(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	var ch store.Character
	if err := json.NewDecoder(r.Body).Decode(&ch); err != nil {
		writeFailure(w, http.StatusBadRequest, err)
		return
	}
	ch.WorkID = workID
	id, err := s.store.UpsertCharacter(r.Context(), ch)
	if errors.Is(err, sql.ErrNoRows) {
		writeErr(w, 404, "character not found in work")
		return
	}
	if err != nil {
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"id": id})
}

func (s *Server) handleDeleteCharacter(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	charID, err := strconv.ParseInt(r.PathValue("charId"), 10, 64)
	if err != nil || charID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid character id")
		return
	}
	if err := s.store.DeleteCharacter(r.Context(), workID, charID); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			writeErr(w, http.StatusNotFound, "character not found")
			return
		}
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true, "work_id": workID, "character_id": charID})
}

func (s *Server) handleUpsertRelation(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	var rel store.CharacterRelation
	if err := json.NewDecoder(r.Body).Decode(&rel); err != nil {
		writeFailure(w, http.StatusBadRequest, err)
		return
	}
	rel.WorkID = workID
	if err := s.store.UpsertRelation(r.Context(), rel); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			writeErr(w, 404, "relation character not found in work")
			return
		}
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleDeleteRelation(w http.ResponseWriter, r *http.Request) {
	workID, err := strconv.ParseInt(r.PathValue("id"), 10, 64)
	if err != nil || workID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid work id")
		return
	}
	q := r.URL.Query()
	fromRaw := strings.TrimSpace(q.Get("from"))
	if fromRaw == "" {
		fromRaw = strings.TrimSpace(q.Get("from_char_id"))
	}
	toRaw := strings.TrimSpace(q.Get("to"))
	if toRaw == "" {
		toRaw = strings.TrimSpace(q.Get("to_char_id"))
	}
	fromID, err := strconv.ParseInt(fromRaw, 10, 64)
	if err != nil || fromID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid from character id")
		return
	}
	toID, err := strconv.ParseInt(toRaw, 10, 64)
	if err != nil || toID <= 0 {
		writeErr(w, http.StatusBadRequest, "invalid to character id")
		return
	}
	if err := s.store.DeleteRelation(r.Context(), workID, fromID, toID); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			writeErr(w, http.StatusNotFound, "relation not found")
			return
		}
		writeFailure(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true, "work_id": workID, "from_char_id": fromID, "to_char_id": toID})
}

func (s *Server) requireAuth(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		cfg := s.currentConfig()
		if cfg.AdminToken == "" {
			next(w, r)
			return
		}
		tok := strings.TrimSpace(strings.TrimPrefix(r.Header.Get("Authorization"), "Bearer "))
		if tok == "" {
			tok = strings.TrimSpace(r.Header.Get("X-Prism-Token"))
		}
		if subtle.ConstantTimeCompare([]byte(tok), []byte(cfg.AdminToken)) != 1 {
			writeErr(w, http.StatusUnauthorized, "unauthorized: supply a valid X-Prism-Token or Authorization header")
			return
		}
		next(w, r)
	}
}

func (s *Server) withCORS(next http.Handler) http.Handler {
	cfg := s.currentConfig()
	allowed := make(map[string]struct{}, len(cfg.AllowedOrigins))
	for _, o := range cfg.AllowedOrigins {
		allowed[o] = struct{}{}
	}
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		origin := r.Header.Get("Origin")
		if origin != "" {
			if _, ok := allowed[origin]; ok {
				w.Header().Set("Access-Control-Allow-Origin", origin)
				w.Header().Set("Vary", "Origin")
				w.Header().Set("Access-Control-Allow-Headers", "Authorization, Content-Type, X-Prism-Token")
				w.Header().Set("Access-Control-Allow-Methods", "GET, POST, PATCH, DELETE, OPTIONS")
			}
		}
		if r.Method == http.MethodOptions {
			w.WriteHeader(http.StatusNoContent)
			return
		}
		next.ServeHTTP(w, r)
	})
}

func (s *Server) handleServiceInfo(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]string{
		"service": "Prism-T Control Plane",
		"api":     "/api/v1/health",
	})
}

func writeJSON(w http.ResponseWriter, status int, data any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(data)
}

func writeErr(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, apperr.New(status, "", msg))
}

func writeFailure(w http.ResponseWriter, fallback int, err error) {
	if errors.Is(err, store.ErrPageConflict) {
		err = apperr.New(http.StatusConflict, "page_conflict", store.ErrPageConflict.Error())
	}
	failure := apperr.From(err, fallback)
	if failure.Code == "internal_error" {
		log.Printf("request failed: %s", apperr.SafeMessage(err.Error()))
		failure = apperr.New(failure.Status, failure.Code, "internal operation failed; see the prismtd log")
	}
	writeJSON(w, failure.Status, failure)
}

// ServeMux owns method matching and sets Allow; only replace its plain-text error body.
type routeErrorWriter struct {
	http.ResponseWriter
	errorWritten bool
}

func (w *routeErrorWriter) WriteHeader(status int) {
	w.errorWritten = status >= 400
	if w.errorWritten {
		writeErr(w.ResponseWriter, status, http.StatusText(status))
	} else {
		w.ResponseWriter.WriteHeader(status)
	}
}

func (w *routeErrorWriter) Write(p []byte) (int, error) {
	if w.errorWritten {
		return len(p), nil
	}
	return w.ResponseWriter.Write(p)
}
