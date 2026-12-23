package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"prism-t/internal/apperr"
	"prism-t/internal/archive"
	"prism-t/internal/config"
	"prism-t/internal/engine"
	"prism-t/internal/narrative"
	"prism-t/internal/psd"
	"prism-t/internal/server"
	"prism-t/internal/store"
	"prism-t/internal/version"
)

func main() {
	log.SetFlags(log.LstdFlags | log.Lmsgprefix)
	if len(os.Args) < 2 {
		printUsage()
		os.Exit(1)
	}

	sub := os.Args[1]
	args := os.Args[2:]

	var err error
	switch sub {
	case "serve":
		err = runServe(args)
	case "translate":
		err = runTranslate(args)
	case "retry":
		err = runRetry(args)
	case "export":
		err = runExport(args)
	case "glossary":
		err = runGlossary(args)
	case "stats":
		err = runStats(args)
	case "version", "--version", "-v":
		fmt.Printf("%s %s\n", version.ProductName, version.Version)
		return
	case "-h", "--help", "help":
		printUsage()
		return
	default:
		fmt.Fprintf(os.Stderr, "[invalid_request] unknown subcommand %q\n\n", sub)
		printUsage()
		os.Exit(1)
	}
	if err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return
		}
		failure := apperr.From(err, http.StatusInternalServerError)
		fmt.Fprintf(os.Stderr, "[%s] %s\n", failure.Code, failure.Message)
		os.Exit(1)
	}
}

func parseFlags(fs *flag.FlagSet, args []string) error {
	var usage bytes.Buffer
	fs.SetOutput(&usage)
	err := fs.Parse(args)
	if errors.Is(err, flag.ErrHelp) {
		fmt.Fprint(os.Stdout, usage.String())
		return err
	}
	if err != nil {
		return apperr.Wrap(http.StatusBadRequest, "", err.Error()+"; run prismtd "+fs.Name()+" --help", err)
	}
	return nil
}

func printUsage() {
	fmt.Println(`Prism-T — Lossless Reversible Manga/Webtoon/Comic Localization Factory

Usage:
  prismtd <command> [flags]

Commands:
  serve      Start HTTP API and local prism-t-engine supervisor
  translate  Localize an image, directory, Webtoon strip folder, or .cbz/.zip
  retry      Translate a stored analysis and render its cached restoration layers
  export     Export stored Comic DOM pages to native layered .psd or .cbz
  glossary   Import or inspect work-level terminology & Gikun Ruby glossary
  stats      Display catalog, persona state machine, and review queue metrics
  version    Display Prism-T version information`)
}

