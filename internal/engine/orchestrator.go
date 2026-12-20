package engine

import (
	"bytes"
	"context"
	"encoding/base64"
	"errors"
	"fmt"
	"image"
	"image/png"
	"log"
	"slices"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
	"unicode/utf8"

	"prism-t/internal/apperr"
	"prism-t/internal/archive"
	"prism-t/internal/config"
	"prism-t/internal/dom"
	"prism-t/internal/narrative"
	"prism-t/internal/store"
)

// PageOperators is the compute boundary used by imports and edits. Process
// supervision and health checks belong to the daemon, outside this pipeline.
type PageOperators interface {
	CheckSeam(ctx context.Context, top, bottom []byte) (bool, error)
	Analyze(ctx context.Context, raw, ref []byte, profile string, slices []dom.SeamSlice, recognize bool) (AnalyzeResponse, error)
	DetectLayout(ctx context.Context, raw, ref []byte, profile string, slices []dom.SeamSlice, recognize bool) (DetectLayoutResponse, error)
	RestorePage(ctx context.Context, token string, raw, ref []byte, profile string, slices []dom.SeamSlice, recognize bool, excluded []string) (AnalyzeResponse, error)
	Render(ctx context.Context, raw []byte, page dom.PageDOM, lang string) (RenderResponse, error)
}

type Orchestrator struct {
	mu       sync.RWMutex
	cfg      config.Config
	store    *store.Store
	client   PageOperators
	compiler *narrative.Compiler
}

type TranslateProgressEvent struct {
	Stage           string
	WorkID          int64
	TotalUnits      int
	DownloadedUnits int
	CompletedUnits  int
	UnitIndex       int
	Filename        string
	PageID          int64
	Message         string
}

type TranslateBatchOptions struct {
	WorkTitle          string
	ChapterTitle       string
	FormatProfile      string
	TargetLang         string
	AnalyzeOnly        bool
	RefPages           []archive.InputPage
	OnProgress         func(TranslateProgressEvent)
	OnPageDone         func(TranslatedUnitResult) error
	ResultMetadataOnly bool // Keep only page IDs and filenames after delivering each result.
	ContinueOnError    bool
	OnPageError        func(index int, filename string, err error)
	Resume             bool
}

type TranslatedUnitResult struct {
	PageID       int64
	Filename     string
	CompositePNG []byte
	SliceEntries []archive.OutputEntry
	DOM          dom.PageDOM
}

func (opts TranslateBatchOptions) retainedResult(result TranslatedUnitResult) TranslatedUnitResult {
	if opts.ResultMetadataOnly {
		return TranslatedUnitResult{PageID: result.PageID, Filename: result.Filename}
	}
	return result
}

const maxCanvasHeight = 16384
const renderPendingStatus = "render_pending"

// Persist the layout before any network-bound narrative work. Imports and streams
// use the same page revision and the same operator protocol.
func (o *Orchestrator) detectAndSave(ctx context.Context, workID int64, idx int, u archive.VirtualUnit, ref []byte, opts TranslateBatchOptions, recognize bool) (int64, string, dom.PageDOM, error) {
	det, err := o.client.DetectLayout(ctx, u.PNGBytes, ref, opts.FormatProfile, u.SeamSlices, recognize)
	if err != nil {
		return 0, "", dom.PageDOM{}, fmt.Errorf("detect layout %s: %w", u.Name, err)
	}
	adaptTargetTypography(&det.DOM, opts.TargetLang)
	id, err := o.store.SavePage(ctx, workID, opts.ChapterTitle, idx, u.Name, u.Blake3Hash, det.DOM, u.PNGBytes, []byte{}, "layout_detected")
	if err != nil {
		return 0, "", dom.PageDOM{}, fmt.Errorf("save layout %s: %w", u.Name, err)
	}
	return id, det.LayoutToken, det.DOM, nil
}

func (o *Orchestrator) analyzeAndSave(ctx context.Context, workID int64, idx int, u archive.VirtualUnit, ref []byte, opts TranslateBatchOptions, recognize bool) (TranslatedUnitResult, error) {
	resp, err := o.client.Analyze(ctx, u.PNGBytes, ref, opts.FormatProfile, u.SeamSlices, recognize)
	if err != nil {
		return TranslatedUnitResult{}, fmt.Errorf("analyze %s: %w", u.Name, err)
	}
	adaptTargetTypography(&resp.DOM, opts.TargetLang)
	preview, err := base64.StdEncoding.DecodeString(resp.CleanPreviewPNGB64)
	if err != nil {
		return TranslatedUnitResult{}, fmt.Errorf("decode analysis %s: %w", u.Name, err)
	}
	id, err := o.store.SavePage(ctx, workID, opts.ChapterTitle, idx, u.Name, u.Blake3Hash, resp.DOM, u.PNGBytes, preview, "analyzed")
	if err != nil {
		return TranslatedUnitResult{}, fmt.Errorf("save analysis %s: %w", u.Name, err)
	}
	return TranslatedUnitResult{PageID: id, Filename: u.Name, DOM: resp.DOM, CompositePNG: preview}, nil
}

func NewOrchestrator(cfg config.Config, st *store.Store, client PageOperators, comp *narrative.Compiler) *Orchestrator {
	return &Orchestrator{
		cfg:      cfg,
		store:    st,
		client:   client,
		compiler: comp,
	}
}

func (o *Orchestrator) Config() config.Config {
	o.mu.RLock()
	defer o.mu.RUnlock()
	return o.cfg
}

func (o *Orchestrator) UpdateConfig(cfg config.Config) {
	o.mu.Lock()
	defer o.mu.Unlock()
	o.cfg = cfg
}

func emitProgress(opts TranslateBatchOptions, ev TranslateProgressEvent) {
	if opts.OnProgress != nil {
		opts.OnProgress(ev)
	}
}

func (o *Orchestrator) TranslatePages(
	ctx context.Context,
	inputPages []archive.InputPage,
	opts TranslateBatchOptions,
) (store.Work, []TranslatedUnitResult, error) {
	cfg := o.Config()
	if !opts.AnalyzeOnly && !o.compiler.HasBackend() {
		return store.Work{}, nil, narrative.ErrNoTranslationBackend
	}
	if len(inputPages) == 0 {
		return store.Work{}, nil, fmt.Errorf("no input pages provided")
	}
	if opts.WorkTitle == "" {
		opts.WorkTitle = "Untitled Comic"
	}
	if opts.ChapterTitle == "" {
		opts.ChapterTitle = "Chapter 1"
	}
	if opts.TargetLang == "" {
		opts.TargetLang = cfg.TargetLang
	}
	if opts.FormatProfile == "" {
		opts.FormatProfile = "auto"
	}

	work, err := o.store.EnsureWork(ctx, opts.WorkTitle, "auto", opts.TargetLang, opts.FormatProfile)
	if err != nil {
		return store.Work{}, nil, err
	}

	units, err := archive.BuildVirtualUnits(inputPages, maxCanvasHeight, func(topPNG, botPNG []byte) (bool, error) {
		if !allowSeamStitch(opts.FormatProfile) {
			return false, nil
		}
		return o.client.CheckSeam(ctx, topPNG, botPNG)
	})
	if err != nil {
		return store.Work{}, nil, fmt.Errorf("build virtual units: %w", err)
	}
	emitProgress(opts, TranslateProgressEvent{
		Stage:      "preparing",
		WorkID:     work.ID,
		TotalUnits: len(units),
		Message:    fmt.Sprintf("已切分并准备 %d 个画布单元", len(units)),
	})

	refPerUnit := resolveRefPNGsForUnits(inputPages, units, opts.RefPages)

	maxConc := min(max(1, cfg.MaxConcurrency), len(units))
	if opts.AnalyzeOnly {
		results, err := o.analyzeUnits(ctx, work, units, refPerUnit, opts, maxConc)
		return work, results, err
	}
	if len(units) == 1 {
		res, err := o.translateSinglePageScriptPipeline(ctx, work, units[0], refPerUnit[0], opts, !cfg.LLMVision)
		if err != nil {
			return work, nil, err
		}
		return work, []TranslatedUnitResult{res}, nil
	}
	const chapterPlanWindowSize = 10
	results, err := o.translatePagesWindowed(ctx, work, units, refPerUnit, opts, maxConc, !cfg.LLMVision, chapterPlanWindowSize)
	return work, results, err
}

// Analysis has no translation or rendering stage. Persist the clean preview
// once, then release results in input order regardless of worker completion.
func (o *Orchestrator) analyzeUnits(ctx context.Context, work store.Work, units []archive.VirtualUnit, refs [][]byte, opts TranslateBatchOptions, workers int) ([]TranslatedUnitResult, error) {
	ctx, cancel := context.WithCancel(ctx)
	var wg sync.WaitGroup
	defer wg.Wait()
	defer cancel()
	results := make([]TranslatedUnitResult, len(units))
	done := make([]chan error, len(units))
	jobs := make(chan int, len(units))
	for i := range units {
		done[i] = make(chan error, 1)
		jobs <- i
	}
	close(jobs)
	var completed atomic.Int32
	analyze := func(i int) error {
		u := units[i]
		emitProgress(opts, TranslateProgressEvent{
			Stage:          "analyzing",
			TotalUnits:     len(units),
			CompletedUnits: int(completed.Load()),
			UnitIndex:      i,
			Filename:       u.Name,
			Message:        fmt.Sprintf("正在分析与物理去字 (%d/%d): %s", i+1, len(units), u.Name),
		})
		result, err := o.analyzeAndSave(ctx, work.ID, i, u, refs[i], opts, true)
		if err != nil {
			return err
		}
		emitProgress(opts, TranslateProgressEvent{
			Stage:          "analyzed",
			TotalUnits:     len(units),
			CompletedUnits: int(completed.Load()),
			UnitIndex:      i,
			Filename:       u.Name,
			Message:        fmt.Sprintf("完成物理反编译 (%d/%d): %s", i+1, len(units), u.Name),
		})
		entries, err := archive.SliceCompositePNG(result.CompositePNG, u.SeamSlices, u.Name)
		if err != nil {
			return fmt.Errorf("slice clean preview %s: %w", u.Name, err)
		}
		result.SliceEntries = entries
		if opts.OnPageDone == nil {
			result = opts.retainedResult(result)
		}
		results[i] = result
		return nil
	}
	for range workers {
		wg.Go(func() {
			for i := range jobs {
				if ctx.Err() != nil {
					return
				}
				done[i] <- analyze(i)
			}
		})
	}
	for i, ch := range done {
		select {
		case <-ctx.Done():
			return nil, ctx.Err()
		case err := <-ch:
			if err != nil {
				return nil, err
			}
		}
		if opts.OnPageDone != nil {
			if err := opts.OnPageDone(results[i]); err != nil {
				return nil, err
			}
			results[i] = opts.retainedResult(results[i])
		}
		count := int(completed.Add(1))
		emitProgress(opts, TranslateProgressEvent{
			Stage:          "page_done",
			WorkID:         work.ID,
			TotalUnits:     len(units),
			CompletedUnits: count,
			UnitIndex:      i,
			Filename:       units[i].Name,
			PageID:         results[i].PageID,
			Message:        fmt.Sprintf("已完成 (%d/%d): %s", count, len(units), units[i].Name),
		})
		units[i].PNGBytes = nil
	}
	return results, nil
}

