package server

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"strings"

	"prism-t/internal/apperr"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/source"
	"prism-t/internal/store"
)

type sourceImportRequest struct {
	SourceKind        string             `json:"source_kind"`
	WorkTitle         string             `json:"work_title"`
	ChapterTitle      string             `json:"chapter_title"`
	FormatProfile     string             `json:"format_profile"`
	TargetLang        string             `json:"target_lang"`
	AnalyzeOnly       bool               `json:"analyze_only"`
	MangaDexChapterID string             `json:"mangadex_chapter_id"`
	DataSaver         bool               `json:"data_saver"`
	ArchiveURL        string             `json:"archive_url"`
	DirectInput       string             `json:"direct_input"`
	Pages             []source.PageAsset `json:"pages"`
	Headers           map[string]string  `json:"headers"`
	SourceID          int64              `json:"source_id"`
	MaxPages          int                `json:"max_pages"`
}

func (r *sourceImportRequest) entryURL() string {
	if r.ArchiveURL != "" {
		return r.ArchiveURL
	}
	if len(r.Pages) > 0 {
		return r.Pages[0].URL
	}
	if r.MangaDexChapterID != "" {
		return source.DefaultMangaDexBase
	}
	return r.DirectInput
}

// selection resolves one archive or an ordered list of page images.
func (r *sourceImportRequest) selection(ctx context.Context, client *source.Client, saved store.ComicSource) (source.BrowseResult, error) {
	var selected source.BrowseResult
	switch {
	case strings.TrimSpace(r.ArchiveURL) != "":
		selected.ArchiveURL = strings.TrimSpace(r.ArchiveURL)
	case len(r.Pages) > 0:
		selected.Pages = r.Pages
	case r.MangaDexChapterID != "":
		pages, err := client.ResolveMangaDexChapterPages(ctx, r.MangaDexChapterID, r.DataSaver)
		if err != nil {
			return selected, err
		}
		selected.Pages, selected.SourceKind = pages, "mangadex"
	default:
		input := strings.TrimSpace(r.DirectInput)
		if input == "" {
			input = saved.BaseURL
		}
		if input == "" {
			return selected, apperr.New(400, "invalid_request", "select a chapter, an archive, or a list of images")
		}
		var err error
		selected, err = client.BrowseDirect(ctx, input, nil, source.BrowseOptions{DataSaver: r.DataSaver})
		if err != nil {
			return selected, err
		}
	}
	if selected.ArchiveURL != "" {
		if _, err := source.ValidateHTTPURL(selected.ArchiveURL); err != nil {
			return selected, apperr.New(400, "invalid_request", "invalid archive URL")
		}
	} else if len(selected.Pages) == 0 {
		return selected, apperr.New(400, "invalid_request", "select a downloadable chapter in this catalog")
	}
	if r.MaxPages > 0 && len(selected.Pages) > r.MaxPages {
		selected.Pages = selected.Pages[:r.MaxPages]
	}
	for i := range selected.Pages {
		page := &selected.Pages[i]
		if _, err := source.ValidateHTTPURL(page.URL); err != nil {
			return selected, apperr.New(400, "invalid_request", fmt.Sprintf("invalid URL for page %d", i+1))
		}
		page.Index = i
	}
	if selected.SourceKind == "" {
		selected.SourceKind = r.SourceKind
		if selected.SourceKind == "" {
			selected.SourceKind = saved.Kind
		}
		if selected.SourceKind == "" {
			if selected.ArchiveURL != "" {
				selected.SourceKind = "direct_archive"
			} else {
				selected.SourceKind = "direct_urls"
			}
		}
	}
	return selected, nil
}