func runServe(args []string) error {
	cfg, err := config.LoadRuntimeConfig()
	if err != nil {
		return err
	}
	fs := flag.NewFlagSet("serve", flag.ContinueOnError)
	fs.StringVar(&cfg.ListenAddr, "listen", cfg.ListenAddr, "HTTP listen address")
	fs.StringVar(&cfg.EngineURL, "engine-url", cfg.EngineURL, "Local prism-t-engine URL")
	fs.StringVar(&cfg.EngineDir, "engine-dir", cfg.EngineDir, "Path to engine Python directory")
	fs.StringVar(&cfg.DBPath, "db", cfg.DBPath, "Path to SQLite WAL database")
	fs.Func("device", "Compute device (auto, cpu, gpu, cuda, dml)", func(raw string) error { var err error; cfg.Device, err = config.ValidateDevice(raw); return err })
	fs.Func("llm-url", "OpenAI-compatible LLM base URL", cfg.SetLLMEndpoint)
	fs.StringVar(&cfg.LLMModel, "llm-model", cfg.LLMModel, "LLM model identifier")
	if err := parseFlags(fs, args); err != nil {
		return err
	}

	keyPath, err := config.EnsureAdminToken(&cfg)
	if err != nil {
		return err
	}
	if keyPath != "" {
		log.Printf("[prismtd] admin token ready at %s", keyPath)
	}

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		return err
	}
	defer st.Close()

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	engClient := engine.NewClient(cfg.EngineURL)
	sup := engine.NewDeferredSupervisor(engClient)
	defer sup.Stop()

	comp := narrative.NewCompiler(cfg)
	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	srv := server.New(cfg, st, engClient, orch, comp)
	srv.SetSupervisor(sup)

	ln, err := net.Listen("tcp", cfg.ListenAddr)
	if err != nil {
		return fmt.Errorf("listen %s: %w", cfg.ListenAddr, err)
	}

	srv.StartPreparedEngine(ctx)
	defer func() {
		cancelCtx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		srv.StopSetup(cancelCtx)
	}()
	httpSrv := &http.Server{
		Addr:              cfg.ListenAddr,
		Handler:           srv.Handler(),
		ReadHeaderTimeout: 10 * time.Second,
	}

	studioURL := "http://" + browserHostPort(ln.Addr().String())
	errCh := make(chan error, 1)
	go func() {
		log.Printf("[prismtd] listening on %s (engine: %s, device: %s, llm_ready: %v)", studioURL, cfg.EngineURL, cfg.Device, comp.HasBackend())
		if sErr := httpSrv.Serve(ln); sErr != nil && sErr != http.ErrServerClosed {
			errCh <- sErr
		}
	}()

	select {
	case <-ctx.Done():
		log.Printf("[prismtd] shutting down...")
		shutCtx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		return httpSrv.Shutdown(shutCtx)
	case sErr := <-errCh:
		return sErr
	}
}

func browserHostPort(addr string) string {
	host, port, err := net.SplitHostPort(addr)
	if err != nil {
		return addr
	}
	if host == "" || host == "0.0.0.0" || host == "::" || host == "[::]" {
		host = "127.0.0.1"
	}
	return net.JoinHostPort(host, port)
}

