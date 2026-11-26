import { useEffect, useState } from "react";
import type { JobUnitState, TranslationJob } from "../types";
import type { StreamConnectionState } from "../hooks/useJobStream";
import { IconActivity, IconAlert, IconCheck, IconClose, IconCopy, IconDownload, IconMangaSparkle } from "./Icons";

interface JobMonitorDrawerProps {
  open: boolean;
  onClose: () => void;
  jobs: TranslationJob[];
  connectionState: StreamConnectionState;
  onCancelJob: (jobId: string) => void;
  onOpenWorkPage: (workId: number, pageId?: number) => void;
  onCopyText: (text: string) => void;
}

export function formatDurationCompact(ms: number): string {
  const s = Math.max(0, Math.round(ms / 1000));
  if (s < 60) return `${s}s`;
  const m = Math.floor(s / 60);
  const rem = s % 60;
  if (m < 60) return `${m}m${String(rem).padStart(2, "0")}s`;
  return `${Math.floor(m / 60)}h${String(m % 60).padStart(2, "0")}m`;
}

export function stageShortLabel(stage: string): string {
  switch (stage) {
    case "queued":
      return "排队";
    case "downloading":
      return "下载";
    case "preparing":
      return "切分";
    case "analyzing":
      return "去字";
    case "analyzed":
      return "底图";
    case "translating":
      return "翻译";
    case "rendering":
      return "嵌字";
    case "page_done":
    case "done":
      return "完成";
    case "failed":
      return "失败";
    case "canceled":
      return "中止";
    default:
      return stage || "运行";
  }
}

function unitTone(stage: string): string {
  switch (stage) {
    case "page_done":
    case "done":
      return "is-done";
    case "failed":
      return "is-err";
    case "translating":
    case "rendering":
      return "is-hot";
    case "analyzing":
    case "analyzed":
    case "downloading":
      return "is-active";
    default:
      return "is-queued";
  }
}

function statusBadgeLabel(status: TranslationJob["status"]): string {
  switch (status) {
    case "running":
      return "运行中";
    case "completed":
      return "已完成";
    case "failed":
      return "失败";
    case "canceled":
      return "已中止";
  }
}

