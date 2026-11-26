import { useState } from "react";
import type { PageSummary, WorkItem } from "../types";
import { IconArrowLeft, IconCheck, IconClose, IconPlus } from "./Icons";

interface PageFilmstripProps {
  works: WorkItem[];
  selectedWorkId: number;
  onSelectWork: (id: number) => void;
  onBackToShelf: () => void;
  pages: PageSummary[];
  selectedPageId: number;
  onSelectPage: (id: number) => void;
  onDeletePage: (pageId: number) => Promise<void>;
  reviewOnly: boolean;
  onToggleReviewOnly: (val: boolean) => void;
  pageVersions: Record<number, number>;
  onOpenImport: () => void;
}

export default function PageFilmstrip({
  works,
  selectedWorkId,
  onSelectWork,
  onBackToShelf,
  pages,
  selectedPageId,
  onSelectPage,
  onDeletePage,
  reviewOnly,
  onToggleReviewOnly,
  pageVersions,
  onOpenImport,
}: PageFilmstripProps) {
  const [confirmDelPageId, setConfirmDelPageId] = useState<number | null>(null);
  const [deletingId, setDeletingId] = useState<number | null>(null);

  const work = works.find(item => item.id === selectedWorkId);
  const totalPages = reviewOnly ? work?.page_count ?? pages.length : pages.length;
  const reviewCount = pages.filter((p) => p.needs_review).length;
  const chapterNames = Array.from(new Set(pages.map((p) => p.chapter_title || "默认章节")));
  const showChapterHeaders = chapterNames.length > 1;

  return (
    <aside className="studio-sidebar left-sidebar">
      <div className="sidebar-section-header">
        <div className="sidebar-label-row">
          <button type="button" className="btn btn-sm" onClick={onBackToShelf}>
            <IconArrowLeft size={13} /> 书架
          </button>
          <span className="mono count-pill">{totalPages} 页</span>
        </div>

        <select
          aria-label="切换漫画作品"
          value={selectedWorkId}
          onChange={(e) => onSelectWork(Number(e.target.value))}
        >
          {works.map((w) => (
            <option key={w.id} value={w.id}>
              {w.title} ({w.page_count}页)
            </option>
          ))}
        </select>

        <div className="filter-pills">
          <button
            type="button"
            className={`pill-btn ${!reviewOnly ? "active" : ""}`}
            aria-pressed={!reviewOnly}
            onClick={() => onToggleReviewOnly(false)}
          >
            全部 ({totalPages})
          </button>
          <button
            type="button"
            className={`pill-btn ${reviewOnly ? "active" : ""}`}
            aria-pressed={reviewOnly}
            onClick={() => onToggleReviewOnly(true)}
          >
            待审{reviewCount > 0 ? ` (${reviewCount})` : ""}
          </button>
        </div>
      </div>

      <div className="filmstrip-scroll">
        {pages.length === 0 && (
          <div className="empty-filmstrip">
            <div style={{ fontSize: 12, color: "var(--zinc-note)", marginBottom: 10 }}>
              {reviewOnly ? "当前没有待审页面" : "本书还没有漫画页面"}
            </div>
            {!reviewOnly && (
              <button type="button" className="btn primary btn-sm" onClick={onOpenImport}>
                <IconPlus size={13} /> 导入页面
              </button>
            )}
          </div>
        )}

        {pages.map((p, idx) => {
          const active = p.id === selectedPageId;
          const prevChap = idx > 0 ? pages[idx - 1].chapter_title : "";
          const showHeader = showChapterHeaders && (idx === 0 || p.chapter_title !== prevChap);
          const isConfirmDel = confirmDelPageId === p.id;
          const isInFlight = p.status === "layout_detected" || p.status === "analyzing";
          const imgVer = `${pageVersions[p.id] || 0}_${encodeURIComponent(p.updated_at || "")}`;

          return (
            <div key={p.id}>
              {showHeader && (
                <div className="chapter-divider mono">{p.chapter_title || "默认章节"}</div>
              )}
              <div className={`thumb-card ${active ? "active" : ""}`}>
                <button type="button"
                  className="thumb-img-wrap"
                  aria-label={`打开 ${p.filename}`}
                  aria-current={active ? "page" : undefined}
                  onClick={() => onSelectPage(p.id)}
                >
                  <img
                    src={`/api/v1/pages/${p.id}/composite?v=${imgVer}`}
                    alt={p.filename}
                    loading="lazy"
                  />
                  <span className="thumb-page-stamp mono">
                    {String(p.page_index + 1).padStart(2, "0")}
                  </span>
                </button>
                <div className="thumb-meta">
                  <div className="thumb-meta-row">
                    <button type="button"
                      className="thumb-name"
                      title={p.filename}
                      onClick={() => onSelectPage(p.id)}
                    >
                      {p.filename}
                    </button>
                    {isConfirmDel ? (
                      <div className="btn-row" style={{ gap: 3 }}>
                        <button
                          type="button"
                          className="mini-del-confirm"
                          disabled={deletingId === p.id}
                          onClick={async (e) => {
                            e.stopPropagation();
                            setDeletingId(p.id);
                            try {
                              await onDeletePage(p.id);
                              setConfirmDelPageId(null);
                            } finally {
                              setDeletingId(null);
                            }
                          }}
                        >
                          删
                        </button>
                        <button
                          type="button"
                          className="mini-del-cancel"
                          onClick={(e) => {
                            e.stopPropagation();
                            setConfirmDelPageId(null);
                          }}
                        >
                          取消
                        </button>
                      </div>
                    ) : (
                      <button
                        type="button"
                        className="thumb-del-btn"
                        title="删除此页"
                        onClick={(e) => {
                          e.stopPropagation();
                          setConfirmDelPageId(p.id);
                        }}
                      >
                        <IconClose size={12} />
                      </button>
                    )}
                  </div>
                  <div className="thumb-sub mono">
                    #{p.page_index + 1} · {p.total_nodes} 框
                    {p.chapter_title ? ` · ${p.chapter_title}` : ""}
                  </div>
                  {isInFlight ? <span className="thumb-status syncing">译制中</span>
                    : p.status === "reviewed" ? <span className="thumb-status ok"><IconCheck size={11} /> 已审</span>
                    : p.needs_review ? <span className="thumb-status warn">待审</span> : null}
                </div>
              </div>
            </div>
          );
        })}
      </div>
    </aside>
  );
}