func runTranslate(args []string) error {
	cfg, err := config.LoadRuntimeConfig()
	if err != nil {
		return err
	}
	fs := flag.NewFlagSet("translate", flag.ContinueOnError)
	inPath := fs.String("in", "", "Input image, directory, or .cbz/.zip archive (required)")
	refPath := fs.String("ref", "", "Optional reference edition image/directory/.cbz for cross-edition clean-plate fusion")
	outPath := fs.String("out", "", "Output path (.cbz, directory, or .psd)")
	workTitle := fs.String("work", "Default Work", "Work title in Persona & Lore DB")
	chapterTitle := fs.String("chapter", "Chapter 1", "Chapter title")
	profile := fs.String("profile", "auto", "Format profile (auto, manga_rtl, webtoon_vertical, comic_ltr)")
	targetLang := fs.String("lang", cfg.TargetLang, "Target language (e.g. zh-CN, zh-TW, en, ko)")
	analyzeOnly := fs.Bool("analyze-only", false, "Run lossless de-rendering & clean-plate restoration without LLM translation")
	exportPSD := fs.Bool("psd", false, "Also emit multi-layer .psd files alongside output")
	streamMode := fs.Bool("stream", false, "Stream directory pages one-by-one with constant memory and immediate output persistence")
	resume := fs.Bool("resume", false, "Resume directory translation by skipping pages already completed in DB (implies --stream)")
	continueOnError := fs.Bool("continue-on-error", false, "Log per-page errors and continue translating remaining pages in stream mode")
	fs.BoolVar(&cfg.PreserveArtText, "preserve-art-text", cfg.PreserveArtText, "Leave decorative body tattoos, clothing prints, and in-art pattern text untouched to preserve artwork aesthetics")
	fs.Func("style", "Translation tone/style preset (natural, faithful, concise, literary, colloquial, formal, technical)", func(raw string) error {
		var err error
		cfg.TranslationStyle, err = config.ValidateTranslationStyle(raw)
		return err
	})
	fs.StringVar(&cfg.TranslationContext, "context", cfg.TranslationContext, "Optional domain/genre/style context hint for translation")
	fs.Func("device", "Compute device (auto, cpu, gpu, cuda, dml)", func(raw string) error { var err error; cfg.Device, err = config.ValidateDevice(raw); return err })
	fs.StringVar(&cfg.DBPath, "db", cfg.DBPath, "Path to SQLite WAL database")
	fs.StringVar(&cfg.EngineURL, "engine-url", cfg.EngineURL, "Local prism-t-engine URL")
	fs.StringVar(&cfg.EngineDir, "engine-dir", cfg.EngineDir, "Path to engine Python directory")
	fs.Func("llm-url", "OpenAI-compatible LLM base URL", cfg.SetLLMEndpoint)
	fs.StringVar(&cfg.LLMModel, "llm-model", cfg.LLMModel, "LLM model identifier")
	if err := parseFlags(fs, args); err != nil {
		return err
	}
	if strings.TrimSpace(*inPath) == "" {
		return apperr.New(http.StatusBadRequest, "", "--in is required")
	}

	comp := narrative.NewCompiler(cfg)
	if !*analyzeOnly && !comp.HasBackend() {
		return narrative.ErrNoTranslationBackend
	}

	if *resume || *streamMode || *continueOnError {
		info, statErr := os.Stat(*inPath)
		if statErr != nil {
			return statErr
		}
		if !info.IsDir() {
			return apperr.New(http.StatusBadRequest, "", "--stream / --resume requires --in to be a directory")
		}
		if strings.TrimSpace(*refPath) != "" {
			return apperr.New(http.StatusBadRequest, "", "--stream / --resume does not support --ref")
		}
		outExt := strings.ToLower(filepath.Ext(*outPath))
		if outExt == ".cbz" || outExt == ".psd" {
			return apperr.New(http.StatusBadRequest, "", fmt.Sprintf("--stream / --resume requires --out to be a directory (or empty), got %q", *outPath))
		}
		return runTranslateStreamDirectory(cfg, comp, *inPath, *outPath, *workTitle, *chapterTitle, *profile, *targetLang, *analyzeOnly, *exportPSD, *resume, *continueOnError)
	}

	pages, err := archive.ReadInputPages(*inPath)
	if err != nil {
		return err
	}
	var refPages []archive.InputPage
	if strings.TrimSpace(*refPath) != "" {
		refPages, err = archive.ReadInputPages(*refPath)
		if err != nil {
			return fmt.Errorf("load --ref: %w", err)
		}
	}

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		return err
	}
	defer st.Close()

	ctx := context.Background()
	engClient := engine.NewClient(cfg.EngineURL)
	sup, err := engine.EnsureRunning(ctx, cfg, engClient)
	if err != nil {
		return err
	}
	defer sup.Stop()

	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	work, results, err := orch.TranslatePages(ctx, pages, engine.TranslateBatchOptions{
		WorkTitle:     *workTitle,
		ChapterTitle:  *chapterTitle,
		FormatProfile: *profile,
		TargetLang:    *targetLang,
		AnalyzeOnly:   *analyzeOnly,
		RefPages:      refPages,
	})
	if err != nil {
		return err
	}

	log.Printf("[prismtd] processed %d virtual canvas units for work %q (id=%d)", len(results), work.Title, work.ID)
	if strings.TrimSpace(*outPath) == "" {
		return nil
	}

	ext := strings.ToLower(filepath.Ext(*outPath))
	var allSlices []archive.OutputEntry
	for _, r := range results {
		allSlices = append(allSlices, r.SliceEntries...)
	}
	// Flattening archive directories can interleave chapters when a reader sorts by filename.
	numberExports := false
	for i := 1; i < len(allSlices); i++ {
		if !archive.NaturalLess(allSlices[i-1].Filename, allSlices[i].Filename) {
			numberExports = true
			for j := range allSlices {
				allSlices[j].Filename = fmt.Sprintf("%06d_%s", j+1, allSlices[j].Filename)
			}
			break
		}
	}
	if ext == ".cbz" {
		if err := archive.WriteCBZ(*outPath, allSlices); err != nil {
			return err
		}
		log.Printf("[prismtd] wrote CBZ archive to %s", *outPath)
		return nil
	}
	if ext == ".psd" && len(results) == 1 {
		rec, gErr := st.GetPage(ctx, results[0].PageID)
		if gErr != nil {
			return gErr
		}
		doc, bErr := psd.BuildFromComicDOM(rec.RawPNG, rec.CompositePNG, rec.DOM)
		if bErr != nil {
			return bErr
		}
		psdBytes, eErr := psd.Encode(doc)
		if eErr != nil {
			return eErr
		}
		if err := os.MkdirAll(filepath.Dir(*outPath), 0o755); err != nil {
			return err
		}
		return os.WriteFile(*outPath, psdBytes, 0o644)
	}

	// Output directory
	if err := os.MkdirAll(*outPath, 0o755); err != nil {
		return err
	}
	for _, sl := range allSlices {
		if err := os.WriteFile(filepath.Join(*outPath, sl.Filename), sl.Data, 0o644); err != nil {
			return err
		}
	}
	if *exportPSD {
		firstSlice := 1
		for _, r := range results {
			rec, gErr := st.GetPage(ctx, r.PageID)
			if gErr != nil {
				return gErr
			}
			doc, bErr := psd.BuildFromComicDOM(rec.RawPNG, rec.CompositePNG, rec.DOM)
			if bErr != nil {
				return bErr
			}
			psdBytes, eErr := psd.Encode(doc)
			if eErr != nil {
				return eErr
			}
			psdName := strings.TrimSuffix(r.Filename, filepath.Ext(r.Filename)) + ".psd"
			if numberExports {
				psdName = fmt.Sprintf("%06d_%s", firstSlice, psdName)
			}
			firstSlice += len(r.SliceEntries)
			if err := os.WriteFile(filepath.Join(*outPath, psdName), psdBytes, 0o644); err != nil {
				return err
			}
		}
	}
	log.Printf("[prismtd] wrote output files to %s", *outPath)
	return nil
}

