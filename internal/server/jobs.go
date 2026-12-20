package server

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"time"

	"prism-t/internal/apperr"
	"prism-t/internal/engine"
)

// JobUnitState captures the live per-page pipeline status inside a translation job.
type JobUnitState struct {
	Index     int    `json:"index"`
	Filename  string `json:"filename"`
	PageID    int64  `json:"page_id,omitempty"`
	Stage     string `json:"stage"` // queued | downloading | analyzing | analyzed | translating | rendering | page_done | failed
	UpdatedAt string `json:"updated_at"`
	Error     string `json:"error,omitempty"`
	ErrorCode string `json:"error_code,omitempty"`
}

// JobLogEntry records a timestamped observability event for a translation job.
type JobLogEntry struct {
	At       string `json:"at"`
	Stage    string `json:"stage"`
	Filename string `json:"filename,omitempty"`
	Level    string `json:"level"` // info | ok | warn | err
	Message  string `json:"message"`
}

// JobSnapshot describes the live or completed state of an asynchronous translation batch job.
type JobSnapshot struct {
	ID              string         `json:"id"`
	Version         uint64         `json:"version"`
	Status          string         `json:"status"`
	CancelRequested bool           `json:"cancel_requested,omitempty"`
	SourceKind      string         `json:"source_kind,omitempty"`
	WorkTitle       string         `json:"work_title"`
	ChapterTitle    string         `json:"chapter_title"`
	WorkID          int64          `json:"work_id,omitempty"`
	TotalUnits      int            `json:"total_units"`
	DownloadedUnits int            `json:"downloaded_units,omitempty"`
	CompletedUnits  int            `json:"completed_units"`
	CurrentStage    string         `json:"current_stage"`
	CurrentFile     string         `json:"current_file,omitempty"`
	Message         string         `json:"message"`
	PageIDs         []int64        `json:"page_ids,omitempty"`
	Units           []JobUnitState `json:"units,omitempty"`
	Logs            []JobLogEntry  `json:"logs,omitempty"`
	AvgPageMS       int64          `json:"avg_page_ms,omitempty"`
	EtaMS           int64          `json:"eta_ms,omitempty"`
	Error           string         `json:"error,omitempty"`
	ErrorCode       string         `json:"error_code,omitempty"`
	StartedAt       string         `json:"started_at"`
	UpdatedAt       string         `json:"updated_at"`
	ElapsedMS       int64          `json:"elapsed_ms"`
}

type trackedJob struct {
	snap    JobSnapshot
	started time.Time
	cancel  context.CancelFunc
}

type jobManager struct {
	mu      sync.Mutex
	seq     uint64
	version uint64
	order   []string
	jobs    map[string]*trackedJob
	subs    map[uint64]chan struct{}
	subSeq  uint64
}

func newJobManager() *jobManager {
	return &jobManager{
		// Microseconds keep the counter within JSON integer precision across daemon restarts.
		version: uint64(time.Now().UnixMicro()),
		jobs:    make(map[string]*trackedJob),
		subs:    make(map[uint64]chan struct{}),
	}
}

func (m *jobManager) Subscribe() (<-chan struct{}, func()) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.subSeq++
	id := m.subSeq
	ch := make(chan struct{}, 1)
	m.subs[id] = ch
	ch <- struct{}{}
	unsub := func() {
		m.mu.Lock()
		defer m.mu.Unlock()
		if existing, ok := m.subs[id]; ok {
			delete(m.subs, id)
			close(existing)
		}
	}
	return ch, unsub
}

// Subscribers fetch a full snapshot after waking. A slow client needs only one pending notification.
func (m *jobManager) broadcastLocked() {
	for _, ch := range m.subs {
		select {
		case ch <- struct{}{}:
		default:
		}
	}
}

func appendJobLog(snap *JobSnapshot, now time.Time, stage, filename, level, msg string) {
	if msg == "" {
		return
	}
	entry := JobLogEntry{
		At:       now.Format("15:04:05"),
		Stage:    stage,
		Filename: filename,
		Level:    level,
		Message:  msg,
	}
	if n := len(snap.Logs); n > 0 {
		last := snap.Logs[n-1]
		if last.Stage == entry.Stage && last.Filename == entry.Filename && last.Message == entry.Message {
			return
		}
	}
	snap.Logs = append(snap.Logs, entry)
	const maxLogs = 80
	if len(snap.Logs) > maxLogs {
		snap.Logs = snap.Logs[len(snap.Logs)-maxLogs:]
	}
}