// Perception chooses the regions to preserve. Restoration, chapter planning and
// localization can then run concurrently.
func (o *Orchestrator) translateSinglePageScriptPipeline(
	ctx context.Context,
	work store.Work,
	unit archive.VirtualUnit,
	refPNG []byte,
	opts TranslateBatchOptions,
	recognizeText bool,
) (TranslatedUnitResult, error) {
	emitProgress(opts, TranslateProgressEvent{
		Stage:          "analyzing",
		TotalUnits:     1,
		CompletedUnits: 0,
		UnitIndex:      0,
		Filename:       unit.Name,
		Message:        fmt.Sprintf("正在版面检测 (1/1): %s", unit.Name),
	})

	pageID, layoutToken, layoutDOM, err := o.detectAndSave(ctx, work.ID, 0, unit, refPNG, opts, recognizeText)
	if err != nil {
		return TranslatedUnitResult{}, err
	}

	emitProgress(opts, TranslateProgressEvent{
		Stage:          "translating",
		TotalUnits:     1,
		CompletedUnits: 0,
		UnitIndex:      0,
		Filename:       unit.Name,
		Message:        fmt.Sprintf("正在视觉识字与场景解析 (1/1): %s", unit.Name),
	})
	perceiveCtx := narrative.WithPageCompileOptions(ctx, narrative.PageCompileOptions{TargetLang: opts.TargetLang})
	if pErr := o.compiler.PerceivePageDOM(perceiveCtx, o.store, work.ID, opts.ChapterTitle, 0, &layoutDOM, unit.PNGBytes); pErr != nil {
		return TranslatedUnitResult{}, fmt.Errorf("compile narrative %s: %w", unit.Name, pErr)
	}

	excludeIDs := collectExcludedNodeIDs(layoutDOM)

	snap := narrative.BuildPageScriptSnapshot(0, unit.Name, &layoutDOM)

	stage3DOM := layoutDOM
	stage3DOM.Nodes = slices.Clone(layoutDOM.Nodes)
	stage3DOM.RejectedRegions = slices.Clone(layoutDOM.RejectedRegions)

	restoreDone := make(chan struct{})
	var restoreResp AnalyzeResponse
	var restoreErr error
	go func() {
		defer close(restoreDone)
		resResp, rErr := o.client.RestorePage(ctx, layoutToken, unit.PNGBytes, refPNG, opts.FormatProfile, unit.SeamSlices, recognizeText, excludeIDs)
		if rErr != nil {
			restoreErr = fmt.Errorf("restore page %s: %w", unit.Name, rErr)
			return
		}
		adaptTargetTypography(&resResp.DOM, opts.TargetLang)
		restoreResp = resResp
		emitProgress(opts, TranslateProgressEvent{
			Stage:          "analyzed",
			TotalUnits:     1,
			CompletedUnits: 0,
			UnitIndex:      0,
			Filename:       unit.Name,
			Message:        fmt.Sprintf("完成物理去字 (1/1): %s", unit.Name),
		})
	}()

	planCtx, cancelPlan := context.WithCancel(ctx)
	planDone := make(chan struct{})
	var planErr error
	if len(snap.Lines) == 0 {
		close(planDone)
	} else {
		go func() {
			defer close(planDone)
			_, planErr = o.compiler.PlanChapterWindow(planCtx, o.store, work.ID, opts.ChapterTitle, opts.TargetLang, []narrative.PageScriptSnapshot{snap})
		}()
	}
	defer func() { cancelPlan(); <-planDone }()

	emitProgress(opts, TranslateProgressEvent{
		Stage:          "translating",
		TotalUnits:     1,
		CompletedUnits: 0,
		UnitIndex:      0,
		Filename:       unit.Name,
		Message:        fmt.Sprintf("正在进行剧本本地化与润色 (1/1): %s", unit.Name),
	})
	compileCtx := narrative.WithPageCompileOptions(ctx, narrative.PageCompileOptions{
		AlreadyPerceived: true,
		SkipChapterPlan:  true,
	})
	stage3Err := o.compiler.CompilePageTranslations(compileCtx, o.store, work.ID, opts.ChapterTitle, 0, opts.TargetLang, &stage3DOM, unit.PNGBytes)
	<-restoreDone
	if stage3Err != nil {
		return TranslatedUnitResult{}, o.recordFailedCompilation(ctx, unit.Name, pageID, stage3DOM, restoreResp, stage3Err, restoreErr)
	}
	if restoreErr != nil {
		return TranslatedUnitResult{}, restoreErr
	}

	pageDOM, err := o.finishRestoration(ctx, unit, refPNG, opts, layoutToken, recognizeText, restoreResp.DOM, stage3DOM)
	if err != nil {
		return TranslatedUnitResult{}, err
	}
	if err := o.store.UpdatePageDOMAndStatus(ctx, pageID, pageDOM, []byte{}, renderPendingStatus); err != nil {
		return TranslatedUnitResult{}, err
	}

	emitProgress(opts, TranslateProgressEvent{
		Stage:          "rendering",
		TotalUnits:     1,
		CompletedUnits: 0,
		UnitIndex:      0,
		Filename:       unit.Name,
		Message:        fmt.Sprintf("正在进行 SDF 嵌字与无缝回贴 (1/1): %s", unit.Name),
	})
	renResp, rErr := o.client.Render(ctx, unit.PNGBytes, pageDOM, opts.TargetLang)
	if rErr != nil {
		return TranslatedUnitResult{}, fmt.Errorf("render %s: %w", unit.Name, rErr)
	}
	renResp = o.applyRenderFeedbackCompression(ctx, work.ID, opts.ChapterTitle, 0, opts.TargetLang, unit.PNGBytes, renResp)
	pageDOM = renResp.DOM
	compBytes, sliceOutputs, dErr := decodeRenderSlices(renResp, unit.SeamSlices, unit.Name)
	if dErr != nil {
		return TranslatedUnitResult{}, dErr
	}
	if err := o.store.UpdatePageDOMAndStatus(ctx, pageID, pageDOM, compBytes, "translated"); err != nil {
		return TranslatedUnitResult{}, fmt.Errorf("save page %s: %w", unit.Name, err)
	}

	<-planDone
	if planErr != nil && ctx.Err() == nil {
		log.Printf("[orchestrator] single-page Stage-2 chapter plan failed (%s): %v", unit.Name, planErr)
	}

	emitProgress(opts, TranslateProgressEvent{
		Stage:          "page_done",
		WorkID:         work.ID,
		TotalUnits:     1,
		CompletedUnits: 1,
		UnitIndex:      0,
		Filename:       unit.Name,
		PageID:         pageID,
		Message:        fmt.Sprintf("已完成 (1/1): %s", unit.Name),
	})

	res := TranslatedUnitResult{
		PageID:       pageID,
		Filename:     unit.Name,
		CompositePNG: compBytes,
		SliceEntries: sliceOutputs,
		DOM:          pageDOM,
	}
	if opts.OnPageDone != nil {
		if cbErr := opts.OnPageDone(res); cbErr != nil {
			return TranslatedUnitResult{}, cbErr
		}
	}
	return opts.retainedResult(res), nil
}