func writeFileAtomic(dst string, data []byte) error {
	if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
		return err
	}
	tmp := dst + ".tmp"
	if err := os.WriteFile(tmp, data, 0o644); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	if err := os.Rename(tmp, dst); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return nil
}

func runTranslateStreamDirectory(
	cfg config.Config,
	comp *narrative.Compiler,
	inDir, outDir, workTitle, chapterTitle, profile, targetLang string,
	analyzeOnly, exportPSD, resume, continueOnError bool,
) error {
	paths, err := archive.ListDirectoryImagePaths(inDir)
	if err != nil {
		return err
	}
	if len(paths) == 0 {
		return fmt.Errorf("no supported image files found in %q", inDir)
	}
	if strings.TrimSpace(outDir) != "" {
		if err := os.MkdirAll(outDir, 0o755); err != nil {
			return err
		}
	}

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		return err
	}
	defer st.Close()

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	engClient := engine.NewClient(cfg.EngineURL)
	sup, err := engine.EnsureRunning(ctx, cfg, engClient)
	if err != nil {
		return err
	}
	defer sup.Stop()

	stream := make(chan engine.StreamPageItem, 2)
	go func() {
		defer close(stream)
		for index, path := range paths {
			if ctx.Err() != nil {
				return
			}
			page, rErr := archive.ReadInputPageFile(path)
			out := engine.StreamPageItem{
				Index: index,
				Total: len(paths),
				Page:  page,
				Err:   rErr,
			}
			if out.Page.Filename == "" {
				out.Page.Filename = filepath.Base(path)
			}
			select {
			case <-ctx.Done():
				return
			case stream <- out:
			}
		}
	}()

	var failLogFile *os.File
	var failLogErr error
	if continueOnError && strings.TrimSpace(outDir) != "" {
		f, fErr := os.OpenFile(filepath.Join(outDir, "_failed_pages.jsonl"), os.O_CREATE|os.O_TRUNC|os.O_WRONLY, 0o644)
		if fErr != nil {
			return fmt.Errorf("open failure log: %w", fErr)
		}
		failLogFile = f
		defer failLogFile.Close()
	}

	orch := engine.NewOrchestrator(cfg, st, engClient, comp)
	startedAll := time.Now()
	writtenThisRun := 0
	work, results, runErr := orch.TranslatePageStream(ctx, len(paths), stream, engine.TranslateBatchOptions{
		WorkTitle:       workTitle,
		ChapterTitle:    chapterTitle,
		FormatProfile:   profile,
		TargetLang:      targetLang,
		AnalyzeOnly:     analyzeOnly,
		ContinueOnError: continueOnError,
		Resume:          resume,
		OnProgress: func(ev engine.TranslateProgressEvent) {
			if ev.Stage == "page_done" {
				log.Printf("[prismtd] [%d/%d] done page #%d (%s) page_id=%d elapsed=%s",
					ev.CompletedUnits, len(paths), ev.UnitIndex+1, ev.Filename, ev.PageID, time.Since(startedAll).Round(time.Second))
			}
		},
		OnPageDone: func(res engine.TranslatedUnitResult) error {
			if strings.TrimSpace(outDir) == "" {
				return nil
			}
			if len(res.SliceEntries) > 1 {
				for _, sl := range res.SliceEntries {
					slPNG := filepath.Join(outDir, archive.EnsurePNGExt(sl.Filename))
					if err := writeFileAtomic(slPNG, sl.Data); err != nil {
						return fmt.Errorf("write %s: %w", slPNG, err)
					}
				}
			} else {
				outPNG := filepath.Join(outDir, archive.EnsurePNGExt(res.Filename))
				if err := writeFileAtomic(outPNG, res.CompositePNG); err != nil {
					return fmt.Errorf("write %s: %w", outPNG, err)
				}
			}
			if exportPSD {
				rec, gErr := st.GetPage(ctx, res.PageID)
				if gErr != nil {
					return gErr
				}
				doc, bErr := psd.BuildFromComicDOM(rec.RawPNG, rec.CompositePNG, rec.DOM)
				if bErr != nil {
					return bErr
				}
				psdBytes, eErr := psd.Encode(doc)
				if eErr != nil {
					return eErr
				}
				psdName := strings.TrimSuffix(res.Filename, filepath.Ext(res.Filename)) + ".psd"
				if err := writeFileAtomic(filepath.Join(outDir, psdName), psdBytes); err != nil {
					return err
				}
			}
			writtenThisRun++
			return nil
		},
		OnPageError: func(index int, filename string, pErr error) {
			log.Printf("[prismtd] FAILED page #%d/%d (%s): %v", index+1, len(paths), filename, pErr)
			if failLogFile != nil {
				rec := map[string]any{
					"index":    index,
					"filename": filename,
					"error":    pErr.Error(),
					"time":     time.Now().UTC().Format(time.RFC3339),
				}
				if line, mErr := json.Marshal(rec); mErr == nil {
					if _, wErr := failLogFile.Write(append(line, '\n')); wErr != nil && failLogErr == nil {
						failLogErr = fmt.Errorf("write failure log: %w", wErr)
					}
				}
			}
		},
	})
	log.Printf("[prismtd] stream finished: work_id=%d completed_units=%d written=%d total_pages=%d elapsed=%s",
		work.ID, len(results), writtenThisRun, len(paths), time.Since(startedAll).Round(time.Second))
	return errors.Join(runErr, failLogErr)
}