func upsertUnitLocked(snap *JobSnapshot, now time.Time, idx int, filename, stage string, pageID int64, failure *apperr.Error) {
	if idx < 0 {
		return
	}
	nowStr := now.Format(time.RFC3339)
	for i := range snap.Units {
		if snap.Units[i].Index == idx {
			if filename != "" {
				snap.Units[i].Filename = filename
			}
			if stage != "" {
				snap.Units[i].Stage = stage
			}
			if pageID > 0 {
				snap.Units[i].PageID = pageID
			}
			if failure != nil {
				snap.Units[i].Error, snap.Units[i].ErrorCode = failure.Message, failure.Code
			}
			snap.Units[i].UpdatedAt = nowStr
			return
		}
	}
	if filename == "" {
		filename = fmt.Sprintf("page_%03d", idx+1)
	}
	if stage == "" {
		stage = "queued"
	}
	unit := JobUnitState{
		Index:     idx,
		Filename:  filename,
		PageID:    pageID,
		Stage:     stage,
		UpdatedAt: nowStr,
	}
	if failure != nil {
		unit.Error, unit.ErrorCode = failure.Message, failure.Code
	}
	snap.Units = append(snap.Units, unit)
}

func updateThroughputLocked(tj *trackedJob, now time.Time) {
	elapsed := now.Sub(tj.started).Milliseconds()
	tj.snap.ElapsedMS = elapsed
	if tj.snap.CompletedUnits > 0 && elapsed > 0 {
		avg := elapsed / int64(tj.snap.CompletedUnits)
		tj.snap.AvgPageMS = avg
		rem := tj.snap.TotalUnits - tj.snap.CompletedUnits
		if rem > 0 {
			tj.snap.EtaMS = avg * int64(rem)
		} else {
			tj.snap.EtaMS = 0
		}
	}
}

func stagePriority(stage string) int {
	switch stage {
	case "rendering":
		return 5
	case "translating":
		return 4
	case "page_done":
		return 3
	case "analyzed":
		return 2
	case "analyzing":
		return 2
	case "downloading", "preparing":
		return 1
	default:
		return 0
	}
}

func (m *jobManager) HasActive() bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	for _, j := range m.jobs {
		if j.snap.Status == "running" {
			return true
		}
	}
	return false
}

func (m *jobManager) Start(workTitle, chapterTitle string, totalUnits int, cancel context.CancelFunc) JobSnapshot {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.seq++
	m.version++
	now := time.Now()
	id := fmt.Sprintf("job_%d_%d", now.UnixMilli(), m.seq)
	snap := JobSnapshot{
		ID:           id,
		Version:      m.version,
		Status:       "running",
		WorkTitle:    workTitle,
		ChapterTitle: chapterTitle,
		TotalUnits:   totalUnits,
		CurrentStage: "queued",
		Message:      fmt.Sprintf("任务已入队，共 %d 个输入单元", totalUnits),
		StartedAt:    now.Format(time.RFC3339),
		UpdatedAt:    now.Format(time.RFC3339),
	}
	appendJobLog(&snap, now, "queued", "", "info", snap.Message)
	m.jobs[id] = &trackedJob{snap: snap, started: now, cancel: cancel}
	m.order = append(m.order, id)
	m.pruneLocked()
	m.broadcastLocked()
	return cloneJobSnapshot(snap)
}