// translatePagesWindowed decouples local GPU workers (DetectLayout / RestorePage)
// from remote LLM HTTP concurrency (Stage-1 & Stage-3 up to cfg.LLMMaxConcurrency concurrent calls),
// and runs RestorePage exactly once per page with Stage-1's rejected regions already
// excluded, completely overlapped with Stage-2 planning and parallel Stage-3 localization.
func (o *Orchestrator) translatePagesWindowed(
	ctx context.Context,
	work store.Work,
	units []archive.VirtualUnit,
	refPerUnit [][]byte,
	opts TranslateBatchOptions,
	gpuConc int,
	recognizeText bool,
	windowSize int,
) ([]TranslatedUnitResult, error) {
	llmMaxConc := o.Config().LLMMaxConcurrency
	if llmMaxConc <= 0 {
		llmMaxConc = 8
	}
	if llmMaxConc > 16 {
		llmMaxConc = 16
	}

	type winPageState struct {
		layoutReady chan struct{}
		restoreDone chan struct{}
		stage3Done  chan struct{}
		layoutToken string
		pageID      int64
		layoutDOM   dom.PageDOM
		stage3DOM   dom.PageDOM
		layoutErr   error
		perceiveErr error
		restoreErr  error
		stage3Err   error
		restoreResp AnalyzeResponse
	}
	type restoreJob struct {
		localIdx   int
		excludeIDs []string
	}

	var completedUnits atomic.Int32
	results := make([]TranslatedUnitResult, 0, len(units))

	for wStart := 0; wStart < len(units); wStart += windowSize {
		wEnd := min(wStart+windowSize, len(units))
		wLen := wEnd - wStart
		llmConc := min(wLen, llmMaxConc)

		winCtx, cancelWin := context.WithCancel(ctx)
		states := make([]*winPageState, wLen)
		for li := 0; li < wLen; li++ {
			states[li] = &winPageState{
				layoutReady: make(chan struct{}),
				restoreDone: make(chan struct{}),
				stage3Done:  make(chan struct{}),
			}
		}

		detectCh := make(chan int, wLen)
		for li := 0; li < wLen; li++ {
			detectCh <- li
		}
		close(detectCh)
		restoreCh := make(chan restoreJob, wLen)

		// Keep DetectLayout concurrency bounded by gpuConc so single-concurrency
		// runs dispatch page 0 immediately to Stage-1 LLM without Python GIL / ONNX
		// thread-pool convoy contention.
		var detectWg sync.WaitGroup
		detectWorkers := min(wLen, gpuConc)
		for w := 0; w < detectWorkers; w++ {
			detectWg.Add(1)
			go func() {
				defer detectWg.Done()
				for li := range detectCh {
					idx := wStart + li
					u := units[idx]
					refPNG := refPerUnit[idx]
					st := states[li]

					if winCtx.Err() != nil {
						st.layoutErr = winCtx.Err()
						close(st.layoutReady)
						close(st.restoreDone)
						continue
					}
					emitProgress(opts, TranslateProgressEvent{
						Stage:          "analyzing",
						TotalUnits:     len(units),
						CompletedUnits: int(completedUnits.Load()),
						UnitIndex:      idx,
						Filename:       u.Name,
						Message:        fmt.Sprintf("正在版面检测 (%d/%d): %s", idx+1, len(units), u.Name),
					})

					st.pageID, st.layoutToken, st.layoutDOM, st.layoutErr = o.detectAndSave(winCtx, work.ID, idx, u, refPNG, opts, recognizeText)
					close(st.layoutReady)
					if st.layoutErr != nil {
						close(st.restoreDone)
					}
				}
			}()
		}

		var gpuWg sync.WaitGroup
		restoreWorkers := min(gpuConc, wLen)
		for w := 0; w < restoreWorkers; w++ {
			gpuWg.Add(1)
			go func() {
				defer gpuWg.Done()
				// Wait for fast DetectLayout wave to finish before launching CUDA LaMa restores
				// so CTD and LaMa never contend on GPU/CPU.
				detectWg.Wait()
				for job := range restoreCh {
					li := job.localIdx
					idx := wStart + li
					u := units[idx]
					refPNG := refPerUnit[idx]
					st := states[li]
					if winCtx.Err() != nil {
						st.restoreErr = winCtx.Err()
						close(st.restoreDone)
						continue
					}
					resResp, rErr := o.client.RestorePage(winCtx, st.layoutToken, u.PNGBytes, refPNG, opts.FormatProfile, u.SeamSlices, recognizeText, job.excludeIDs)
					if rErr != nil {
						st.restoreErr = fmt.Errorf("restore page %s: %w", u.Name, rErr)
					} else {
						adaptTargetTypography(&resResp.DOM, opts.TargetLang)
						st.restoreResp = resResp
					}
					close(st.restoreDone)
					if rErr == nil {
						emitProgress(opts, TranslateProgressEvent{
							Stage:          "analyzed",
							TotalUnits:     len(units),
							CompletedUnits: int(completedUnits.Load()),
							UnitIndex:      idx,
							Filename:       u.Name,
							Message:        fmt.Sprintf("完成物理去字 (%d/%d): %s", idx+1, len(units), u.Name),
						})
					}
				}
			}()
		}

		// Stage 1: Concurrent VLM perception across the window (decoupled from GPU concurrency).
		stage1Ch := make(chan int, wLen)
		for li := 0; li < wLen; li++ {
			stage1Ch <- li
		}
		close(stage1Ch)

		var stage1Wg sync.WaitGroup
		for w := 0; w < llmConc; w++ {
			stage1Wg.Add(1)
			go func() {
				defer stage1Wg.Done()
				for li := range stage1Ch {
					idx := wStart + li
					u := units[idx]
					st := states[li]
					<-st.layoutReady
					if st.layoutErr != nil {
						cancelWin()
						continue
					}
					if winCtx.Err() != nil {
						st.perceiveErr = winCtx.Err()
						close(st.restoreDone)
						continue
					}
					emitProgress(opts, TranslateProgressEvent{
						Stage:          "translating",
						TotalUnits:     len(units),
						CompletedUnits: int(completedUnits.Load()),
						UnitIndex:      idx,
						Filename:       u.Name,
						Message:        fmt.Sprintf("正在视觉识字与场景解析 (%d/%d): %s", idx+1, len(units), u.Name),
					})
					perceiveCtx := narrative.WithPageCompileOptions(winCtx, narrative.PageCompileOptions{TargetLang: opts.TargetLang})
					if pErr := o.compiler.PerceivePageDOM(perceiveCtx, o.store, work.ID, opts.ChapterTitle, idx, &st.layoutDOM, u.PNGBytes); pErr != nil {
						st.perceiveErr = pErr
						close(st.restoreDone)
						cancelWin()
						continue
					}
					restoreCh <- restoreJob{localIdx: li, excludeIDs: collectExcludedNodeIDs(st.layoutDOM)}
				}
			}()
		}
		stage1Wg.Wait()
		close(restoreCh)

		// Check Stage-1 / DetectLayout errors in page order.
		for li := 0; li < wLen; li++ {
			st := states[li]
			if st.layoutErr != nil {
				cancelWin()
				gpuWg.Wait()
				return nil, st.layoutErr
			}
			if st.perceiveErr != nil {
				cancelWin()
				gpuWg.Wait()
				u := units[wStart+li]
				return nil, fmt.Errorf("compile narrative %s: %w", u.Name, st.perceiveErr)
			}
		}

		// Stage 2: Single shared chapter-window director plan while GPU finishes RestorePage in background.
		snapshots := make([]narrative.PageScriptSnapshot, wLen)
		for li := 0; li < wLen; li++ {
			snapshots[li] = narrative.BuildPageScriptSnapshot(wStart+li, units[wStart+li].Name, &states[li].layoutDOM)
		}
		emitProgress(opts, TranslateProgressEvent{
			Stage:          "translating",
			TotalUnits:     len(units),
			CompletedUnits: int(completedUnits.Load()),
			UnitIndex:      wStart,
			Filename:       units[wStart].Name,
			Message:        fmt.Sprintf("正在统筹整话角色人设、称谓与术语 (%d-%d/%d)", wStart+1, wEnd, len(units)),
		})
		if _, planErr := o.compiler.PlanChapterWindow(winCtx, o.store, work.ID, opts.ChapterTitle, opts.TargetLang, snapshots); planErr != nil {
			cancelWin()
			gpuWg.Wait()
			return nil, fmt.Errorf("plan chapter window [%d,%d): %w", wStart, wEnd, planErr)
		}

		// Stage 3: Concurrent whole-page script localization across the window,
		// supplying each page with both its immediately preceding page's Stage-1 script
		// and its immediately following page's preview.
		precedingPerPage := make([][]store.DialogueTurn, wLen)
		nextPreviewPerPage := make([][]narrative.NextPagePreviewLine, wLen)
		for li := 0; li < wLen; li++ {
			if li > 0 {
				precedingPerPage[li] = narrative.BuildWindowPrecedingDialogue(&states[li-1].layoutDOM, 6)
			}
			if li+1 < wLen {
				nextPreviewPerPage[li] = narrative.BuildNextPagePreview(&states[li+1].layoutDOM, 4)
			}
			states[li].stage3DOM = states[li].layoutDOM
			states[li].stage3DOM.Nodes = slices.Clone(states[li].layoutDOM.Nodes)
			states[li].stage3DOM.RejectedRegions = slices.Clone(states[li].layoutDOM.RejectedRegions)
		}

		stage3Ch := make(chan int, wLen)
		for li := 0; li < wLen; li++ {
			stage3Ch <- li
		}
		close(stage3Ch)

		var stage3Wg sync.WaitGroup
		for w := 0; w < llmConc; w++ {
			stage3Wg.Add(1)
			go func() {
				defer stage3Wg.Done()
				for li := range stage3Ch {
					idx := wStart + li
					u := units[idx]
					st := states[li]
					if winCtx.Err() != nil {
						st.stage3Err = winCtx.Err()
						close(st.stage3Done)
						continue
					}
					emitProgress(opts, TranslateProgressEvent{
						Stage:          "translating",
						TotalUnits:     len(units),
						CompletedUnits: int(completedUnits.Load()),
						UnitIndex:      idx,
						Filename:       u.Name,
						Message:        fmt.Sprintf("正在进行剧本本地化与润色 (%d/%d): %s", idx+1, len(units), u.Name),
					})
					compileCtx := narrative.WithPageCompileOptions(winCtx, narrative.PageCompileOptions{
						AlreadyPerceived:  true,
						SkipChapterPlan:   true,
						PrecedingDialogue: precedingPerPage[li],
						NextPagePreview:   nextPreviewPerPage[li],
					})
					st.stage3Err = o.compiler.CompilePageTranslations(compileCtx, o.store, work.ID, opts.ChapterTitle, idx, opts.TargetLang, &st.stage3DOM, u.PNGBytes)
					close(st.stage3Done)
					if st.stage3Err != nil {
						cancelWin()
					}
				}
			}()
		}

		// Finalize, render, and persist pages in strict reading/page order as each completes.
		for li := 0; li < wLen; li++ {
			idx := wStart + li
			unit := units[idx]
			st := states[li]
			<-st.stage3Done
			<-st.restoreDone
			if st.stage3Err != nil {
				cancelWin()
				stage3Wg.Wait()
				gpuWg.Wait()
				return nil, o.recordFailedCompilation(ctx, unit.Name, st.pageID, st.stage3DOM, st.restoreResp, st.stage3Err, st.restoreErr)
			}
			if st.restoreErr != nil {
				cancelWin()
				stage3Wg.Wait()
				gpuWg.Wait()
				return nil, st.restoreErr
			}
			pageDOM, err := o.finishRestoration(ctx, unit, refPerUnit[idx], opts, st.layoutToken, recognizeText, st.restoreResp.DOM, st.stage3DOM)
			if err != nil {
				cancelWin()
				stage3Wg.Wait()
				gpuWg.Wait()
				return nil, err
			}
			if err := o.store.UpdatePageDOMAndStatus(ctx, st.pageID, pageDOM, []byte{}, renderPendingStatus); err != nil {
				cancelWin()
				stage3Wg.Wait()
				gpuWg.Wait()
				return nil, err
			}
			emitProgress(opts, TranslateProgressEvent{
				Stage:          "rendering",
				TotalUnits:     len(units),
				CompletedUnits: int(completedUnits.Load()),
				UnitIndex:      idx,
				Filename:       unit.Name,
				Message:        fmt.Sprintf("正在进行 SDF 嵌字与无缝回贴 (%d/%d): %s", idx+1, len(units), unit.Name),
			})
			renResp, rErr := o.client.Render(ctx, unit.PNGBytes, pageDOM, opts.TargetLang)
			if rErr != nil {
				cancelWin()
				stage3Wg.Wait()
				gpuWg.Wait()
				return nil, fmt.Errorf("render %s: %w", unit.Name, rErr)
			}
			renResp = o.applyRenderFeedbackCompression(ctx, work.ID, opts.ChapterTitle, idx, opts.TargetLang, unit.PNGBytes, renResp)
			pageDOM = renResp.DOM
			compBytes, sliceOutputs, dErr := decodeRenderSlices(renResp, unit.SeamSlices, unit.Name)
			if dErr != nil {
				cancelWin()
				stage3Wg.Wait()
				gpuWg.Wait()
				return nil, dErr
			}
			if err := o.store.UpdatePageDOMAndStatus(ctx, st.pageID, pageDOM, compBytes, "translated"); err != nil {
				cancelWin()
				stage3Wg.Wait()
				gpuWg.Wait()
				return nil, fmt.Errorf("save page %s: %w", unit.Name, err)
			}
			doneCount := int(completedUnits.Add(1))
			emitProgress(opts, TranslateProgressEvent{
				Stage:          "page_done",
				WorkID:         work.ID,
				TotalUnits:     len(units),
				CompletedUnits: doneCount,
				UnitIndex:      idx,
				Filename:       unit.Name,
				PageID:         st.pageID,
				Message:        fmt.Sprintf("已完成 (%d/%d): %s", doneCount, len(units), unit.Name),
			})
			res := TranslatedUnitResult{
				PageID:       st.pageID,
				Filename:     unit.Name,
				CompositePNG: compBytes,
				SliceEntries: sliceOutputs,
				DOM:          pageDOM,
			}
			if opts.OnPageDone != nil {
				if cbErr := opts.OnPageDone(res); cbErr != nil {
					cancelWin()
					stage3Wg.Wait()
					gpuWg.Wait()
					return nil, cbErr
				}
			}
			results = append(results, opts.retainedResult(res))
			states[li] = nil
			units[idx].PNGBytes = nil
		}

		stage3Wg.Wait()
		gpuWg.Wait()
		cancelWin()
	}

	return results, nil
}