func runRetry(args []string) error {
	cfg, err := config.LoadRuntimeConfig()
	if err != nil {
		return err
	}
	fs := flag.NewFlagSet("retry", flag.ContinueOnError)
	pageID := fs.Int64("page-id", 0, "Stored page ID")
	workID := fs.Int64("work-id", 0, "Resume all stored pages in narrative order")
	outPath := fs.String("out", "", "Output directory (required)")
	targetLang := fs.String("lang", cfg.TargetLang, "Target language")
	exportPSD := fs.Bool("psd", false, "Also export layered PSD")
	retranslate := fs.Bool("retranslate", false, "Request a fresh translation even when a completed translation is stored")
	fs.StringVar(&cfg.DBPath, "db", cfg.DBPath, "SQLite database")
	if err := parseFlags(fs, args); err != nil {
		return err
	}
	if (*pageID > 0) == (*workID > 0) || *outPath == "" {
		return apperr.New(http.StatusBadRequest, "", "exactly one of --page-id or --work-id, plus --out, is required")
	}
	comp := narrative.NewCompiler(cfg)
	if !comp.HasBackend() {
		return narrative.ErrNoTranslationBackend
	}
	st, err := store.Open(cfg.DBPath)
	if err != nil {
		return err
	}
	defer st.Close()
	ctx := context.Background()
	pageIDs := []int64{*pageID}
	if *workID > 0 {
		pages, err := st.ListPages(ctx, *workID, false)
		if err != nil {
			return err
		}
		if len(pages) == 0 {
			return fmt.Errorf("work %d has no stored pages", *workID)
		}
		pageIDs = make([]int64, len(pages))
		for i, page := range pages {
			pageIDs[i] = page.ID
		}
	}
	client := engine.NewClient(cfg.EngineURL)
	sup, err := engine.EnsureRunning(ctx, cfg, client)
	if err != nil {
		return err
	}
	defer sup.Stop()
	orch := engine.NewOrchestrator(cfg, st, client, comp)
	for ordinal, id := range pageIDs {
		prefix := ""
		if *workID > 0 {
			prefix = fmt.Sprintf("%06d_", ordinal+1)
		}
		if err := retryStoredPage(ctx, orch, id, *targetLang, *outPath, prefix, *retranslate, *exportPSD); err != nil {
			return fmt.Errorf("retry page %d: %w", id, err)
		}
	}
	return nil
}

