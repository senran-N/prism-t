import { useEffect, useState } from "react";
import type { TranslationJob, WorkItem } from "../types";
import {
  IconActivity,
  IconCheck,
  IconClose,
  IconDownload,
  IconEdit,
  IconGlobe,
  IconMangaSparkle,
  IconMoreHorizontal,
  IconPlus,
  IconSearch,
  IconTrash,
} from "./Icons";
import { stageShortLabel } from "./JobMonitorDrawer";

interface BookshelfViewProps {
  works: WorkItem[];
  jobs: TranslationJob[];
  pageVersions: Record<number, number>;
  onOpenWork: (workId: number) => void;
  onRenameWork: (workId: number, title: string) => Promise<void>;
  onDeleteWork: (workId: number) => Promise<void>;
  onOpenImport: (tab?: "local" | "online") => void;
  onOpenJobMonitor: () => void;
}

type FormatFilter = "all" | "manga_rtl" | "webtoon_vertical" | "comic_ltr";

function profileShortLabel(p: string): string {
  switch (p) {
    case "manga_rtl":
      return "日漫";
    case "comic_ltr":
      return "美漫";
    case "webtoon_vertical":
      return "条漫";
    default:
      return "自动";
  }
}

function profileStampLabel(p: string): string {
  switch (p) {
    case "manga_rtl":
      return "日漫 RTL";
    case "comic_ltr":
      return "美漫 LTR";
    case "webtoon_vertical":
      return "条漫 WEB";
    default:
      return "AUTO";
  }
}