func (r *sourceImportRequest) options(selected source.BrowseResult, saved store.ComicSource, defaultLang string) engine.TranslateBatchOptions {
	opts := engine.TranslateBatchOptions{
		WorkTitle: strings.TrimSpace(r.WorkTitle), ChapterTitle: strings.TrimSpace(r.ChapterTitle),
		FormatProfile: r.FormatProfile, TargetLang: strings.TrimSpace(r.TargetLang), AnalyzeOnly: r.AnalyzeOnly,
	}
	if opts.TargetLang == "" {
		opts.TargetLang = defaultLang
	}
	if opts.FormatProfile == "" || opts.FormatProfile == "auto" {
		opts.FormatProfile = saved.DefaultProfile
	}
	if opts.FormatProfile == "" {
		opts.FormatProfile = "auto"
	}
	if opts.FormatProfile == "auto" && selected.SourceKind == "webtoon" {
		opts.FormatProfile = "webtoon_vertical"
	}
	if opts.WorkTitle == "" {
		opts.WorkTitle = selected.WorkTitle
	}
	if opts.WorkTitle == "" {
		opts.WorkTitle = saved.Name
	}
	if opts.ChapterTitle == "" {
		opts.ChapterTitle = selected.ChapterTitle
	}
	if opts.ChapterTitle == "" {
		opts.ChapterTitle = selected.Title
	}
	if opts.ChapterTitle == "" {
		opts.ChapterTitle = r.MangaDexChapterID
	}
	location := selected.ArchiveURL
	if location == "" && len(selected.Pages) > 0 {
		location = selected.Pages[0].URL
	}
	if u, err := source.ValidateHTTPURL(location); err == nil {
		if opts.WorkTitle == "" {
			opts.WorkTitle = u.Host
		}
		if opts.ChapterTitle == "" {
			opts.ChapterTitle = strings.Trim(u.Path, "/")
		}
	}
	if opts.ChapterTitle == "" {
		opts.ChapterTitle = opts.WorkTitle
	}
	return opts
}

func (s *Server) handleStartSourceTranslateJob(w http.ResponseWriter, r *http.Request) {
	var req sourceImportRequest
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, 400, "invalid JSON: "+err.Error())
		return
	}
	if !req.AnalyzeOnly && !s.compiler.HasBackend() {
		writeJSON(w, narrative.ErrNoTranslationBackend.Status, narrative.ErrNoTranslationBackend)
		return
	}
	if req.MaxPages < 0 || !validSourceProfile(req.FormatProfile) {
		writeErr(w, 400, "invalid max_pages or reading format")
		return
	}
	client, saved, err := s.sourceSession(r.Context(), req.SourceID, req.Headers, req.entryURL())
	if err != nil {
		writeFailure(w, 500, err)
		return
	}
	selected, err := req.selection(r.Context(), client, saved)
	if err != nil {
		writeFailure(w, http.StatusBadGateway, err)
		return
	}
	opts := req.options(selected, saved, s.currentConfig().TargetLang)
	jobCtx, cancel := context.WithCancel(context.Background())
	snap := s.jobs.Start(opts.WorkTitle, opts.ChapterTitle, len(selected.Pages), cancel)
	s.jobs.SetSourceKind(snap.ID, selected.SourceKind)
	if len(selected.Pages) > 0 {
		names := make([]string, len(selected.Pages))
		for i, p := range selected.Pages {
			names[i] = p.Filename
		}
		s.jobs.SeedUnits(snap.ID, names)
	}
	snap, _ = s.jobs.Get(snap.ID)
	go func() {
		defer cancel()
		s.runSourceJob(jobCtx, snap.ID, client, selected, opts, req.MaxPages)
	}()
	writeJSON(w, http.StatusAccepted, map[string]any{"job": snap})
}

func (s *Server) runSourceJob(ctx context.Context, id string, client *source.Client, selected source.BrowseResult, opts engine.TranslateBatchOptions, maxPages int) {
	opts.ResultMetadataOnly = true
	opts.OnProgress = func(ev engine.TranslateProgressEvent) { s.jobs.Update(id, ev) }
	opts.OnPageError = func(i int, name string, err error) { s.jobs.RecordUnitError(id, i, name, err) }
	var work store.Work
	var results []engine.TranslatedUnitResult
	var err error
	if selected.ArchiveURL != "" {
		s.jobs.Update(id, engine.TranslateProgressEvent{Stage: "downloading", Message: "正在下载远程漫画包"})
		pages, downloadErr := client.DownloadArchivePages(ctx, selected.ArchiveURL, nil, maxPages)
		if downloadErr != nil {
			s.jobs.Finish(id, 0, nil, downloadErr)
			return
		}
		s.jobs.MarkDownloaded(id, len(pages), len(pages), pages[0].Filename)
		names := make([]string, len(pages))
		for i, page := range pages {
			names[i] = page.Filename
		}
		s.jobs.SeedUnits(id, names)
		work, results, err = s.orch.TranslatePages(ctx, pages, opts)
	} else {
		opts.ContinueOnError = true
		stream := client.StreamPages(ctx, selected.Pages, nil, 3, func(done, total int, name string) { s.jobs.MarkDownloaded(id, done, total, name) })
		work, results, err = s.orch.TranslatePageStream(ctx, len(selected.Pages), stream, opts)
	}
	pageIDs := make([]int64, len(results))
	for i, result := range results {
		pageIDs[i] = result.PageID
	}
	s.jobs.Finish(id, work.ID, pageIDs, err)
}