// StreamPageItem is fed into TranslatePageStream as pages finish downloading in the background.
type StreamPageItem = archive.StreamedPage

// TranslatePageStream runs a 3-stage causal pipeline over an upstream download stream:
// Stage A aggregates consecutive Webtoon slices across active seams into virtual units,
// Stage B runs parallel DetectLayout + RestorePage workers, and Stage C compiles narrative
// translations sequentially in unit order (overlapping compilation with each unit's own Z0/Z2
// restoration), then applies closed-loop rejection decontamination, SDF rendering, feedback
// compression, lossless re-slicing, SQLite persistence, and streaming delivery.
func (o *Orchestrator) TranslatePageStream(
	ctx context.Context,
	totalExpected int,
	stream <-chan StreamPageItem,
	opts TranslateBatchOptions,
) (store.Work, []TranslatedUnitResult, error) {
	cfg := o.Config()
	if !opts.AnalyzeOnly && !o.compiler.HasBackend() {
		return store.Work{}, nil, narrative.ErrNoTranslationBackend
	}
	if opts.WorkTitle == "" {
		opts.WorkTitle = "Untitled Comic"
	}
	if opts.ChapterTitle == "" {
		opts.ChapterTitle = "Chapter 1"
	}
	if opts.TargetLang == "" {
		opts.TargetLang = cfg.TargetLang
	}
	if opts.FormatProfile == "" {
		opts.FormatProfile = "auto"
	}
	var savedPages map[string]store.PageSummary
	if opts.Resume {
		works, err := o.store.ListWorks(ctx)
		if err != nil {
			return store.Work{}, nil, err
		}
		for _, previous := range works {
			if previous.Title != opts.WorkTitle || previous.TargetLang != opts.TargetLang {
				continue
			}
			pages, err := o.store.ListPages(ctx, previous.ID, false)
			if err != nil {
				return store.Work{}, nil, err
			}
			savedPages = make(map[string]store.PageSummary)
			for _, page := range pages {
				if page.ChapterTitle == opts.ChapterTitle && (opts.FormatProfile == "auto" || page.FormatProfile == opts.FormatProfile) {
					savedPages[page.Filename] = page
				}
			}
			break
		}
	}

	work, err := o.store.EnsureWork(ctx, opts.WorkTitle, "auto", opts.TargetLang, opts.FormatProfile)
	if err != nil {
		return store.Work{}, nil, err
	}
	emitProgress(opts, TranslateProgressEvent{
		Stage:      "downloading",
		WorkID:     work.ID,
		TotalUnits: totalExpected,
		Message:    fmt.Sprintf("已创建作品《%s》，正在边下载边翻译（共 %d 页）", work.Title, totalExpected),
	})

	recognizeText := opts.AnalyzeOnly || !cfg.LLMVision
	maxConc := cfg.MaxConcurrency
	if maxConc < 1 {
		maxConc = 1
	}

	streamCtx, cancelStream := context.WithCancel(ctx)
	defer cancelStream()

	type streamUnitSlot struct {
		unitIdx      int
		total        int
		unit         archive.VirtualUnit
		downloadErr  error
		failFilename string
		layoutReady  chan struct{}
		restoreDone  chan struct{}
		layoutToken  string
		pageID       int64
		layoutDOM    dom.PageDOM
		layoutErr    error
		preview      []byte
		restoreResp  AnalyzeResponse
		restoreErr   error
		saved        *store.PageRecord
	}

	bufCap := maxConc * 2
	if bufCap < 8 {
		bufCap = 8
	}
	detectQueue := make(chan *streamUnitSlot, bufCap)
	causalQueue := make(chan *streamUnitSlot, bufCap)

	closedCh := make(chan struct{})
	close(closedCh)

	// A failed seam decision invalidates the group boundary. Never silently split it.
	var seamErr error
	var aggregator sync.WaitGroup
	aggregator.Go(func() {
		defer close(detectQueue)
		defer close(causalQueue)

		type pendingSlice struct {
			unitIdx int
			page    archive.InputPage
		}
		var group []pendingSlice
		names := make(archive.PageNames)
		totalH := 0
		seenTotal := totalExpected

		flushGroup := func() bool {
			if len(group) == 0 {
				return false
			}
			unitIdx := group[0].unitIdx
			unitTotal := seenTotal
			pages := make([]archive.InputPage, len(group))
			for i, g := range group {
				pages[i] = g.page
			}
			clear(group)
			group = group[:0]
			totalH = 0

			unit, bErr := archive.BuildSingleVirtualUnit(pages)
			if bErr != nil {
				slot := &streamUnitSlot{
					unitIdx:      unitIdx,
					total:        unitTotal,
					failFilename: pages[0].Filename,
					downloadErr:  fmt.Errorf("stitch unit %s: %w", pages[0].Filename, bErr),
					layoutReady:  closedCh,
					restoreDone:  closedCh,
				}
				select {
				case <-streamCtx.Done():
					return true
				case causalQueue <- slot:
				}
				return false
			}
			names.AssignUnit(&unit)
			slot := &streamUnitSlot{
				unitIdx:     unitIdx,
				total:       unitTotal,
				unit:        unit,
				layoutReady: make(chan struct{}),
				restoreDone: make(chan struct{}),
			}
			select {
			case <-streamCtx.Done():
				return true
			case detectQueue <- slot:
			}
			select {
			case <-streamCtx.Done():
				return true
			case causalQueue <- slot:
			}
			return false
		}

		for {
			var item StreamPageItem
			var ok bool
			select {
			case <-streamCtx.Done():
				return
			case item, ok = <-stream:
				if !ok {
					flushGroup()
					return
				}
			}
			if item.Total > seenTotal {
				seenTotal = item.Total
			}
			if item.Err != nil {
				if flushGroup() {
					return
				}
				if item.Page.Filename != "" {
					item.Page.Filename = names.Take(item.Page.Filename)
				}
				slot := &streamUnitSlot{
					unitIdx:      item.Index,
					total:        seenTotal,
					failFilename: item.Page.Filename,
					downloadErr:  fmt.Errorf("download page %d: %w", item.Index+1, item.Err),
					layoutReady:  closedCh,
					restoreDone:  closedCh,
				}
				select {
				case <-streamCtx.Done():
					return
				case causalQueue <- slot:
				}
				continue
			}

			page := normalizeStreamInputPage(item.Page)
			if len(group) > 0 {
				prev := group[len(group)-1]
				canStitch := allowSeamStitch(opts.FormatProfile) &&
					item.Index == prev.unitIdx+1 &&
					prev.page.Width > 0 &&
					prev.page.Width == page.Width &&
					totalH+page.Height <= maxCanvasHeight
				if canStitch {
					stitch, sErr := o.client.CheckSeam(streamCtx, prev.page.PNGBytes, page.PNGBytes)
					if sErr != nil {
						seamErr = fmt.Errorf("check seam %s / %s: %w", prev.page.Filename, page.Filename, sErr)
						return
					}
					canStitch = stitch
				}
				if !canStitch {
					if flushGroup() {
						return
					}
				}
			}
			group = append(group, pendingSlice{unitIdx: item.Index, page: page})
			totalH += page.Height
		}
	})

	var doneCount atomic.Int32
	var results []TranslatedUnitResult
	failedCount := 0
	var fatalErr error

	recordError := func(idx int, filename string, pageErr error) bool {
		if opts.ContinueOnError {
			failedCount++
			if opts.OnPageError != nil {
				opts.OnPageError(idx, filename, pageErr)
			}
			return false
		}
		if fatalErr == nil {
			fatalErr = pageErr
			cancelStream()
		}
		return true
	}

	// Stage B: Bounded-concurrency parallel layout detection + visual restoration pool.
	var detectWg sync.WaitGroup
	for w := 0; w < maxConc; w++ {
		detectWg.Add(1)
		go func() {
			defer detectWg.Done()
			for slot := range detectQueue {
				func(s *streamUnitSlot) {
					readyClosed := false
					defer func() {
						if !readyClosed {
							close(s.layoutReady)
						}
						close(s.restoreDone)
					}()

					if streamCtx.Err() != nil {
						s.layoutErr = streamCtx.Err()
						return
					}

					u := s.unit
					idx := s.unitIdx
					if previous, ok := savedPages[u.Name]; ok && previous.PageIndex == idx && u.Blake3Hash != "" {
						record, err := o.store.GetPage(streamCtx, previous.ID)
						if err != nil {
							s.layoutErr = fmt.Errorf("load checkpoint %s: %w", u.Name, err)
							return
						}
						analysisPreview := record.Summary.Status == "analyzed" && record.HasExportableComposite()
						languageMatches := record.DOM.TargetLang == "" || strings.EqualFold(record.DOM.TargetLang, opts.TargetLang)
						if record.Blake3Hash == u.Blake3Hash && languageMatches && (!opts.AnalyzeOnly || analysisPreview) {
							s.pageID = record.Summary.ID
							s.saved = &record
							return
						}
					}
					emitProgress(opts, TranslateProgressEvent{
						Stage:          "analyzing",
						WorkID:         work.ID,
						TotalUnits:     s.total,
						CompletedUnits: int(doneCount.Load()),
						UnitIndex:      idx,
						Filename:       u.Name,
						Message:        fmt.Sprintf("正在分析与去字 (%d/%d): %s", idx+1, s.total, u.Name),
					})

					if opts.AnalyzeOnly {
						result, err := o.analyzeAndSave(streamCtx, work.ID, idx, u, nil, opts, recognizeText)
						s.pageID, s.layoutDOM, s.preview, s.layoutErr = result.PageID, result.DOM, result.CompositePNG, err
						return
					}
					s.pageID, s.layoutToken, s.layoutDOM, s.layoutErr = o.detectAndSave(streamCtx, work.ID, idx, u, nil, opts, recognizeText)
					if s.layoutErr != nil {
						return
					}
					excluded := collectExcludedNodeIDs(s.layoutDOM)
					readyClosed = true
					close(s.layoutReady)

					resResp, rErr := o.client.RestorePage(streamCtx, s.layoutToken, u.PNGBytes, nil, opts.FormatProfile, u.SeamSlices, recognizeText, excluded)
					if rErr != nil {
						s.restoreErr = fmt.Errorf("restore page %s: %w", u.Name, rErr)
					} else {
						adaptTargetTypography(&resResp.DOM, opts.TargetLang)
						s.restoreResp = resResp
					}
				}(slot)
			}
		}()
	}

	// Stage C: Sequential causal narrative compilation + decontamination + render + slice + persist.
causalLoop:
	for slot := range causalQueue {
		if slot.downloadErr != nil {
			if recordError(slot.unitIdx, slot.failFilename, slot.downloadErr) {
				break causalLoop
			}
			continue
		}

		select {
		case <-streamCtx.Done():
			break causalLoop
		case <-slot.layoutReady:
		}
		if slot.layoutErr != nil {
			select {
			case <-streamCtx.Done():
			case <-slot.restoreDone:
			}
			if recordError(slot.unitIdx, slot.unit.Name, slot.layoutErr) {
				break causalLoop
			}
			continue
		}

		u := slot.unit
		idx := slot.unitIdx
		total := slot.total
		pageID := slot.pageID
		pageDOM := slot.layoutDOM

		var compBytes []byte
		var sliceOutputs []archive.OutputEntry
		if slot.saved != nil {
			record := *slot.saved
			var err error
			complete := record.HasCompletedTranslation() &&
				len(record.CompositePNG) > 0 && (len(record.DOM.Nodes) == 0 || record.DOM.Metrics.RenderMs > 0)
			if !opts.AnalyzeOnly && !complete {
				record, err = o.ResumeStoredPage(streamCtx, pageID, opts.TargetLang)
			}
			if err == nil {
				pageDOM = record.DOM
				compBytes = record.CompositePNG
				sliceOutputs, err = archive.SliceCompositePNG(compBytes, u.SeamSlices, u.Name)
			}
			if err != nil {
				if recordError(idx, u.Name, fmt.Errorf("resume %s: %w", u.Name, err)) {
					break causalLoop
				}
				continue
			}
		} else if opts.AnalyzeOnly {
			select {
			case <-streamCtx.Done():
				break causalLoop
			case <-slot.restoreDone:
			}
			compBytes = slot.preview
			var sErr error
			sliceOutputs, sErr = archive.SliceCompositePNG(compBytes, u.SeamSlices, u.Name)
			if sErr != nil {
				if recordError(idx, u.Name, fmt.Errorf("slice clean preview %s: %w", u.Name, sErr)) {
					break causalLoop
				}
				continue
			}
		} else {
			emitProgress(opts, TranslateProgressEvent{
				Stage:          "translating",
				WorkID:         work.ID,
				TotalUnits:     total,
				CompletedUnits: int(doneCount.Load()),
				UnitIndex:      idx,
				Filename:       u.Name,
				Message:        fmt.Sprintf("正在视觉翻译 (%d/%d): %s", idx+1, total, u.Name),
			})
			cErr := o.compiler.CompilePageTranslations(streamCtx, o.store, work.ID, opts.ChapterTitle, idx, opts.TargetLang, &pageDOM, u.PNGBytes)
			select {
			case <-streamCtx.Done():
				break causalLoop
			case <-slot.restoreDone:
			}
			if cErr != nil {
				if recordError(idx, u.Name, o.recordFailedCompilation(streamCtx, u.Name, pageID, pageDOM, slot.restoreResp, cErr, slot.restoreErr)) {
					break causalLoop
				}
				continue
			}
			if slot.restoreErr != nil {
				if recordError(idx, u.Name, slot.restoreErr) {
					break causalLoop
				}
				continue
			}
			var mergeErr error
			pageDOM, mergeErr = o.finishRestoration(streamCtx, u, nil, opts, slot.layoutToken, recognizeText, slot.restoreResp.DOM, pageDOM)
			if mergeErr != nil {
				if recordError(idx, u.Name, mergeErr) {
					break causalLoop
				}
				continue
			}
			if uErr := o.store.UpdatePageDOMAndStatus(streamCtx, pageID, pageDOM, []byte{}, renderPendingStatus); uErr != nil {
				if recordError(idx, u.Name, fmt.Errorf("save narrative %s: %w", u.Name, uErr)) {
					break causalLoop
				}
				continue
			}

			emitProgress(opts, TranslateProgressEvent{
				Stage:          "rendering",
				WorkID:         work.ID,
				TotalUnits:     total,
				CompletedUnits: int(doneCount.Load()),
				UnitIndex:      idx,
				Filename:       u.Name,
				Message:        fmt.Sprintf("正在 SDF 嵌字 (%d/%d): %s", idx+1, total, u.Name),
			})
			renResp, rErr := o.client.Render(streamCtx, u.PNGBytes, pageDOM, opts.TargetLang)
			if rErr != nil {
				if recordError(idx, u.Name, fmt.Errorf("render %s: %w", u.Name, rErr)) {
					break causalLoop
				}
				continue
			}
			renResp = o.applyRenderFeedbackCompression(streamCtx, work.ID, opts.ChapterTitle, idx, opts.TargetLang, u.PNGBytes, renResp)
			pageDOM = renResp.DOM
			var dErr2 error
			compBytes, sliceOutputs, dErr2 = decodeRenderSlices(renResp, u.SeamSlices, u.Name)
			if dErr2 != nil {
				if recordError(idx, u.Name, dErr2) {
					break causalLoop
				}
				continue
			}
			if uErr := o.store.UpdatePageDOMAndStatus(streamCtx, pageID, pageDOM, compBytes, "translated"); uErr != nil {
				if recordError(idx, u.Name, fmt.Errorf("save page %s: %w", u.Name, uErr)) {
					break causalLoop
				}
				continue
			}
		}

		res := TranslatedUnitResult{
			PageID:       pageID,
			Filename:     u.Name,
			CompositePNG: compBytes,
			SliceEntries: sliceOutputs,
			DOM:          pageDOM,
		}
		if opts.OnPageDone != nil {
			cbErr := opts.OnPageDone(res)
			if cbErr != nil {
				if recordError(idx, u.Name, cbErr) {
					break causalLoop
				}
				continue
			}
			res.CompositePNG = nil
			res.DOM = dom.PageDOM{}
		}
		results = append(results, opts.retainedResult(res))

		doneNow := int(doneCount.Add(1))
		emitProgress(opts, TranslateProgressEvent{
			Stage:          "page_done",
			WorkID:         work.ID,
			TotalUnits:     total,
			CompletedUnits: doneNow,
			UnitIndex:      idx,
			Filename:       u.Name,
			PageID:         pageID,
			Message:        fmt.Sprintf("已完成 (%d/%d): %s", doneNow, total, u.Name),
		})
	}

	cancelStream()
	aggregator.Wait()
	detectWg.Wait()

	if fatalErr != nil {
		return work, results, fatalErr
	}
	if ctx.Err() != nil {
		return work, results, ctx.Err()
	}
	if seamErr != nil {
		return work, results, seamErr
	}
	if failedCount > 0 {
		return work, results, fmt.Errorf("%d page(s) failed during stream translation (completed %d)", failedCount, len(results))
	}
	if len(results) == 0 {
		return work, nil, fmt.Errorf("source returned 0 downloadable pages")
	}
	return work, results, nil
}