func retryStoredPage(ctx context.Context, orch *engine.Orchestrator, pageID int64, targetLang, outPath, prefix string, retranslate, exportPSD bool) error {
	var rec store.PageRecord
	var err error
	if retranslate {
		rec, err = orch.RetranslateStoredPage(ctx, pageID, targetLang, "")
	} else {
		rec, err = orch.ResumeStoredPage(ctx, pageID, targetLang)
	}
	if err != nil {
		return err
	}
	entries, err := archive.SliceCompositePNG(rec.CompositePNG, rec.DOM.SeamSlices, rec.Summary.Filename)
	if err != nil {
		return err
	}
	if err := os.MkdirAll(outPath, 0o755); err != nil {
		return err
	}
	for _, entry := range entries {
		if err := writeFileAtomic(filepath.Join(outPath, prefix+entry.Filename), entry.Data); err != nil {
			return err
		}
	}
	if exportPSD {
		doc, err := psd.BuildFromComicDOM(rec.RawPNG, rec.CompositePNG, rec.DOM)
		if err != nil {
			return err
		}
		data, err := psd.Encode(doc)
		if err != nil {
			return err
		}
		name := prefix + strings.TrimSuffix(rec.Summary.Filename, filepath.Ext(rec.Summary.Filename)) + ".psd"
		if err := writeFileAtomic(filepath.Join(outPath, name), data); err != nil {
			return err
		}
	}
	return nil
}