export default function BookshelfView({
  works,
  jobs,
  pageVersions,
  onOpenWork,
  onRenameWork,
  onDeleteWork,
  onOpenImport,
  onOpenJobMonitor,
}: BookshelfViewProps) {
  const [query, setQuery] = useState("");
  const [formatFilter, setFormatFilter] = useState<FormatFilter>("all");
  const [menuWorkId, setMenuWorkId] = useState<number | null>(null);
  const [confirmDeleteId, setConfirmDeleteId] = useState<number | null>(null);
  const [editingId, setEditingId] = useState<number | null>(null);
  const [editingTitle, setEditingTitle] = useState("");
  const [busyId, setBusyId] = useState<number | null>(null);

  useEffect(() => {
    if (menuWorkId === null) return;
    const onDocClick = () => setMenuWorkId(null);
    window.addEventListener("click", onDocClick);
    return () => window.removeEventListener("click", onDocClick);
  }, [menuWorkId]);

  const totalPagesAll = works.reduce((total, w) => total + (w.page_count || 0), 0);
  const totalReviewAll = works.reduce((total, w) => total + (w.review_count || 0), 0);

  const countByFormat = {
    all: works.length,
    manga_rtl: works.filter((w) => w.format_profile === "manga_rtl").length,
    webtoon_vertical: works.filter((w) => w.format_profile === "webtoon_vertical").length,
    comic_ltr: works.filter((w) => w.format_profile === "comic_ltr").length,
  };

  const filtered = works.filter((w) => {
    if (formatFilter !== "all" && w.format_profile !== formatFilter) return false;
    const q = query.trim().toLowerCase();
    if (!q) return true;
    return (
      w.title.toLowerCase().includes(q) ||
      w.format_profile.toLowerCase().includes(q) ||
      profileShortLabel(w.format_profile).includes(q)
    );
  });

  const runningByWork = new Map<number, TranslationJob>();
  for (const j of jobs) {
    if (j.status === "running" && j.work_id > 0 && !runningByWork.has(j.work_id)) {
      runningByWork.set(j.work_id, j);
    }
  }

  // Also show an in-flight placeholder card if a running job hasn't registered a work_id yet
  const pendingJobsWithoutWork = jobs.filter((j) => j.status === "running" && !j.work_id);
  const singleWork = filtered.length === 1 && pendingJobsWithoutWork.length === 0;
  const hasFiltersActive = query.trim() !== "" || formatFilter !== "all";

  return (
    <main className="bookshelf-page">
      <section className="bookshelf-hero">
        <div className="bookshelf-header">
          <div className="bookshelf-title-block">
            <span className="shelf-kicker">
              <IconMangaSparkle size={14} /> SAKUGA MANGA GALLERY · 単行本棚
            </span>
            <div className="bookshelf-title-row">
              <h1>作品书架</h1>
              <div className="shelf-stats-row mono">
                <span className="shelf-stat-chip">{works.length} 部作品</span>
                <span className="shelf-stat-chip">{totalPagesAll} 页原稿</span>
                {totalReviewAll > 0 && (
                  <span className="shelf-stat-chip is-warn">{totalReviewAll} 页待审</span>
                )}
              </div>
            </div>
          </div>

          {(works.length > 0 || pendingJobsWithoutWork.length > 0) && (
            <div className="bookshelf-actions">
              <div className="search-input-wrap">
                <IconSearch size={14} />
                <input
                  type="text"
                  className="bookshelf-search"
                  aria-label="筛选书名或版式"
                  placeholder="搜索书名或版式..."
                  value={query}
                  onChange={(e) => setQuery(e.target.value)}
                />
              </div>
              <button type="button" className="btn primary" onClick={() => onOpenImport("local")}>
                <IconPlus size={14} /> 导入漫画
              </button>
            </div>
          )}
        </div>

        {works.length > 0 && (
          <div className="shelf-filter-bar">
            <div className="shelf-format-pills" role="group" aria-label="版式筛选">
              {(
                [
                  { id: "all", label: "全部" },
                  { id: "manga_rtl", label: "日漫" },
                  { id: "webtoon_vertical", label: "条漫" },
                  { id: "comic_ltr", label: "美漫" },
                ] as const
              ).map((item) => {
                const cnt = countByFormat[item.id];
                if (item.id !== "all" && cnt === 0) return null;
                return (
                  <button
                    key={item.id}
                    type="button"
                    aria-pressed={formatFilter === item.id}
                    className={`format-pill ${formatFilter === item.id ? "active" : ""}`}
                    onClick={() => setFormatFilter(item.id)}
                  >
                    <span>{item.label}</span>
                    <span className="mono pill-num">{cnt}</span>
                  </button>
                );
              })}
            </div>
            <span className="shelf-hint-note mono">支持直接拖入文件夹或 .cbz / .zip</span>
          </div>
        )}
      </section>

      {filtered.length === 0 && pendingJobsWithoutWork.length === 0 ? (
        <section className="bookshelf-empty">
          <span className="empty-speech-tag">
            <IconMangaSparkle size={14} /> {works.length === 0 ? "准备开画！" : "未找到匹配作品"}
          </span>
          <h2>{works.length === 0 ? "导入你的第一部漫画原稿" : "没有找到符合条件的作品"}</h2>
          <p>
            {works.length === 0
              ? "将漫画文件夹、单页图片或 CBZ/ZIP 直接拖入窗口，即可完成物理去字、上下文视觉译制与无损分层嵌字。"
              : "试试清空搜索关键词或切换到「全部」版式查看书架中的所有作品。"}
          </p>

          {works.length === 0 && (
            <div className="empty-steps-strip mono">
              <span className="empty-step-pill">
                <strong>01</strong> 拖入生肉 / 在线漫源
              </span>
              <span className="empty-step-pill">
                <strong>02</strong> 零损去字 & 视觉翻译
              </span>
              <span className="empty-step-pill">
                <strong>03</strong> 毫秒精修 & 分层 PSD
              </span>
            </div>
          )}

          <div className="btn-row">
            {works.length > 0 && hasFiltersActive ? (
              <button
                type="button"
                className="btn primary"
                onClick={() => {
                  setQuery("");
                  setFormatFilter("all");
                }}
              >
                清空筛选条件
              </button>
            ) : (
              <>
                <button type="button" className="btn primary" onClick={() => onOpenImport("local")}>
                  <IconPlus size={14} /> 导入本地漫画
                </button>
                <button type="button" className="btn cyan" onClick={() => onOpenImport("online")}>
                  <IconGlobe size={14} /> 在线漫源导入
                </button>
              </>
            )}
          </div>
        </section>
      ) : (
        <div className={`bookshelf-grid${singleWork ? " single-work" : ""}`}>
          {pendingJobsWithoutWork.map((j) => (
            <article key={j.id} className="book-card is-running-card">
              <div className="book-media">
                <div className="book-cover">
                  <div className="book-cover-placeholder mono">
                    <IconActivity size={22} />
                    <span>{stageShortLabel(j.current_stage)}</span>
                  </div>
                </div>
                <button type="button" className="book-live-ribbon" onClick={onOpenJobMonitor}>
                  <span className="book-live-ribbon-text mono">
                    <span>{stageShortLabel(j.current_stage)}</span>
                    <span>
                      {j.completed_units}/{j.total_units || "?"}
                    </span>
                  </span>
                </button>
              </div>
              <div className="book-body">
                <div className="book-title-row">
                  <h3 title={j.work_title}>{j.work_title}</h3>
                </div>
                <div className="book-meta mono">
                  <span>{j.chapter_title || "导入准备中"}</span>
                  <button type="button" className="link-btn" onClick={onOpenJobMonitor}>
                    查看任务 →
                  </button>
                </div>
              </div>
            </article>
          ))}

          {filtered.map((w) => {
            const totalPages = w.page_count || 0;
            const runningJob = runningByWork.get(w.id);
            const coverId = w.cover_page_id || 0;
            const coverVer =
              coverId > 0 ? `${pageVersions[coverId] || 0}_${encodeURIComponent(w.updated_at || "")}` : "";
            const coverUrl = coverId > 0 ? `/api/v1/pages/${coverId}/composite?v=${coverVer}` : "";
            const isConfirming = confirmDeleteId === w.id;
            const isEditing = editingId === w.id;
            const isBusy = busyId === w.id;
            const menuOpen = menuWorkId === w.id;

            const liveTotal = runningJob ? Math.max(1, runningJob.total_units || totalPages || 1) : 1;
            const livePct = runningJob
              ? Math.min(100, Math.round((runningJob.completed_units / liveTotal) * 100))
              : 0;

            return (
              <article key={w.id} className={`book-card ${runningJob ? "is-running-card" : ""}`}>
                <div className="book-media">
                  <span className="book-stamp-tl mono">{profileStampLabel(w.format_profile)}</span>
                  {w.review_count > 0 ? (
                    <span className="book-stamp-tr is-warn mono">{w.review_count} 待审</span>
                  ) : totalPages > 0 ? (
                    <span className="book-stamp-tr is-ok mono">
                      <IconCheck size={10} /> 已校
                    </span>
                  ) : null}

                  <button
                    type="button"
                    className="book-cover"
                    aria-label={`打开《${w.title}》`}
                    onClick={() => onOpenWork(w.id)}
                  >
                    {coverUrl ? (
                      <img src={coverUrl} alt={w.title} loading="lazy" />
                    ) : (
                      <span className="book-cover-placeholder mono">
                        <IconMangaSparkle size={22} />
                        <span>暂无封面</span>
                      </span>
                    )}
                  </button>

                  {runningJob ? (
                    <button
                      type="button"
                      className="book-live-ribbon"
                      onClick={onOpenJobMonitor}
                      title="点击展开实时任务观测"
                    >
                      <span className="book-live-ribbon-text mono">
                        <span>{stageShortLabel(runningJob.current_stage)}</span>
                        <span>
                          {runningJob.completed_units}/{runningJob.total_units || totalPages}
                        </span>
                      </span>
                      <span className="book-live-hairline">
                        <span style={{ width: `${livePct}%` }} />
                      </span>
                    </button>
                  ) : (
                    <span className="book-hover-cta" aria-hidden="true">
                      进入精修台 →
                    </span>
                  )}
                </div>

                <div className="book-body">
                  {isEditing ? (
                    <form
                      className="book-rename-row"
                      onSubmit={async (e) => {
                        e.preventDefault();
                        if (!editingTitle.trim()) return;
                        setBusyId(w.id);
                        try {
                          await onRenameWork(w.id, editingTitle.trim());
                          setEditingId(null);
                        } finally {
                          setBusyId(null);
                        }
                      }}
                    >
                      <input
                        type="text"
                        value={editingTitle}
                        autoFocus
                        onChange={(e) => setEditingTitle(e.target.value)}
                      />
                      <button type="submit" className="btn btn-sm primary" disabled={isBusy}>
                        保存
                      </button>
                      <button
                        type="button"
                        className="btn btn-sm"
                        onClick={() => setEditingId(null)}
                        title="取消"
                      >
                        <IconClose size={12} />
                      </button>
                    </form>
                  ) : isConfirming ? (
                    <div className="book-delete-confirm">
                      <span className="mono">确认永久删除《{w.title}》？</span>
                      <div className="btn-row">
                        <button
                          type="button"
                          className="btn btn-sm primary"
                          disabled={isBusy}
                          onClick={async () => {
                            setBusyId(w.id);
                            try {
                              await onDeleteWork(w.id);
                              setConfirmDeleteId(null);
                            } finally {
                              setBusyId(null);
                            }
                          }}
                        >
                          {isBusy ? "删除中..." : "确认删除"}
                        </button>
                        <button
                          type="button"
                          className="btn btn-sm"
                          onClick={() => setConfirmDeleteId(null)}
                        >
                          取消
                        </button>
                      </div>
                    </div>
                  ) : (
                    <>
                      <div className="book-title-row">
                        <h3 title={w.title}>
                          <button type="button" className="book-open" onClick={() => onOpenWork(w.id)}>
                            {w.title}
                          </button>
                        </h3>
                        <div className="card-menu-anchor">
                          <button
                            type="button"
                            className="icon-mini-btn"
                            title="更多操作"
                            aria-label="更多操作"
                            onClick={(e) => {
                              e.stopPropagation();
                              setMenuWorkId(menuOpen ? null : w.id);
                            }}
                          >
                            <IconMoreHorizontal size={14} />
                          </button>
                          {menuOpen && (
                            <div className="dropdown-menu" onClick={(e) => e.stopPropagation()}>
                              <button
                                type="button"
                                className="dropdown-item"
                                onClick={() => {
                                  setMenuWorkId(null);
                                  setEditingId(w.id);
                                  setEditingTitle(w.title);
                                }}
                              >
                                <IconEdit size={13} /> 重命名
                              </button>
                              {totalPages > 0 && (
                                <a
                                  className="dropdown-item"
                                  href={`/api/v1/works/${w.id}/export/cbz`}
                                  download
                                  onClick={() => setMenuWorkId(null)}
                                >
                                  <IconDownload size={13} /> 导出整本 CBZ
                                </a>
                              )}
                              <button
                                type="button"
                                className="dropdown-item danger"
                                onClick={() => {
                                  setMenuWorkId(null);
                                  setConfirmDeleteId(w.id);
                                }}
                              >
                                <IconTrash size={13} /> 删除作品
                              </button>
                            </div>
                          )}
                        </div>
                      </div>
                      <div className="book-meta mono">
                        <span>
                          {w.chapter_count ? `${w.chapter_count} 章 · ` : ""}
                          {totalPages} 页 · {profileShortLabel(w.format_profile)}
                        </span>
                        <span className="book-lang-pill">{w.target_lang}</span>
                      </div>
                      {singleWork && (
                        <div className="shelf-featured-actions">
                          <button
                            type="button"
                            className="btn primary"
                            onClick={() => onOpenWork(w.id)}
                          >
                            进入精修台 →
                          </button>
                          {totalPages > 0 && (
                            <a
                              className="btn"
                              href={`/api/v1/works/${w.id}/export/cbz`}
                              download
                            >
                              <IconDownload size={13} /> 导出 CBZ
                            </a>
                          )}
                        </div>
                      )}
                    </>
                  )}
                </div>
              </article>
            );
          })}
        </div>
      )}
    </main>
  );
}