// PreviewStoredPage renders a draft with the stored image and the same typesetter
// as a commit. It neither runs analysis nor advances the stored revision.
func (o *Orchestrator) PreviewStoredPage(ctx context.Context, pageID int64, updatedDOM dom.PageDOM, targetLang, baseRevision string) (store.PageRecord, error) {
	ctx = store.WithPageEdit(ctx, pageID, baseRevision)
	return o.renderEdit(ctx, pageID, updatedDOM, targetLang, true)
}

func (o *Orchestrator) renderEdit(ctx context.Context, pageID int64, updatedDOM dom.PageDOM, targetLang string, preview bool) (store.PageRecord, error) {
	cfg := o.Config()
	existing, err := o.store.GetPage(ctx, pageID)
	if err != nil {
		return store.PageRecord{}, err
	}
	if targetLang == "" {
		targetLang = cfg.TargetLang
	}
	if updatedDOM.NameBindings == nil && strings.EqualFold(targetLang, existing.DOM.TargetLang) {
		updatedDOM.NameBindings = existing.DOM.NameBindings
	}
	updatedDOM.NameBindings = dom.PrintedNames(updatedDOM.Nodes, updatedDOM.NameBindings)
	if existing.Summary.Status == "layout_detected" && len(updatedDOM.Nodes) > 0 {
		needsRestore := false
		anyRestored := false
		for _, n := range updatedDOM.Nodes {
			if n.KeepOriginal {
				continue
			}
			needsRestore = true
			if strings.TrimSpace(n.Patches.CleanZ0PNGB64) != "" {
				anyRestored = true
				break
			}
		}
		if needsRestore && !anyRestored {
			if preview {
				return store.PageRecord{}, apperr.New(409, "page_not_restored", "页面尚未完成底图修复，暂时无法预览")
			}
			profile := existing.Summary.FormatProfile
			if strings.TrimSpace(profile) == "" {
				profile = "auto"
			}
			anaResp, aErr := o.client.Analyze(ctx, existing.RawPNG, nil, profile, existing.DOM.SeamSlices, !cfg.LLMVision)
			if aErr != nil {
				return store.PageRecord{}, fmt.Errorf("restore unrestored page %s before rerender: %w", existing.Summary.Filename, aErr)
			}
			restoredDOM := anaResp.DOM
			if err := mergeTranslatedLayout(&restoredDOM, updatedDOM, targetLang); err != nil {
				return store.PageRecord{}, err
			}
			updatedDOM = restoredDOM
		}
	}
	renResp, err := o.client.Render(ctx, existing.RawPNG, updatedDOM, targetLang)
	if err != nil {
		return store.PageRecord{}, err
	}
	compBytes, err := base64.StdEncoding.DecodeString(renResp.CompositePNGB64)
	if err != nil {
		return store.PageRecord{}, err
	}
	return store.PageRecord{DOM: renResp.DOM, CompositePNG: compBytes}, nil
}