func (m *jobManager) SeedUnits(id string, filenames []string) {
	if len(filenames) == 0 {
		return
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	tj, ok := m.jobs[id]
	if !ok || tj.snap.Status != "running" {
		return
	}
	now := time.Now()
	nowStr := now.Format(time.RFC3339)
	units := make([]JobUnitState, len(filenames))
	for i, fn := range filenames {
		units[i] = JobUnitState{
			Index:     i,
			Filename:  fn,
			Stage:     "queued",
			UpdatedAt: nowStr,
		}
	}
	tj.snap.Units = units
	if len(filenames) > tj.snap.TotalUnits {
		tj.snap.TotalUnits = len(filenames)
	}
	m.version++
	tj.snap.Version = m.version
	tj.snap.UpdatedAt = nowStr
	m.broadcastLocked()
}

func (m *jobManager) Update(id string, ev engine.TranslateProgressEvent) {
	m.mu.Lock()
	defer m.mu.Unlock()
	tj, ok := m.jobs[id]
	if !ok || tj.snap.Status != "running" {
		return
	}
	now := time.Now()
	if ev.WorkID > 0 {
		tj.snap.WorkID = ev.WorkID
	}
	if ev.TotalUnits > 0 {
		tj.snap.TotalUnits = ev.TotalUnits
	}
	if ev.DownloadedUnits > tj.snap.DownloadedUnits {
		tj.snap.DownloadedUnits = ev.DownloadedUnits
	}
	if ev.CompletedUnits > tj.snap.CompletedUnits {
		tj.snap.CompletedUnits = ev.CompletedUnits
	}
	if ev.Filename != "" || ev.Stage == "page_done" || ev.Stage == "analyzing" || ev.Stage == "analyzed" || ev.Stage == "translating" || ev.Stage == "rendering" {
		upsertUnitLocked(&tj.snap, now, ev.UnitIndex, ev.Filename, ev.Stage, ev.PageID, nil)
	}

	// Avoid letting a background parallel worker overwrite a higher-priority foreground causal stage
	// with a misleading older/background status unless no foreground unit is currently active.
	hasForegroundActive := false
	for _, u := range tj.snap.Units {
		if u.Stage == "translating" || u.Stage == "rendering" {
			hasForegroundActive = true
			break
		}
	}
	if ev.Stage != "" {
		if !hasForegroundActive || stagePriority(ev.Stage) >= stagePriority(tj.snap.CurrentStage) || ev.Stage == "page_done" {
			tj.snap.CurrentStage = ev.Stage
			if ev.Filename != "" {
				tj.snap.CurrentFile = ev.Filename
			}
			if ev.Message != "" {
				tj.snap.Message = ev.Message
			}
		}
	} else if ev.Message != "" {
		tj.snap.Message = ev.Message
	}

	if ev.PageID > 0 {
		seen := false
		for _, pid := range tj.snap.PageIDs {
			if pid == ev.PageID {
				seen = true
				break
			}
		}
		if !seen {
			tj.snap.PageIDs = append(tj.snap.PageIDs, ev.PageID)
		}
	}

	logLevel := "info"
	if ev.Stage == "page_done" {
		logLevel = "ok"
	}
	appendJobLog(&tj.snap, now, ev.Stage, ev.Filename, logLevel, ev.Message)
	m.version++
	tj.snap.Version = m.version
	tj.snap.UpdatedAt = now.Format(time.RFC3339)
	updateThroughputLocked(tj, now)
	m.broadcastLocked()
}

func (m *jobManager) RecordUnitError(id string, index int, filename string, pageErr error) {
	if pageErr == nil {
		return
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	tj, ok := m.jobs[id]
	if !ok || tj.snap.Status != "running" {
		return
	}
	now := time.Now()
	failure := apperr.From(pageErr, 500)
	upsertUnitLocked(&tj.snap, now, index, filename, "failed", 0, failure)
	appendJobLog(&tj.snap, now, "failed", filename, "err", fmt.Sprintf("页面失败 (%s): %s", filename, failure.Message))
	m.version++
	tj.snap.Version = m.version
	tj.snap.UpdatedAt = now.Format(time.RFC3339)
	updateThroughputLocked(tj, now)
	m.broadcastLocked()
}

func (m *jobManager) SetSourceKind(id, kind string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if tj, ok := m.jobs[id]; ok && tj.snap.Status == "running" {
		tj.snap.SourceKind = kind
		m.version++
		tj.snap.Version = m.version
		m.broadcastLocked()
	}
}

func (m *jobManager) MarkDownloaded(id string, downloaded, total int, filename string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	tj, ok := m.jobs[id]
	if !ok || tj.snap.Status != "running" {
		return
	}
	now := time.Now()
	if total > tj.snap.TotalUnits {
		tj.snap.TotalUnits = total
	}
	if downloaded > tj.snap.DownloadedUnits {
		tj.snap.DownloadedUnits = downloaded
	}
	if tj.snap.CurrentStage == "queued" || tj.snap.CurrentStage == "downloading" {
		tj.snap.CurrentStage = "downloading"
		tj.snap.CurrentFile = filename
		tj.snap.Message = fmt.Sprintf("已下载 %d/%d · 已处理 %d/%d", tj.snap.DownloadedUnits, tj.snap.TotalUnits, tj.snap.CompletedUnits, tj.snap.TotalUnits)
	}
	m.version++
	tj.snap.Version = m.version
	tj.snap.UpdatedAt = now.Format(time.RFC3339)
	updateThroughputLocked(tj, now)
	m.broadcastLocked()
}

func (m *jobManager) Finish(id string, workID int64, pageIDs []int64, runErr error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	tj, ok := m.jobs[id]
	if !ok || tj.snap.Status != "running" {
		return
	}
	now := time.Now()
	tj.cancel = nil
	if workID > 0 {
		tj.snap.WorkID = workID
	}
	if len(pageIDs) > 0 {
		tj.snap.PageIDs = append([]int64(nil), pageIDs...)
		tj.snap.CompletedUnits = len(pageIDs)
	}
	switch {
	case runErr == nil:
		tj.snap.Status = "completed"
		tj.snap.CurrentStage = "done"
		tj.snap.Error = ""
		tj.snap.ErrorCode = ""
		tj.snap.EtaMS = 0
		tj.snap.Message = fmt.Sprintf("全部 %d 页处理完成", len(tj.snap.PageIDs))
		for i := range tj.snap.Units {
			if tj.snap.Units[i].Stage != "failed" {
				tj.snap.Units[i].Stage = "page_done"
			}
		}
		appendJobLog(&tj.snap, now, "done", "", "ok", tj.snap.Message)
	case errors.Is(runErr, context.Canceled):
		tj.snap.Status = "canceled"
		tj.snap.CurrentStage = "canceled"
		tj.snap.Error = "operation canceled"
		tj.snap.ErrorCode = "canceled"
		tj.snap.EtaMS = 0
		tj.snap.Message = "任务已中止"
		appendJobLog(&tj.snap, now, "canceled", "", "warn", tj.snap.Message)
	default:
		tj.snap.Status = "failed"
		tj.snap.CurrentStage = "failed"
		failure := apperr.From(runErr, 500)
		tj.snap.Error = failure.Message
		tj.snap.ErrorCode = failure.Code
		tj.snap.EtaMS = 0
		tj.snap.Message = failure.Message
		appendJobLog(&tj.snap, now, "failed", tj.snap.CurrentFile, "err", failure.Message)
	}
	m.version++
	tj.snap.Version = m.version
	tj.snap.UpdatedAt = now.Format(time.RFC3339)
	tj.snap.ElapsedMS = now.Sub(tj.started).Milliseconds()
	m.pruneLocked()
	m.broadcastLocked()
}

func (m *jobManager) Cancel(id string) (JobSnapshot, bool) {
	m.mu.Lock()
	var cancel context.CancelFunc
	defer func() {
		m.mu.Unlock()
		if cancel != nil {
			cancel()
		}
	}()
	tj, ok := m.jobs[id]
	if !ok {
		return JobSnapshot{}, false
	}
	if tj.snap.Status == "running" && tj.cancel != nil && !tj.snap.CancelRequested {
		now := time.Now()
		tj.snap.CancelRequested = true
		tj.snap.Message = "正在中止任务..."
		tj.snap.UpdatedAt = now.Format(time.RFC3339)
		appendJobLog(&tj.snap, now, "canceling", "", "warn", "用户请求中止任务")
		m.version++
		tj.snap.Version = m.version
		cancel = tj.cancel
		m.broadcastLocked()
	}
	return cloneJobSnapshot(tj.snap), true
}

func (m *jobManager) Get(id string) (JobSnapshot, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	tj, ok := m.jobs[id]
	if !ok {
		return JobSnapshot{}, false
	}
	snap := cloneJobSnapshot(tj.snap)
	if snap.Status == "running" {
		snap.ElapsedMS = time.Since(tj.started).Milliseconds()
	}
	return snap, true
}

type jobFeed struct {
	Version uint64        `json:"version"`
	Jobs    []JobSnapshot `json:"jobs"`
	Active  *JobSnapshot  `json:"active"`
}

// Polling and SSE share one consistent snapshot. Include running jobs even when
// newer completed jobs fill the history window.
func (m *jobManager) snapshot() jobFeed {
	m.mu.Lock()
	defer m.mu.Unlock()
	const recent = 20
	feed := jobFeed{Version: m.version, Jobs: make([]JobSnapshot, 0, min(recent, len(m.order)))}
	for i := len(m.order) - 1; i >= 0; i-- {
		tj := m.jobs[m.order[i]]
		if len(feed.Jobs) >= recent && tj.snap.Status != "running" {
			continue
		}
		snap := cloneJobSnapshot(tj.snap)
		if snap.Status == "running" {
			snap.ElapsedMS = time.Since(tj.started).Milliseconds()
			if feed.Active == nil {
				feed.Active = &snap
			}
		}
		feed.Jobs = append(feed.Jobs, snap)
	}
	return feed
}

func (m *jobManager) pruneLocked() {
	const maxHistory = 50
	// Keep every running job and the most recent terminal jobs.
	excess := len(m.order) - maxHistory
	if excess <= 0 {
		return
	}
	kept := m.order[:0]
	for _, id := range m.order {
		if excess > 0 && m.jobs[id].snap.Status != "running" {
			delete(m.jobs, id)
			excess--
		} else {
			kept = append(kept, id)
		}
	}
	m.order = kept
}

func cloneJobSnapshot(in JobSnapshot) JobSnapshot {
	out := in
	if in.PageIDs != nil {
		out.PageIDs = append([]int64(nil), in.PageIDs...)
	}
	if in.Units != nil {
		out.Units = append([]JobUnitState(nil), in.Units...)
	}
	if in.Logs != nil {
		out.Logs = append([]JobLogEntry(nil), in.Logs...)
	}
	return out
}