func runExport(args []string) error {
	cfg := config.Default()
	fs := flag.NewFlagSet("export", flag.ContinueOnError)
	pageID := fs.Int64("page-id", 0, "Page ID to export as layered .psd")
	workID := fs.Int64("work-id", 0, "Work ID to export all pages as .cbz or directory of .psd")
	outPath := fs.String("out", "", "Destination file (.psd / .cbz) or directory (required)")
	fs.StringVar(&cfg.DBPath, "db", cfg.DBPath, "Path to SQLite WAL database")
	if err := parseFlags(fs, args); err != nil {
		return err
	}
	if strings.TrimSpace(*outPath) == "" {
		return apperr.New(http.StatusBadRequest, "", "--out is required")
	}

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		return err
	}
	defer st.Close()
	ctx := context.Background()

	if *pageID > 0 {
		rec, err := st.GetPage(ctx, *pageID)
		if err != nil {
			return err
		}
		if !rec.HasExportableComposite() {
			return apperr.New(http.StatusConflict, "", fmt.Sprintf("page %d has no completed composite", *pageID))
		}
		doc, err := psd.BuildFromComicDOM(rec.RawPNG, rec.CompositePNG, rec.DOM)
		if err != nil {
			return err
		}
		b, err := psd.Encode(doc)
		if err != nil {
			return err
		}
		if err := os.MkdirAll(filepath.Dir(*outPath), 0o755); err != nil {
			return err
		}
		return os.WriteFile(*outPath, b, 0o644)
	}

	if *workID <= 0 {
		return apperr.New(http.StatusBadRequest, "", "specify --page-id or --work-id")
	}
	summaries, err := st.ListPages(ctx, *workID, false)
	if err != nil {
		return err
	}
	if strings.HasSuffix(strings.ToLower(*outPath), ".cbz") {
		var entries []archive.OutputEntry
		for ordinal, sm := range summaries {
			rec, gErr := st.GetPage(ctx, sm.ID)
			if gErr != nil {
				return fmt.Errorf("load page %d: %w", sm.ID, gErr)
			}
			if !rec.HasExportableComposite() {
				return apperr.New(http.StatusConflict, "", fmt.Sprintf("page %d (%s) has no completed composite", sm.ID, sm.Filename))
			}
			if len(rec.DOM.SeamSlices) > 0 {
				sliced, sErr := archive.SliceCompositePNG(rec.CompositePNG, rec.DOM.SeamSlices, sm.Filename)
				if sErr != nil {
					return fmt.Errorf("slice page %d: %w", sm.ID, sErr)
				}
				for sIdx, sl := range sliced {
					sl.Filename = fmt.Sprintf("%06d_%02d_%s", ordinal+1, sIdx+1, sl.Filename)
					entries = append(entries, sl)
				}
			} else {
				entries = append(entries, archive.OutputEntry{
					Filename: fmt.Sprintf("%06d_%s.png", ordinal+1, strings.TrimSuffix(sm.Filename, filepath.Ext(sm.Filename))),
					Data:     rec.CompositePNG,
				})
			}
		}
		return archive.WriteCBZ(*outPath, entries)
	}

	if err := os.MkdirAll(*outPath, 0o755); err != nil {
		return err
	}
	for ordinal, sm := range summaries {
		rec, gErr := st.GetPage(ctx, sm.ID)
		if gErr != nil {
			return fmt.Errorf("load page %d: %w", sm.ID, gErr)
		}
		if !rec.HasExportableComposite() {
			return apperr.New(http.StatusConflict, "", fmt.Sprintf("page %d (%s) has no completed composite", sm.ID, sm.Filename))
		}
		doc, bErr := psd.BuildFromComicDOM(rec.RawPNG, rec.CompositePNG, rec.DOM)
		if bErr != nil {
			return fmt.Errorf("build page %d PSD: %w", sm.ID, bErr)
		}
		b, eErr := psd.Encode(doc)
		if eErr != nil {
			return fmt.Errorf("encode page %d PSD: %w", sm.ID, eErr)
		}
		name := fmt.Sprintf("%06d_%s.psd", ordinal+1, strings.TrimSuffix(sm.Filename, filepath.Ext(sm.Filename)))
		if err := os.WriteFile(filepath.Join(*outPath, name), b, 0o644); err != nil {
			return err
		}
	}
	return nil
}