// RerenderStoredPage re-runs the typesetter & composite layer engine against
// the cached Z0/Z2/Shading patches in PageDOM, persisting updated edits and optional review approval.
func (o *Orchestrator) RerenderStoredPage(
	ctx context.Context,
	pageID int64,
	updatedDOM dom.PageDOM,
	targetLang string,
	markReviewed bool,
	baseRevision string,
) (store.PageRecord, error) {
	ctx = store.WithPageEdit(ctx, pageID, baseRevision)
	result, err := o.renderEdit(ctx, pageID, updatedDOM, targetLang, false)
	if err != nil {
		return store.PageRecord{}, err
	}
	if markReviewed {
		for i := range result.DOM.Nodes {
			result.DOM.Nodes[i].Uncertainty.NeedsReview = false
		}
		result.DOM.Metrics.NeedsReviewNodes = 0
	}
	if err := o.store.UpdatePageRender(ctx, pageID, result.DOM, result.CompositePNG, markReviewed); err != nil {
		return store.PageRecord{}, err
	}
	return o.store.GetPage(ctx, pageID)
}

// MarkPageReviewed marks an existing stored page as reviewed without invoking the Python renderer,
// clearing NeedsReview flags across all nodes while preserving the existing composite PNG verbatim.
func (o *Orchestrator) MarkPageReviewed(ctx context.Context, pageID int64, baseRevision string) (store.PageRecord, error) {
	ctx = store.WithPageEdit(ctx, pageID, baseRevision)
	if err := o.store.MarkPageReviewed(ctx, pageID); err != nil {
		return store.PageRecord{}, err
	}
	return o.store.GetPage(ctx, pageID)
}

func pageNeedsVisualRestoration(status string, pageDOM dom.PageDOM) bool {
	if status == "layout_detected" {
		return true
	}
	if len(pageDOM.Nodes) == 0 {
		return false
	}
	for _, n := range pageDOM.Nodes {
		if n.KeepOriginal {
			continue
		}
		if len(n.BBox) == 4 && n.BBox[2] > 0 && n.BBox[3] > 0 && strings.TrimSpace(n.Patches.CleanZ0PNGB64) == "" {
			return true
		}
	}
	return false
}

// RetranslateStoredPage runs fresh narrative compilation + rendering against cached Z0/Z2/Shading layers
// for an existing stored page without re-running visual analysis/restoration. If the page was left
// unrestored (e.g. an interrupted "layout_detected" page lacking clean_z0 patches), it runs full
// visual analysis & restoration first so rendering never falls back to solid-box inpainting.
func (o *Orchestrator) RetranslateStoredPage(
	ctx context.Context,
	pageID int64,
	targetLang, baseRevision string,
) (store.PageRecord, error) {
	return o.translateStoredPage(ctx, pageID, targetLang, true, baseRevision)
}

// ResumeStoredPage continues stored analysis or rerenders a saved translation.
func (o *Orchestrator) ResumeStoredPage(ctx context.Context, pageID int64, targetLang string) (store.PageRecord, error) {
	return o.translateStoredPage(ctx, pageID, targetLang, false, "")
}

func (o *Orchestrator) translateStoredPage(ctx context.Context, pageID int64, targetLang string, fresh bool, baseRevision string) (store.PageRecord, error) {
	ctx = store.WithPageEdit(ctx, pageID, baseRevision)
	if !o.compiler.HasBackend() {
		return store.PageRecord{}, narrative.ErrNoTranslationBackend
	}
	rec, err := o.store.GetPage(ctx, pageID)
	if err != nil {
		return store.PageRecord{}, err
	}
	cfg := o.Config()
	lang := strings.TrimSpace(targetLang)
	if lang == "" {
		lang = cfg.TargetLang
	}
	if !fresh && (rec.DOM.TargetLang == "" || strings.EqualFold(rec.DOM.TargetLang, lang)) &&
		(rec.Summary.Status == renderPendingStatus || rec.HasCompletedTranslation()) &&
		!pageNeedsVisualRestoration(rec.Summary.Status, rec.DOM) {
		if rec.Summary.Status == renderPendingStatus || len(rec.CompositePNG) == 0 {
			return o.renderCompiledPage(ctx, rec, lang)
		}
		return o.RerenderStoredPage(ctx, pageID, rec.DOM, lang, rec.Summary.Status == "reviewed", rec.Revision)
	}
	if pageNeedsVisualRestoration(rec.Summary.Status, rec.DOM) {
		profile := rec.Summary.FormatProfile
		if strings.TrimSpace(profile) == "" {
			profile = "auto"
		}
		anaResp, aErr := o.client.Analyze(ctx, rec.RawPNG, nil, profile, rec.DOM.SeamSlices, !cfg.LLMVision)
		if aErr != nil {
			return store.PageRecord{}, fmt.Errorf("restore unrestored page %s before retranslate: %w", rec.Summary.Filename, aErr)
		}
		if err := carryRestoredPatches(&rec.DOM, anaResp.DOM); err != nil {
			return store.PageRecord{}, fmt.Errorf("restore %s: %w", rec.Summary.Filename, err)
		}
		cleanPreview, err := base64.StdEncoding.DecodeString(anaResp.CleanPreviewPNGB64)
		if err != nil {
			return store.PageRecord{}, fmt.Errorf("decode clean preview %s: %w", rec.Summary.Filename, err)
		}
		if uErr := o.store.UpdatePageDOMAndStatus(ctx, pageID, rec.DOM, cleanPreview, "translation_pending"); uErr != nil {
			return store.PageRecord{}, uErr
		}
	}
	adaptTargetTypography(&rec.DOM, lang)
	if fresh {
		rec.DOM.TranslationProgress = nil
	}
	restored := rec.DOM
	if err := o.compiler.CompilePageTranslations(ctx, o.store, rec.Summary.WorkID, rec.Summary.ChapterTitle, rec.Summary.PageIndex, lang, &rec.DOM, rec.RawPNG); err != nil {
		return store.PageRecord{}, err
	}
	unit := archive.VirtualUnit{Name: rec.Summary.Filename, PNGBytes: rec.RawPNG, SeamSlices: restored.SeamSlices}
	opts := TranslateBatchOptions{FormatProfile: rec.Summary.FormatProfile, TargetLang: lang}
	rec.DOM, err = o.finishRestoration(ctx, unit, nil, opts, "", !cfg.LLMVision, restored, rec.DOM)
	if err != nil {
		return store.PageRecord{}, err
	}
	if err := o.store.UpdatePageDOMAndStatus(ctx, pageID, rec.DOM, []byte{}, renderPendingStatus); err != nil {
		return store.PageRecord{}, err
	}
	return o.renderCompiledPage(ctx, rec, lang)
}