export default function JobMonitorDrawer({
  open,
  onClose,
  jobs,
  connectionState,
  onCancelJob,
  onOpenWorkPage,
  onCopyText,
}: JobMonitorDrawerProps) {
  const [selectedJobId, setSelectedJobId] = useState<string>("");
  const [inspectedError, setInspectedError] = useState<JobUnitState | null>(null);
  const [, setClockTick] = useState<number>(0);

  // Auto-select running job or newest job when opening or when selected disappears
  useEffect(() => {
    if (!open) return;
    if (jobs.length === 0) {
      setSelectedJobId("");
      return;
    }
    if (!selectedJobId || !jobs.some((j) => j.id === selectedJobId)) {
      const running = jobs.find((j) => j.status === "running");
      setSelectedJobId((running || jobs[0]).id);
    }
  }, [open, jobs, selectedJobId]);

  const selected = jobs.find((j) => j.id === selectedJobId) || jobs[0] || null;
  const isRunning = selected?.status === "running";

  // Smooth local 1s elapsed timer while inspecting a running job (zero network cost)
  useEffect(() => {
    if (!open || !isRunning) return;
    const t = window.setInterval(() => setClockTick((v) => v + 1), 1000);
    return () => window.clearInterval(t);
  }, [open, isRunning]);

  useEffect(() => {
    setInspectedError(null);
  }, [selectedJobId]);

  if (!open) return null;

  const liveElapsedMS = (() => {
    if (!selected) return 0;
    if (selected.status !== "running") return selected.elapsed_ms;
    const startedMs = Date.parse(selected.started_at);
    if (Number.isFinite(startedMs) && startedMs > 0) {
      return Math.max(selected.elapsed_ms, Date.now() - startedMs);
    }
    return selected.elapsed_ms;
  })();

  const totalUnits = selected?.total_units || selected?.units?.length || 0;
  const doneCount = selected?.completed_units || 0;
  const donePct = selected && totalUnits > 0
    ? Math.min(100, Math.round(((selected.status === "completed" ? totalUnits : doneCount) / totalUnits) * 100))
    : 0;
  const dlCount = selected?.downloaded_units || 0;
  const dlPct = totalUnits > 0 ? Math.min(100, Math.round((dlCount / totalUnits) * 100)) : 0;

  const sortedUnits = selected?.units ? [...selected.units].sort((a, b) => a.index - b.index) : [];
  const logsReversed = selected?.logs ? [...selected.logs].reverse() : [];

  return (
    <div className="drawer-backdrop" onClick={onClose}>
      <aside
        className="job-drawer"
        role="dialog"
        aria-modal="true"
        aria-label="实时任务观测面板"
        onClick={(e) => e.stopPropagation()}
      >
        <div className="job-drawer-head">
          <div className="inline-icon-text">
            <IconActivity size={15} />
            <strong>任务观测台</strong>
            <span className={`sse-pill mono ${connectionState}`}>
              <span className="sse-dot" />
              {connectionState === "live"
                ? "SSE 实时"
                : connectionState === "reconnecting"
                  ? "重连中"
                  : "连接中"}
            </span>
          </div>
          <button type="button" className="btn btn-sm" onClick={onClose}>
            <IconClose size={13} /> 关闭
          </button>
        </div>

        {jobs.length > 1 && (
          <div className="job-history-strip">
            {jobs.slice(0, 8).map((j) => (
              <button
                key={j.id}
                type="button"
                className={`job-tab-chip ${j.id === selected?.id ? "active" : ""}`}
                onClick={() => setSelectedJobId(j.id)}
                title={`${j.work_title} · ${j.chapter_title}`}
              >
                <span className={`job-status-dot ${j.status}`} />
                <span className="job-tab-name">{j.work_title}</span>
                <span className="mono job-tab-ratio">
                  {j.completed_units}/{j.total_units || "?"}
                </span>
              </button>
            ))}
          </div>
        )}

        <div className="job-drawer-body">
          {!selected ? (
            <div className="job-drawer-empty">
              <span className="empty-speech-tag">
                <IconMangaSparkle size={14} /> 管线待命中
              </span>
              <div className="job-drawer-empty-title">暂无后台任务</div>
              <p>导入本地漫画或在线漫源后，每页的去字、翻译、嵌字进度与日志将在此实时推送。</p>
            </div>
          ) : (
            <>
              {/* Hero Summary Card */}
              <section className={`job-hero-card status-${selected.status}`}>
                <div className="job-hero-top">
                  <div className="job-hero-title-wrap">
                    <div className="job-hero-title">{selected.work_title}</div>
                    <div className="job-hero-sub mono">
                      {selected.chapter_title || "默认章节"}
                      {selected.source_kind ? ` · ${selected.source_kind}` : ""}
                    </div>
                  </div>
                  <span className={`job-state-tag mono status-${selected.status}`}>
                    {statusBadgeLabel(selected.status)}
                  </span>
                </div>

                <div className="job-hero-msg">{selected.message || stageShortLabel(selected.current_stage)}</div>

                <div className="job-bars">
                  {dlCount > 0 && (
                    <div className="job-bar-row">
                      <span className="mono job-bar-lbl">
                        <IconDownload size={11} /> 下载 {dlCount}/{totalUnits || "?"}
                      </span>
                      <div className="progress-track" role="progressbar" aria-label="下载进度" aria-valuenow={totalUnits ? dlPct : undefined}>
                        <div className="progress-fill cyan" style={{ width: `${dlPct}%` }} />
                      </div>
                      <span className="mono job-bar-pct">{totalUnits ? `${dlPct}%` : "—"}</span>
                    </div>
                  )}
                  <div className="job-bar-row">
                    <span className="mono job-bar-lbl">
                      译制 {selected.status === "completed" && totalUnits ? totalUnits : doneCount}/{totalUnits || "?"}
                    </span>
                    <div className="progress-track" role="progressbar" aria-label="译制进度" aria-valuenow={totalUnits ? donePct : undefined}>
                      <div
                        className={`progress-fill ${selected.status === "failed" ? "crimson" : ""}`}
                        style={{ width: `${donePct}%` }}
                      />
                    </div>
                    <span className="mono job-bar-pct">{totalUnits ? `${donePct}%` : "—"}</span>
                  </div>
                </div>

                <div className="job-kpi-grid mono">
                  <div className="job-kpi">
                    <span>已耗时</span>
                    <strong>{formatDurationCompact(liveElapsedMS)}</strong>
                  </div>
                  <div className="job-kpi">
                    <span>单页均速</span>
                    <strong>
                      {selected.avg_page_ms && selected.avg_page_ms > 0
                        ? `${(selected.avg_page_ms / 1000).toFixed(1)}s`
                        : "—"}
                    </strong>
                  </div>
                  <div className="job-kpi">
                    <span>预计剩余</span>
                    <strong>
                      {isRunning && selected.eta_ms && selected.eta_ms > 0
                        ? formatDurationCompact(selected.eta_ms)
                        : isRunning
                          ? "计算中"
                          : "—"}
                    </strong>
                  </div>
                </div>

                <div className="job-hero-actions">
                  {selected.work_id > 0 && (
                    <button
                      type="button"
                      className="btn btn-sm cyan"
                      onClick={() => {
                        onOpenWorkPage(selected.work_id, selected.page_ids?.[0]);
                        onClose();
                      }}
                    >
                      打开作品阅读 →
                    </button>
                  )}
                  {isRunning && (
                    <button
                      type="button"
                      className="btn btn-sm danger-btn"
                      onClick={() => onCancelJob(selected.id)}
                    >
                      中止任务
                    </button>
                  )}
                  {selected.error && (
                    <button
                      type="button"
                      className="btn btn-sm"
                      onClick={() => onCopyText(selected.error)}
                    >
                      <IconCopy size={12} /> 复制报错
                    </button>
                  )}
                </div>

                {selected.error && (
                  <div className="job-error-detail mono">
                    <IconAlert size={13} />
                    <span>{selected.error}</span>
                  </div>
                )}
              </section>

              {/* Per-Page Pipeline Matrix */}
              {sortedUnits.length > 0 && (
                <section className="job-section">
                  <div className="job-section-head">
                    <span>逐页管线状态</span>
                    <span className="mono">{sortedUnits.length} 页 · 点击已完成页直达精修</span>
                  </div>
                  <div className="unit-matrix">
                    {sortedUnits.map((u) => {
                      const clickable = Boolean((u.page_id && u.page_id > 0 && selected.work_id > 0) || u.error);
                      return (
                        <button
                          key={`${u.index}-${u.filename}`}
                          type="button"
                          disabled={!clickable}
                          className={`unit-cell mono ${unitTone(u.stage)} ${clickable ? "clickable" : ""}`}
                          title={`${u.filename} · ${stageShortLabel(u.stage)}${u.error ? ` (${u.error})` : ""}`}
                          onClick={() => {
                            if (u.error) {
                              setInspectedError(u);
                            } else if (u.page_id && u.page_id > 0 && selected.work_id > 0) {
                              onOpenWorkPage(selected.work_id, u.page_id);
                              onClose();
                            }
                          }}
                        >
                          <span className="unit-idx">#{String(u.index + 1).padStart(2, "0")}</span>
                          <span className="unit-stage">
                            {u.stage === "page_done" ? <IconCheck size={10} /> : stageShortLabel(u.stage)}
                          </span>
                        </button>
                      );
                    })}
                  </div>
                  {inspectedError && (
                    <div className="job-error-detail mono" style={{ marginTop: 8 }}>
                      <IconAlert size={13} />
                      <span>
                        #{inspectedError.index + 1} {inspectedError.filename}: {inspectedError.error}
                      </span>
                    </div>
                  )}
                </section>
              )}

              {/* Live Event Log */}
              <section className="job-section">
                <div className="job-section-head">
                  <span>实时事件流</span>
                  <span className="mono">{logsReversed.length} 条</span>
                </div>
                <div className="job-log-list mono">
                  {logsReversed.length === 0 ? (
                    <div className="job-log-empty">等待引擎回报事件...</div>
                  ) : (
                    logsReversed.map((entry, idx) => (
                      <div key={`${entry.at}-${idx}`} className={`job-log-row level-${entry.level}`}>
                        <span className="log-time">{entry.at}</span>
                        <span className="log-stage">{stageShortLabel(entry.stage)}</span>
                        <span className="log-msg">{entry.message}</span>
                      </div>
                    ))
                  )}
                </div>
              </section>
            </>
          )}
        </div>
      </aside>
    </div>
  );
}