func runGlossary(args []string) error {
	cfg := config.Default()
	fs := flag.NewFlagSet("glossary", flag.ContinueOnError)
	workTitle := fs.String("work", "", "Work title (required)")
	importPath := fs.String("import", "", "File of glossary entries to import (JSON, CSV, or TSV)")
	exportPath := fs.String("export", "", "Optional destination file path to export glossary (JSON, CSV, or TSV)")
	format := fs.String("format", "", "Glossary format (json, csv, tsv; inferred from file extension when omitted)")
	replace := fs.Bool("replace", false, "Replace existing work glossary entries during --import")
	fs.StringVar(&cfg.DBPath, "db", cfg.DBPath, "Path to SQLite WAL database")
	if err := parseFlags(fs, args); err != nil {
		return err
	}
	if strings.TrimSpace(*workTitle) == "" {
		return apperr.New(http.StatusBadRequest, "", "--work is required")
	}

	inferFormat := func(path, explicit string) (string, error) {
		if strings.TrimSpace(explicit) != "" {
			return narrative.NormalizeGlossaryFormat(explicit)
		}
		switch strings.ToLower(filepath.Ext(path)) {
		case ".csv":
			return "csv", nil
		case ".tsv":
			return "tsv", nil
		default:
			return "json", nil
		}
	}

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		return err
	}
	defer st.Close()
	ctx := context.Background()

	work, err := st.EnsureWork(ctx, *workTitle, "auto", cfg.TargetLang, "auto")
	if err != nil {
		return err
	}

	if *importPath != "" {
		fmtName, err := inferFormat(*importPath, *format)
		if err != nil {
			return apperr.New(http.StatusBadRequest, "", err.Error())
		}
		raw, err := os.ReadFile(*importPath)
		if err != nil {
			return err
		}
		terms, err := narrative.ParseGlossary(raw, fmtName)
		if err != nil {
			return apperr.New(http.StatusBadRequest, "", err.Error())
		}
		imported, err := st.ImportGlossaryTerms(ctx, work.ID, terms, *replace)
		if err != nil {
			return err
		}
		fmt.Printf("Imported %d glossary entries (%s) into %q (work_id=%d)\n", imported, fmtName, work.Title, work.ID)
		return nil
	}

	terms, err := st.ListGlossary(ctx, work.ID)
	if err != nil {
		return err
	}
	fmtName, err := inferFormat(*exportPath, *format)
	if err != nil {
		return apperr.New(http.StatusBadRequest, "", err.Error())
	}
	data, _, err := narrative.ExportGlossary(terms, fmtName)
	if err != nil {
		return err
	}
	if strings.TrimSpace(*exportPath) != "" {
		if err := writeFileAtomic(*exportPath, data); err != nil {
			return err
		}
		fmt.Printf("Exported %d glossary entries (%s) to %s\n", len(terms), fmtName, *exportPath)
		return nil
	}
	_, err = os.Stdout.Write(data)
	return err
}

func runStats(args []string) error {
	cfg := config.Default()
	fs := flag.NewFlagSet("stats", flag.ContinueOnError)
	fs.StringVar(&cfg.DBPath, "db", cfg.DBPath, "Path to SQLite WAL database")
	if err := parseFlags(fs, args); err != nil {
		return err
	}
	st, err := store.Open(cfg.DBPath)
	if err != nil {
		return err
	}
	defer st.Close()

	stats, err := st.GetStats(context.Background())
	if err != nil {
		return err
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	return enc.Encode(stats)
}