func (o *Orchestrator) renderCompiledPage(ctx context.Context, rec store.PageRecord, lang string) (store.PageRecord, error) {
	renResp, err := o.client.Render(ctx, rec.RawPNG, rec.DOM, lang)
	if err != nil {
		return store.PageRecord{}, err
	}
	renResp = o.applyRenderFeedbackCompression(ctx, rec.Summary.WorkID, rec.Summary.ChapterTitle, rec.Summary.PageIndex, lang, rec.RawPNG, renResp)
	compBytes, err := base64.StdEncoding.DecodeString(renResp.CompositePNGB64)
	if err != nil {
		return store.PageRecord{}, err
	}
	if err := o.store.UpdatePageRender(ctx, rec.Summary.ID, renResp.DOM, compBytes, false); err != nil {
		return store.PageRecord{}, err
	}
	return o.store.GetPage(ctx, rec.Summary.ID)
}

func allowSeamStitch(profile string) bool {
	p := strings.ToLower(strings.TrimSpace(profile))
	return p != "manga_rtl" && p != "comic_ltr"
}

func normalizeStreamInputPage(p archive.InputPage) archive.InputPage {
	if (p.Width <= 0 || p.Height <= 0) && len(p.PNGBytes) > 0 {
		if cfg, _, err := image.DecodeConfig(bytes.NewReader(p.PNGBytes)); err == nil {
			p.Width = cfg.Width
			p.Height = cfg.Height
		}
	}
	return p
}

func decodeRenderSlices(renResp RenderResponse, seamSlices []dom.SeamSlice, unitName string) ([]byte, []archive.OutputEntry, error) {
	compBytes, err := base64.StdEncoding.DecodeString(renResp.CompositePNGB64)
	if err != nil {
		return nil, nil, fmt.Errorf("decode composite PNG: %w", err)
	}
	if len(seamSlices) > 0 && len(renResp.SlicePNGsB64) == len(seamSlices) {
		sliceOutputs := make([]archive.OutputEntry, 0, len(seamSlices))
		for sIdx, sl := range seamSlices {
			sb, sErr := base64.StdEncoding.DecodeString(renResp.SlicePNGsB64[sIdx])
			if sErr != nil {
				return nil, nil, fmt.Errorf("decode slice PNG %s: %w", sl.Filename, sErr)
			}
			bounds, sErr := png.DecodeConfig(bytes.NewReader(sb))
			if sErr != nil || bounds.Width != renResp.DOM.Width || bounds.Height != sl.Height {
				return nil, nil, fmt.Errorf("render returned an invalid slice PNG for %s", sl.Filename)
			}
			sliceOutputs = append(sliceOutputs, archive.OutputEntry{
				Filename: archive.EnsurePNGExt(sl.Filename),
				Data:     sb,
			})
		}
		return compBytes, sliceOutputs, nil
	}
	sliceOutputs, err := archive.SliceCompositePNG(compBytes, seamSlices, unitName)
	if err != nil {
		return nil, nil, fmt.Errorf("slice composite %s: %w", unitName, err)
	}
	return compBytes, sliceOutputs, nil
}

func boxesOverlap(a, b []int) bool {
	if len(a) != 4 || len(b) != 4 || a[2] <= 0 || a[3] <= 0 || b[2] <= 0 || b[3] <= 0 {
		return false
	}
	return a[0] < b[0]+b[2] && a[0]+a[2] > b[0] && a[1] < b[1]+b[3] && a[1]+a[3] > b[1]
}

// collectExcludedNodeIDs returns sorted unique node IDs that must be excluded
// from visual Z0 restoration (both rejected regions and KeepOriginal nodes).
func collectExcludedNodeIDs(pageDOM dom.PageDOM) []string {
	seen := make(map[string]bool, len(pageDOM.RejectedRegions))
	var out []string
	for _, rej := range pageDOM.RejectedRegions {
		if rej.ID != "" && !seen[rej.ID] {
			seen[rej.ID] = true
			out = append(out, rej.ID)
		}
	}
	for _, n := range pageDOM.Nodes {
		if n.KeepOriginal && n.ID != "" && !seen[n.ID] {
			seen[n.ID] = true
			out = append(out, n.ID)
		}
	}
	sort.Strings(out)
	return out
}

// overlappingExcludedNodeIDs returns sorted excluded node IDs when a node already
// restored onto clean Z0 was subsequently rejected or marked KeepOriginal and
// spatially intersects a surviving active node's restoration ROI.
func overlappingExcludedNodeIDs(restored dom.PageDOM, translated dom.PageDOM) []string {
	if len(restored.Nodes) == 0 {
		return nil
	}
	type excludedBox struct {
		id   string
		bbox []int
	}
	excludedIDs := make(map[string]bool, len(translated.RejectedRegions))
	var excludedBoxes []excludedBox
	for _, r := range translated.RejectedRegions {
		if r.ID != "" && !excludedIDs[r.ID] {
			excludedIDs[r.ID] = true
			excludedBoxes = append(excludedBoxes, excludedBox{id: r.ID, bbox: r.BBox})
		}
	}
	for _, n := range translated.Nodes {
		if n.KeepOriginal && n.ID != "" && !excludedIDs[n.ID] {
			excludedIDs[n.ID] = true
			excludedBoxes = append(excludedBoxes, excludedBox{id: n.ID, bbox: n.BBox})
		}
	}
	if len(excludedIDs) == 0 {
		return nil
	}
	wasRestored := make(map[string]bool, len(restored.Nodes))
	var survivingBoxes [][]int
	for _, rn := range restored.Nodes {
		wasRestored[rn.ID] = true
		if !excludedIDs[rn.ID] {
			box := rn.BBox
			if len(rn.Patches.ROI) == 4 {
				box = rn.Patches.ROI
			}
			if len(box) == 4 && box[2] > 0 && box[3] > 0 {
				survivingBoxes = append(survivingBoxes, box)
			}
		}
	}
	if len(survivingBoxes) == 0 {
		return nil
	}
	hasOverlap := false
	for _, ex := range excludedBoxes {
		if !wasRestored[ex.id] || len(ex.bbox) != 4 {
			continue
		}
		for _, sb := range survivingBoxes {
			if boxesOverlap(ex.bbox, sb) {
				hasOverlap = true
				break
			}
		}
		if hasOverlap {
			break
		}
	}
	if !hasOverlap {
		return nil
	}
	return collectExcludedNodeIDs(translated)
}

func clearBudgetOverflow(n *dom.TextNode) {
	if !slices.Contains(n.Uncertainty.Reasons, "budget_overflow") {
		return
	}
	n.Uncertainty.Reasons = slices.DeleteFunc(slices.Clone(n.Uncertainty.Reasons), func(r string) bool { return r == "budget_overflow" })
	n.Uncertainty.NeedsReview = len(n.Uncertainty.Reasons) > 0
}

func (o *Orchestrator) applyRenderFeedbackCompression(
	ctx context.Context,
	workID int64,
	chapterTitle string,
	pageIndex int,
	targetLang string,
	rawPNG []byte,
	initial RenderResponse,
) RenderResponse {
	initial.DOM.Metrics.NeedsReviewNodes = 0
	for i := range initial.DOM.Nodes {
		n := &initial.DOM.Nodes[i]
		if n.KeepOriginal {
			continue
		}
		if len(n.Layout.Glyphs) > 0 && n.RenderedScaleRatio() >= dom.MinEditorialTypeScale && slices.Contains(n.Uncertainty.Reasons, "budget_overflow") {
			text := strings.Join(strings.Fields(n.TargetText), "")
			rendered := strings.Join(strings.Fields(strings.Join(n.Layout.Lines, "")), "")
			if text != "" && text == rendered {
				clearBudgetOverflow(n)
			}
		}
		if n.Uncertainty.NeedsReview {
			initial.DOM.Metrics.NeedsReviewNodes++
		}
	}
	if o.compiler == nil || !o.compiler.HasBackend() || len(initial.DOM.Nodes) == 0 {
		return initial
	}
	compressed, err := o.compiler.CompressShrunkNodes(ctx, o.store, workID, chapterTitle, pageIndex, targetLang, &initial.DOM)
	if err != nil || len(compressed) == 0 {
		return initial
	}

	trialDOM := initial.DOM
	trialDOM.Nodes = make([]dom.TextNode, len(initial.DOM.Nodes))
	copy(trialDOM.Nodes, initial.DOM.Nodes)

	oldFontSizes := make(map[string]float64)
	needsReview := 0
	for i := range trialDOM.Nodes {
		n := &trialDOM.Nodes[i]
		if n.KeepOriginal {
			continue
		}
		if res, ok := compressed[n.ID]; ok && (res.IsText == nil || *res.IsText) {
			newTxt := strings.TrimSpace(res.TargetText)
			oldTxt := strings.TrimSpace(n.TargetText)
			if newTxt != "" && utf8.RuneCountInString(newTxt) < utf8.RuneCountInString(oldTxt) {
				oldFontSizes[n.ID] = n.Layout.FontSize
				n.TargetText = newTxt
				n.TargetSegments = append([]string(nil), res.TargetSegments...)
				n.TargetRubyPairs = narrative.AlignTargetRubies(newTxt, res.Rubies)
				n.Patches.RenderedZ1PNGB64 = ""
				n.Patches.RenderFingerprint = ""
				if n.CharBudgetMax > 0 && utf8.RuneCountInString(newTxt) <= n.CharBudgetMax {
					clearBudgetOverflow(n)
				}
			}
		}
		if n.Uncertainty.NeedsReview {
			needsReview++
		}
	}
	if len(oldFontSizes) == 0 {
		return initial
	}
	trialDOM.Metrics.NeedsReviewNodes = needsReview

	for len(oldFontSizes) > 0 {
		rendered, err := o.client.Render(ctx, rawPNG, trialDOM, targetLang)
		if err != nil {
			return initial
		}
		improved := make(map[string]bool, len(oldFontSizes))
		for _, n := range rendered.DOM.Nodes {
			if previous, edited := oldFontSizes[n.ID]; edited && n.Layout.FontSize > previous {
				improved[n.ID] = true
			}
		}
		if len(improved) == len(oldFontSizes) {
			return rendered
		}
		// A page can mix useful and ineffective edits. Restore the full text
		// for the latter and remeasure, since sibling bubbles can share scale.
		for i, original := range initial.DOM.Nodes {
			if _, edited := oldFontSizes[original.ID]; edited && !improved[original.ID] {
				if original.Uncertainty.NeedsReview && !trialDOM.Nodes[i].Uncertainty.NeedsReview {
					trialDOM.Metrics.NeedsReviewNodes++
				}
				trialDOM.Nodes[i] = original
				delete(oldFontSizes, original.ID)
			}
		}
	}
	return initial
}

func (o *Orchestrator) finishRestoration(ctx context.Context, unit archive.VirtualUnit, refPNG []byte, opts TranslateBatchOptions, layoutToken string, recognizeText bool, restored, translated dom.PageDOM) (dom.PageDOM, error) {
	if excluded := overlappingExcludedNodeIDs(restored, translated); len(excluded) > 0 {
		resp, err := o.client.RestorePage(ctx, layoutToken, unit.PNGBytes, refPNG, opts.FormatProfile, unit.SeamSlices, recognizeText, excluded)
		if err != nil {
			return dom.PageDOM{}, fmt.Errorf("restore %s after excluding rejected regions: %w", unit.Name, err)
		}
		restored = resp.DOM
	}
	if err := mergeTranslatedLayout(&restored, translated, opts.TargetLang); err != nil {
		return dom.PageDOM{}, fmt.Errorf("reconcile restored layout %s: %w", unit.Name, err)
	}
	for _, n := range restored.Nodes {
		if n.KeepOriginal {
			continue
		}
		if strings.TrimSpace(n.TargetText) == "" || n.Patches.CleanZ0PNGB64 == "" {
			return dom.PageDOM{}, fmt.Errorf("page %s: node %q is missing its translation or clean plate", unit.Name, n.ID)
		}
	}
	restored.TargetLang = opts.TargetLang
	return restored, nil
}

func (o *Orchestrator) recordFailedCompilation(ctx context.Context, name string, pageID int64, layout dom.PageDOM, analysis AnalyzeResponse, compileErr, restoreErr error) error {
	err := fmt.Errorf("compile narrative %s: %w", name, compileErr)
	if restoreErr != nil || ctx.Err() != nil {
		return errors.Join(err, restoreErr)
	}
	if e := carryRestoredPatches(&layout, analysis.DOM); e != nil {
		return errors.Join(err, fmt.Errorf("reconcile analyzed layout %s: %w", name, e))
	}
	preview, e := base64.StdEncoding.DecodeString(analysis.CleanPreviewPNGB64)
	if e == nil {
		e = o.store.UpdatePageDOMAndStatus(ctx, pageID, layout, preview, "translation_pending")
	}
	if e != nil {
		return errors.Join(err, fmt.Errorf("save analysis %s: %w", name, e))
	}
	return err
}

// Preserve the layout inputs used to key narrative checkpoints while attaching completed pixel layers.
func carryRestoredPatches(layout *dom.PageDOM, restored dom.PageDOM) error {
	checked := restored
	if err := mergeTranslatedLayout(&checked, *layout, ""); err != nil {
		return err
	}
	byID := make(map[string]dom.TextNode, len(checked.Nodes))
	for _, n := range checked.Nodes {
		byID[n.ID] = n
	}
	for i := range layout.Nodes {
		n := &layout.Nodes[i]
		patch := byID[n.ID]
		n.Patches = patch.Patches
		n.SourceReviewLines = patch.SourceReviewLines
		n.SourceExclamationCount = patch.SourceExclamationCount
		n.ProtectedCaptionOrdinal = patch.ProtectedCaptionOrdinal
		n.Style = patch.Style
		n.Uncertainty = patch.Uncertainty
		n.RestorationPath = patch.RestorationPath
		n.FusionMode = patch.FusionMode
	}
	layout.Metrics = checked.Metrics
	return nil
}

func mergeTranslatedLayout(restored *dom.PageDOM, translated dom.PageDOM, targetLang string) error {
	if restored.Width != translated.Width || restored.Height != translated.Height {
		return fmt.Errorf("restored dimensions %dx%d differ from layout %dx%d", restored.Width, restored.Height, translated.Width, translated.Height)
	}
	adaptTargetTypography(restored, targetLang)
	restored.NameBindings = translated.NameBindings

	rejectedIDs := make(map[string]bool, len(translated.RejectedRegions))
	existingRejected := make(map[string]bool, len(restored.RejectedRegions))
	for _, r := range restored.RejectedRegions {
		existingRejected[r.ID] = true
		rejectedIDs[r.ID] = true
	}
	for _, r := range translated.RejectedRegions {
		rejectedIDs[r.ID] = true
		if !existingRejected[r.ID] {
			restored.RejectedRegions = append(restored.RejectedRegions, r)
			existingRejected[r.ID] = true
		}
	}

	transByID := make(map[string]dom.TextNode, len(translated.Nodes))
	for _, n := range translated.Nodes {
		transByID[n.ID] = n
	}

	mergedNodes := make([]dom.TextNode, 0, len(restored.Nodes))
	needsReview := 0
	for _, rn := range restored.Nodes {
		if rejectedIDs[rn.ID] {
			continue
		}
		if tn, ok := transByID[rn.ID]; ok {
			if !slices.Equal(rn.BBox, tn.BBox) ||
				!slices.EqualFunc(rn.SourceLines, tn.SourceLines, slices.Equal[[]int]) ||
				!slices.EqualFunc(rn.SourceQuadrilaterals, tn.SourceQuadrilaterals, func(a, b [][]float64) bool {
					return slices.EqualFunc(a, b, slices.Equal[[]float64])
				}) {
				return fmt.Errorf("restored geometry changed for node %q", rn.ID)
			}
			delete(transByID, rn.ID)
			rn.ReadingOrder = tn.ReadingOrder
			rn.TargetText = tn.TargetText
			rn.TargetSegments = tn.TargetSegments
			rn.TargetRubyPairs = tn.TargetRubyPairs
			rn.SourceText = tn.SourceText
			rn.CaptionOrdinal = tn.CaptionOrdinal
			rn.OCRText = tn.OCRText
			rn.RecognitionPending = tn.RecognitionPending
			rn.SpeakerClusterID = tn.SpeakerClusterID
			rn.SpeakerCue = tn.SpeakerCue
			rn.VisualContext = tn.VisualContext
			rn.VisualRole = tn.VisualRole
			rn.KeepOriginal = tn.KeepOriginal
			if tn.Uncertainty.NeedsReview {
				rn.Uncertainty.NeedsReview = true
			}
			if tn.Uncertainty.Score > rn.Uncertainty.Score {
				rn.Uncertainty.Score = tn.Uncertainty.Score
			}
			for _, reason := range tn.Uncertainty.Reasons {
				hasReason := false
				for _, existing := range rn.Uncertainty.Reasons {
					if existing == reason {
						hasReason = true
						break
					}
				}
				if !hasReason {
					rn.Uncertainty.Reasons = append(rn.Uncertainty.Reasons, reason)
				}
			}
		} else {
			return fmt.Errorf("unexpected restored node %q", rn.ID)
		}
		if rn.Uncertainty.NeedsReview {
			needsReview++
		}
		mergedNodes = append(mergedNodes, rn)
	}
	for _, n := range translated.Nodes {
		if _, missing := transByID[n.ID]; missing {
			if n.KeepOriginal {
				if n.Uncertainty.NeedsReview {
					needsReview++
				}
				mergedNodes = append(mergedNodes, n)
				continue
			}
			return fmt.Errorf("restoration omitted node %q", n.ID)
		}
	}

	sort.SliceStable(mergedNodes, func(i, j int) bool {
		return mergedNodes[i].ReadingOrder < mergedNodes[j].ReadingOrder
	})
	restored.Nodes = mergedNodes
	restored.RecognitionProgress = translated.RecognitionProgress
	restored.TranslationProgress = translated.TranslationProgress
	restored.Metrics.TotalNodes = len(mergedNodes)
	restored.Metrics.NeedsReviewNodes = needsReview
	return nil
}

func adaptTargetTypography(pageDOM *dom.PageDOM, targetLang string) {
	lang := strings.ToLower(targetLang)
	isLatinTarget := strings.HasPrefix(lang, "en") || strings.HasPrefix(lang, "es") || strings.HasPrefix(lang, "fr") || strings.HasPrefix(lang, "de")
	for i := range pageDOM.Nodes {
		n := &pageDOM.Nodes[i]
		if n.KeepOriginal {
			continue
		}
		if isLatinTarget {
			n.Style.Orientation = "horizontal"
			if n.Style.FontCategory == "gothic" {
				n.Style.FontCategory = "comic_sans"
			}
		}
		// Page reading order and paragraph extent do not determine writing
		// direction. Preserve the operator's observed row/column orientation
		// for CJK, including wide blocks made from many vertical columns.
	}
}

func resolveRefPNGsForUnits(inputPages []archive.InputPage, units []archive.VirtualUnit, refPages []archive.InputPage) [][]byte {
	out := make([][]byte, len(units))
	if len(refPages) == 0 {
		return out
	}
	if len(refPages) == len(inputPages) {
		cursor := 0
		for uIdx, unit := range units {
			span := len(unit.SeamSlices)
			if span <= 0 {
				span = 1
			}
			if cursor+span <= len(refPages) {
				if span == 1 {
					out[uIdx] = refPages[cursor].PNGBytes
				} else if stitched, _, err := archive.StitchPagesPNG(refPages[cursor : cursor+span]); err == nil {
					out[uIdx] = stitched
				}
			}
			cursor += span
		}
		return out
	}
	if len(refPages) == len(units) {
		for uIdx, unit := range units {
			if len(unit.SeamSlices) == 0 {
				out[uIdx] = refPages[uIdx].PNGBytes
			}
		}
	}
	return out
}
