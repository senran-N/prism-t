import React, { useCallback, useEffect, useMemo, useRef, useState } from "react";
import type {
  BrowseSourceResult,
  ChapterEntry,
  ComicEntry,
  ComicSourceItem,
  PageAsset,
  TranslationJob,
  WorkItem,
} from "../types";
import {
  IconBookshelf,
  IconClose,
  IconFolder,
  IconGlobe,
  IconLink,
  IconSearch,
  IconUpload,
  IconZap,
} from "./Icons";
import {
  extractFilesFromDataTransfer,
  filterAndSortComicFiles,
  inferFolderOrFileTitle,
} from "../utils/folderFiles";

import StudioTabs from "./StudioTabs";

export type ImportModalTab = "local" | "online";
type OnlineSubTab = "mangadex" | "direct" | "opds";

interface ImportModalProps {
  open: boolean;
  initialTab?: ImportModalTab;
  onClose: () => void;
  token: string;
  works: WorkItem[];
  initialFiles: File[];
  initialFolderName?: string;
  defaultTargetLang: string;
  llmReady: boolean;
  onJobStarted: (job: TranslationJob) => void;
  onToast: (kind: "ok" | "err" | "info", text: string) => void;
  onRequireSettings: () => void;
}

function formatBytes(bytes: number): string {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
}

async function parseJsonSafe(res: Response): Promise<Record<string, any>> {
  const txt = await res.text();
  if (!txt) return {};
  try {
    return JSON.parse(txt);
  } catch {
    return { error: txt.slice(0, 240) };
  }
}

const FORMAT_OPTIONS = [
  { id: "auto", label: "自动识别" },
  { id: "manga_rtl", label: "日漫右翻" },
  { id: "webtoon_vertical", label: "条漫竖滑" },
  { id: "comic_ltr", label: "美漫左翻" },
] as const;

export default function ImportModal({
  open,
  initialTab = "local",
  onClose,
  token,
  works,
  initialFiles,
  initialFolderName = "",
  defaultTargetLang,
  llmReady,
  onJobStarted,
  onToast,
  onRequireSettings,
}: ImportModalProps) {
  const [tab, setTab] = useState<ImportModalTab>(initialTab);

  // ===== Local import state =====
  const [files, setFiles] = useState<File[]>([]);
  const [refFiles, setRefFiles] = useState<File[]>([]);
  const [workTitle, setWorkTitle] = useState<string>("");
  const [workTitleTouched, setWorkTitleTouched] = useState<boolean>(false);
  const [chapterTitle, setChapterTitle] = useState<string>("第01话");
  const [formatProfile, setFormatProfile] = useState<string>("auto");
  const [targetLang, setTargetLang] = useState<string>(defaultTargetLang || "zh-CN");
  const [analyzeOnly, setAnalyzeOnly] = useState<boolean>(!llmReady);
  const [dragActive, setDragActive] = useState<boolean>(false);
  const [uploading, setUploading] = useState<boolean>(false);
  const [uploadPct, setUploadPct] = useState<number>(0);
  const [uploadLoadedBytes, setUploadLoadedBytes] = useState<number>(0);
  const [uploadTotalBytes, setUploadTotalBytes] = useState<number>(0);
  const [localError, setLocalError] = useState<string>("");

  const fileInputRef = useRef<HTMLInputElement | null>(null);
  const folderInputRef = useRef<HTMLInputElement | null>(null);
  const refInputRef = useRef<HTMLInputElement | null>(null);
  const activeXhrRef = useRef<XMLHttpRequest | null>(null);

  // ===== Online source state =====
  const [onlineSub, setOnlineSub] = useState<OnlineSubTab>("mangadex");
  const [savedSources, setSavedSources] = useState<ComicSourceItem[]>([]);
  const [mdQuery, setMdQuery] = useState("");
  const [mdLang, setMdLang] = useState("ja");
  const [mdDataSaver, setMdDataSaver] = useState(false);
  const [directInput, setDirectInput] = useState("");
  const [newSrcName, setNewSrcName] = useState("");
  const [newSrcKind, setNewSrcKind] = useState("opds");
  const [newSrcUrl, setNewSrcUrl] = useState("");
  const [newSrcAuthHeader, setNewSrcAuthHeader] = useState("");
  const [activeSourceId, setActiveSourceId] = useState<number>(0);
  const [probing, setProbing] = useState(false);
  const [launchingOnline, setLaunchingOnline] = useState(false);
  const [onlineError, setOnlineError] = useState("");
  const [browse, setBrowse] = useState<BrowseSourceResult | null>(null);
  const [selectedComic, setSelectedComic] = useState<ComicEntry | null>(null);
  const [onlineTitle, setOnlineTitle] = useState("");
  const [onlineProfile, setOnlineProfile] = useState("auto");
  const [onlineMaxPages, setOnlineMaxPages] = useState<number>(0);

  const authHeaders = useCallback(
    (json = true): HeadersInit => {
      const h: Record<string, string> = {};
      if (json) h["Content-Type"] = "application/json";
      if (token) h["X-Prism-Token"] = token;
      return h;
    },
    [token]
  );

  const loadSources = useCallback(async () => {
    try {
      const res = await fetch("/api/v1/sources");
      const data = await parseJsonSafe(res);
      if (res.ok && Array.isArray(data.sources)) {
        setSavedSources(data.sources as ComicSourceItem[]);
      }
    } catch {
      // ignore transient error
    }
  }, []);

  // Reset modal cleanly on open
  useEffect(() => {
    if (!open) return;
    setTab(initialFiles.length > 0 ? "local" : initialTab);
    setLocalError("");
    setOnlineError("");
    setTargetLang(defaultTargetLang || "zh-CN");
    setAnalyzeOnly(!llmReady);
    setUploadPct(0);
    setUploadLoadedBytes(0);
    setUploadTotalBytes(0);
    void loadSources();

    if (initialFiles.length > 0) {
      const cleaned = filterAndSortComicFiles(initialFiles);
      setFiles(cleaned);
      const inferred = inferFolderOrFileTitle(cleaned, initialFolderName);
      setWorkTitle(inferred || "未命名漫画");
      setWorkTitleTouched(false);
      setChapterTitle("第01话");
    } else {
      setFiles([]);
      setRefFiles([]);
      setWorkTitle("");
      setWorkTitleTouched(false);
      setChapterTitle("第01话");
    }
  }, [open, initialTab, initialFiles, initialFolderName, defaultTargetLang, llmReady, loadSources]);

  const previewItems = useMemo(() => {
    return files.slice(0, 8).map((f) => {
      const isImage =
        f.type.startsWith("image/") || /\.(png|jpe?g|webp|gif|avif)$/i.test(f.name);
      return {
        file: f,
        name: f.name,
        size: f.size,
        isImage,
        url: isImage ? URL.createObjectURL(f) : "",
      };
    });
  }, [files]);

  useEffect(() => {
    return () => {
      previewItems.forEach((p) => {
        if (p.url) URL.revokeObjectURL(p.url);
      });
    };
  }, [previewItems]);

  const totalLocalBytes = useMemo(() => files.reduce((acc, f) => acc + f.size, 0), [files]);

  if (!open) return null;

  const mergeIncomingFiles = (incoming: FileList | File[] | null, explicitFolderName = "", replace = false) => {
    if (!incoming || incoming.length === 0) return;
    const cleaned = filterAndSortComicFiles(Array.from(incoming));
    if (cleaned.length === 0) {
      setLocalError("未找到支持的漫画文件（PNG / JPG / WebP / GIF / AVIF / CBZ / ZIP）");
      return;
    }
    setLocalError("");
    setFiles((prev) => {
      if (replace || prev.length === 0) return cleaned;
      const seen = new Set(prev.map((f) => `${f.name}:${f.size}`));
      const appended = cleaned.filter((f) => !seen.has(`${f.name}:${f.size}`));
      return filterAndSortComicFiles([...prev, ...appended]);
    });
    const inferred = inferFolderOrFileTitle(cleaned, explicitFolderName);
    if (inferred && !workTitleTouched) {
      setWorkTitle(inferred);
    }
  };

  const removeFileAt = (target: File) => {
    setFiles((prev) => prev.filter((f) => f !== target));
  };

  const handleCloseSafe = () => {
    if (uploading && activeXhrRef.current) {
      activeXhrRef.current.abort();
      activeXhrRef.current = null;
      setUploading(false);
    }
    onClose();
  };

  const handleLocalSubmit = (e: React.FormEvent) => {
    e.preventDefault();
    if (files.length === 0) {
      setLocalError("请先拖入或选择漫画图片、文件夹或 .cbz/.zip 文件");
      return;
    }
    if (!analyzeOnly && !llmReady) {
      setLocalError("尚未配置大模型接口，请先配置模型或勾选下方「仅去字不翻译」。");
      onRequireSettings();
      return;
    }

    const finalWorkTitle = workTitle.trim() || inferFolderOrFileTitle(files) || "未命名漫画";
    const finalChapter = chapterTitle.trim() || "第01话";

    const fd = new FormData();
    fd.append("work_title", finalWorkTitle);
    fd.append("chapter_title", finalChapter);
    fd.append("format_profile", formatProfile);
    fd.append("target_lang", targetLang.trim() || "zh-CN");
    fd.append("analyze_only", String(analyzeOnly));
    files.forEach((f) => fd.append("files", f));
    refFiles.forEach((f) => fd.append("ref_files", f));

    setLocalError("");
    setUploading(true);
    setUploadPct(0);
    setUploadLoadedBytes(0);
    setUploadTotalBytes(totalLocalBytes);

    const xhr = new XMLHttpRequest();
    activeXhrRef.current = xhr;
    xhr.open("POST", "/api/v1/jobs/translate", true);
    if (token) xhr.setRequestHeader("X-Prism-Token", token);

    xhr.upload.onprogress = (ev) => {
      if (ev.lengthComputable && ev.total > 0) {
        setUploadLoadedBytes(ev.loaded);
        setUploadTotalBytes(ev.total);
        setUploadPct(Math.min(100, Math.round((ev.loaded / ev.total) * 100)));
      }
    };

    xhr.onload = () => {
      activeXhrRef.current = null;
      setUploading(false);
      let data: Record<string, any> = {};
      try {
        data = xhr.responseText ? JSON.parse(xhr.responseText) : {};
      } catch {
        data = { error: (xhr.responseText || "").slice(0, 200) };
      }
      if (xhr.status < 200 || xhr.status >= 300) {
        setLocalError(data.error || `提交失败 (HTTP ${xhr.status})`);
        if (xhr.status === 401 || xhr.status === 422) onRequireSettings();
        return;
      }
      if (data.job) {
        const job = data.job as TranslationJob;
        onJobStarted(job);
        onToast("ok", `已开始译制《${finalWorkTitle}》(${job.total_units} 页)`);
        onClose();
      } else {
        setLocalError("服务端未返回有效任务信息");
      }
    };

    xhr.onerror = () => {
      activeXhrRef.current = null;
      setUploading(false);
      setLocalError("网络中断，无法连接本地服务");
    };

    xhr.onabort = () => {
      activeXhrRef.current = null;
      setUploading(false);
    };

    xhr.send(fd);
  };

  // ===== Online handlers =====
  const probeSource = async (payload: Record<string, any>) => {
    setProbing(true);
    setOnlineError("");
    try {
      const res = await fetch("/api/v1/sources/probe", {
        method: "POST",
        headers: authHeaders(true),
        body: JSON.stringify(payload),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        setOnlineError(data.error || `解析失败 (HTTP ${res.status})`);
        return;
      }
      const typed = data as BrowseSourceResult;
      setBrowse(typed);
      if (typed.title && !onlineTitle) {
        setOnlineTitle(typed.title);
      }
    } catch (err) {
      setOnlineError(String(err));
    } finally {
      setProbing(false);
    }
  };

  const handleOpenComic = (comic: ComicEntry) => {
    setSelectedComic(comic);
    setOnlineTitle(comic.title);
    if (comic.format_profile) setOnlineProfile(comic.format_profile);
    if (comic.source_kind === "mangadex") {
      void probeSource({
        kind: "mangadex_chapters",
        manga_id: comic.id,
        language: mdLang,
      });
    } else if (comic.url) {
      void probeSource({
        kind: comic.source_kind || "opds",
        url: comic.url,
        source_id: activeSourceId || undefined,
      });
    }
  };

  const launchOnlineJob = async (opts: {
    source_kind: string;
    work_title: string;
    chapter_title: string;
    mangadex_chapter_id?: string;
    archive_url?: string;
    pages?: PageAsset[];
    direct_input?: string;
    source_id?: number;
  }) => {
    if (!analyzeOnly && !llmReady) {
      setOnlineError("请先在设置中配置大模型，或开启下方「仅物理去字」模式。");
      onRequireSettings();
      return;
    }
    setLaunchingOnline(true);
    setOnlineError("");
    try {
      const res = await fetch("/api/v1/jobs/source-translate", {
        method: "POST",
        headers: authHeaders(true),
        body: JSON.stringify({
          ...opts,
          format_profile: onlineProfile,
          target_lang: targetLang || "zh-CN",
          data_saver: mdDataSaver,
          max_pages: onlineMaxPages > 0 ? onlineMaxPages : 0,
          analyze_only: analyzeOnly,
        }),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        setOnlineError(data.error || `启动失败 (HTTP ${res.status})`);
        return;
      }
      const job = data.job as TranslationJob;
      onJobStarted(job);
      onToast("ok", `已启动《${job.work_title}》流式译制`);
      onClose();
    } catch (err) {
      setOnlineError(String(err));
    } finally {
      setLaunchingOnline(false);
    }
  };

  const handleLaunchChapter = (ch: ChapterEntry) => {
    const title = onlineTitle.trim() || selectedComic?.title || browse?.title || "在线漫画";
    if (ch.source_kind === "mangadex") {
      void launchOnlineJob({
        source_kind: "mangadex",
        work_title: title,
        chapter_title: ch.title,
        mangadex_chapter_id: ch.id,
      });
    } else if (ch.archive_url) {
      void launchOnlineJob({
        source_kind: ch.source_kind || "opds",
        work_title: title,
        chapter_title: ch.title,
        archive_url: ch.archive_url,
        source_id: activeSourceId || undefined,
      });
    } else if (ch.pages && ch.pages.length > 0) {
      void launchOnlineJob({
        source_kind: ch.source_kind || "json_manifest",
        work_title: title,
        chapter_title: ch.title,
        pages: ch.pages,
        source_id: activeSourceId || undefined,
      });
    } else if (ch.url) {
      void launchOnlineJob({
        source_kind: ch.source_kind || "direct_urls",
        work_title: title,
        chapter_title: ch.title,
        direct_input: ch.url,
        source_id: activeSourceId || undefined,
      });
    }
  };

  const handleSaveSource = async (e: React.FormEvent) => {
    e.preventDefault();
    if (!newSrcName.trim() || !newSrcUrl.trim()) return;
    setProbing(true);
    setOnlineError("");
    try {
      const headers: Record<string, string> = {};
      if (newSrcAuthHeader.trim()) headers["Authorization"] = newSrcAuthHeader.trim();
      const res = await fetch("/api/v1/sources", {
        method: "POST",
        headers: authHeaders(true),
        body: JSON.stringify({
          name: newSrcName.trim(),
          kind: newSrcKind,
          base_url: newSrcUrl.trim(),
          headers,
          default_profile: onlineProfile,
        }),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        setOnlineError(data.error || `添加书源失败 (HTTP ${res.status})`);
        return;
      }
      setNewSrcName("");
      setNewSrcUrl("");
      setNewSrcAuthHeader("");
      await loadSources();
      onToast("ok", `已保存书源「${data.name}」`);
    } catch (err) {
      setOnlineError(String(err));
    } finally {
      setProbing(false);
    }
  };

  const handleDeleteSource = async (id: number) => {
    try {
      const res = await fetch(`/api/v1/sources/${id}`, {
        method: "DELETE",
        headers: authHeaders(false),
      });
      if (res.ok) {
        await loadSources();
        if (activeSourceId === id) setActiveSourceId(0);
        onToast("info", "已删除书源");
      }
    } catch {
      // ignore
    }
  };

  const showOnlineLaunchBar = Boolean(
    browse && (browse.kind === "chapters" || browse.kind === "pages" || browse.kind === "archive")
  );

  return (
    <div
      className="modal-backdrop"
      onClick={(e) => {
        if (e.target === e.currentTarget) handleCloseSafe();
      }}
    >
      <div
        className="panel-card modal-dialog import-modal modal-dialog-flex"
        role="dialog"
        aria-modal="true"
        aria-label="导入漫画"
        onClick={(e) => e.stopPropagation()}
      >
        {/* Clean Header + 2-Tab Primary Mode */}
        <div className="import-header">
          <StudioTabs<ImportModalTab> label="导入方式" panelId="import-content"
            className="import-tabs" buttonClass="import-tab-btn" value={tab} onChange={setTab}
            tabs={[
              { value: "local", label: <><IconUpload size={14} /> 本地导入</> },
              { value: "online", label: <><IconGlobe size={14} /> 在线漫源</> },
            ]}
          />
          <button type="button" className="btn btn-sm" onClick={handleCloseSafe}>
            <IconClose size={13} /> 关闭
          </button>
        </div>

        {tab === "local" ? (
          <form className="modal-scroll-form" onSubmit={handleLocalSubmit}>
            <div className="modal-scroll-body import-body" role="tabpanel" id="import-content" aria-labelledby={`import-content-${tab}`}>
              {localError && <div className="error-banner">{localError}</div>}

              {/* Step 1: Clean Dropzone */}
              <div
                className={`import-dropzone ${dragActive ? "drag-active" : ""} ${files.length > 0 ? "has-files" : ""}`}
                onClick={() => !uploading && fileInputRef.current?.click()}
                onDragOver={(e) => {
                  e.preventDefault();
                  setDragActive(true);
                }}
                onDragLeave={() => setDragActive(false)}
                onDrop={(e) => {
                  e.preventDefault();
                  e.stopPropagation();
                  setDragActive(false);
                  if (uploading) return;
                  void extractFilesFromDataTransfer(e.dataTransfer).then(({ files: dropped, folderName }) => {
                    mergeIncomingFiles(dropped, folderName, false);
                  });
                }}
              >
                <input
                  ref={fileInputRef}
                  type="file"
                  multiple
                  accept="image/*,.avif,.cbz,.zip"
                  style={{ display: "none" }}
                  onChange={(e) => {
                    mergeIncomingFiles(e.target.files, "", false);
                    e.target.value = "";
                  }}
                />
                <input
                  ref={folderInputRef}
                  type="file"
                  multiple
                  // @ts-expect-error webkitdirectory is supported on desktop browsers
                  webkitdirectory=""
                  directory=""
                  style={{ display: "none" }}
                  onChange={(e) => {
                    mergeIncomingFiles(e.target.files, "", true);
                    e.target.value = "";
                  }}
                />

                {files.length === 0 ? (
                  <>
                    <IconUpload size={22} />
                    <div className="import-drop-title">拖拽漫画文件夹、图片或 CBZ/ZIP 到这里</div>
                    <div className="import-drop-actions" onClick={(e) => e.stopPropagation()}>
                      <button
                        type="button"
                        className="btn btn-sm"
                        onClick={() => fileInputRef.current?.click()}
                      >
                        <IconUpload size={13} /> 选择图片 / CBZ
                      </button>
                      <button
                        type="button"
                        className="btn btn-sm cyan"
                        onClick={() => folderInputRef.current?.click()}
                      >
                        <IconFolder size={13} /> 选择整个文件夹
                      </button>
                    </div>
                  </>
                ) : (
                  <div className="import-files-summary" onClick={(e) => e.stopPropagation()}>
                    <div className="import-files-meta">
                      <strong className="mono">
                        已选 {files.length} 个文件 · {formatBytes(totalLocalBytes)}
                      </strong>
                      <div className="btn-row">
                        <button
                          type="button"
                          className="btn btn-sm"
                          disabled={uploading}
                          onClick={() => fileInputRef.current?.click()}
                        >
                          追加文件
                        </button>
                        <button
                          type="button"
                          className="btn btn-sm"
                          disabled={uploading}
                          onClick={() => folderInputRef.current?.click()}
                        >
                          换文件夹
                        </button>
                        <button
                          type="button"
                          className="btn btn-sm danger-btn"
                          disabled={uploading}
                          onClick={() => setFiles([])}
                        >
                          清空
                        </button>
                      </div>
                    </div>

                    <div className="import-thumb-grid">
                      {previewItems.map((p, idx) => (
                        <div key={`${p.name}-${idx}`} className="import-thumb-item" title={p.name}>
                          {p.isImage ? (
                            <img src={p.url} alt={p.name} />
                          ) : (
                            <div className="import-thumb-archive mono">CBZ</div>
                          )}
                          <button
                            type="button"
                            className="import-thumb-remove"
                            disabled={uploading}
                            title="移除此文件"
                            onClick={() => removeFileAt(p.file)}
                          >
                            <IconClose size={10} />
                          </button>
                          <span className="import-thumb-name mono">{p.name}</span>
                        </div>
                      ))}
                      {files.length > 8 && (
                        <div className="import-thumb-more mono">+{files.length - 8} 页</div>
                      )}
                    </div>
                  </div>
                )}
              </div>

              {/* Step 2: Essential Fields Only */}
              <div className="settings-grid-2">
                <div className="field">
                  <label>作品名称</label>
                  <input
                    type="text"
                    list="prism-existing-works"
                    value={workTitle}
                    onChange={(e) => {
                      setWorkTitleTouched(true);
                      setWorkTitle(e.target.value);
                    }}
                    placeholder="自动取文件夹/文件名，或选择已有书架作品"
                  />
                  <datalist id="prism-existing-works">
                    {works.map((w) => (
                      <option key={w.id} value={w.title} />
                    ))}
                  </datalist>
                </div>
                <div className="field">
                  <label>章节标题</label>
                  <input
                    type="text"
                    value={chapterTitle}
                    onChange={(e) => setChapterTitle(e.target.value)}
                    placeholder="第01话"
                  />
                </div>
              </div>

              <div className="settings-grid-2">
                <div className="field">
                  <fieldset className="format-choices">
                    <legend>阅读版式</legend>
                    {FORMAT_OPTIONS.map(opt => (
                      <label key={opt.id}>
                        <input type="radio" name="import-format" value={opt.id}
                          checked={formatProfile === opt.id} onChange={() => setFormatProfile(opt.id)} />
                        {opt.label}
                      </label>
                    ))}
                  </fieldset>
                </div>
                <div className="field">
                  <label>目标语言</label>
                  <select value={targetLang} onChange={(e) => setTargetLang(e.target.value)}>
                    <option value="zh-CN">简体中文 (zh-CN)</option>
                    <option value="zh-TW">繁體中文 (zh-TW)</option>
                    <option value="en-US">English (en-US)</option>
                    <option value="ja-JP">日本語 (ja-JP)</option>
                    <option value="ko-KR">한국어 (ko-KR)</option>
                  </select>
                </div>
              </div>

              <details className="subtle-details">
                <summary>高级选项（离线去字 / 参考底图）</summary>
                <div className="import-advanced-body">
                  <label className="check-inline">
                    <input
                      type="checkbox"
                      checked={analyzeOnly}
                      onChange={(e) => setAnalyzeOnly(e.target.checked)}
                    />
                    <span>仅物理去字与分层反编译（不调用大模型翻译）</span>
                  </label>
                  <div className="field">
                    <label>异版无字参考图（可选，用于高保真借底修复）</label>
                    <input
                      ref={refInputRef}
                      type="file"
                      multiple
                      accept="image/*,.avif,.cbz,.zip"
                      onChange={(e) => setRefFiles(e.target.files ? Array.from(e.target.files) : [])}
                    />
                  </div>
                </div>
              </details>

              {uploading && (
                <div className="import-upload-progress">
                  <div className="import-upload-head mono">
                    <span>
                      {uploadPct < 100
                        ? `正在上传文件 (${formatBytes(uploadLoadedBytes)} / ${formatBytes(uploadTotalBytes)})`
                        : "上传完成，服务端正在拆包并归一化图像..."}
                    </span>
                    <strong>{uploadPct}%</strong>
                  </div>
                  <div className="progress-track">
                    <div className="progress-fill cyan" style={{ width: `${uploadPct}%` }} />
                  </div>
                </div>
              )}
            </div>

            <div className="modal-sticky-footer">
              {!llmReady && !analyzeOnly && (
                <span className="import-footer-hint mono">提示：未配置模型时可先勾选「仅物理去字」</span>
              )}
              <button type="button" className="btn" onClick={handleCloseSafe}>
                取消
              </button>
              <button
                type="submit"
                className="btn primary"
                disabled={uploading || files.length === 0}
              >
                {uploading
                  ? uploadPct < 100
                    ? `上传中 ${uploadPct}%`
                    : "解析入队中..."
                  : analyzeOnly
                    ? "开始离线去字"
                    : "开始导入并翻译"}
              </button>
            </div>
          </form>
        ) : (
          <div className="modal-scroll-form">
            <div className="modal-scroll-body import-body" role="tabpanel" id="import-content" aria-labelledby={`import-content-${tab}`}>
              <div className="subtab-row">
                <button
                  type="button"
                  className={`subtab-pill ${onlineSub === "mangadex" ? "active" : ""}`}
                  onClick={() => {
                    setOnlineSub("mangadex");
                    setOnlineError("");
                  }}
                >
                  <IconSearch size={12} /> MangaDex
                </button>
                <button
                  type="button"
                  className={`subtab-pill ${onlineSub === "direct" ? "active" : ""}`}
                  onClick={() => {
                    setOnlineSub("direct");
                    setOnlineError("");
                  }}
                >
                  <IconLink size={12} /> 章节链接 / CBZ 直链
                </button>
                <button
                  type="button"
                  className={`subtab-pill ${onlineSub === "opds" ? "active" : ""}`}
                  onClick={() => {
                    setOnlineSub("opds");
                    setOnlineError("");
                  }}
                >
                  <IconBookshelf size={12} /> OPDS 书源 ({savedSources.length})
                </button>
              </div>

              {onlineError && <div className="error-banner">{onlineError}</div>}

              {onlineSub === "mangadex" && (
                <form
                  className="source-search-row"
                  onSubmit={(e) => {
                    e.preventDefault();
                    setSelectedComic(null);
                    void probeSource({ kind: "mangadex_search", query: mdQuery });
                  }}
                >
                  <input
                    type="text"
                    style={{ flex: 1, minWidth: 200 }}
                    value={mdQuery}
                    onChange={(e) => setMdQuery(e.target.value)}
                    placeholder="输入漫画名，或直接粘贴 MangaDex 作品/章节链接..."
                  />
                  <select
                    value={mdLang}
                    onChange={(e) => setMdLang(e.target.value)}
                    style={{ width: 120 }}
                    title="章节原语言筛选"
                  >
                    <option value="ja">日语生肉 (ja)</option>
                    <option value="">全部语言</option>
                    <option value="en">英语 (en)</option>
                    <option value="ko">韩语 (ko)</option>
                  </select>
                  <button type="submit" className="btn primary btn-sm" disabled={probing}>
                    {probing ? "搜索中..." : "搜索"}
                  </button>
                </form>
              )}

              {onlineSub === "direct" && (
                <div className="source-pane">
                  <textarea
                    rows={3}
                    value={directInput}
                    onChange={(e) => setDirectInput(e.target.value)}
                    placeholder="粘贴远程 .cbz/.zip 链接、MangaDex 章节链接，或每行一个图片直链..."
                  />
                  <div className="btn-row">
                    <button
                      type="button"
                      className="btn primary btn-sm"
                      disabled={probing || !directInput.trim()}
                      onClick={() =>
                        void probeSource({ kind: "direct_urls", input: directInput.trim() })
                      }
                    >
                      {probing ? "解析中..." : "解析链接"}
                    </button>
                  </div>
                </div>
              )}

              {onlineSub === "opds" && (
                <div className="source-pane">
                  {savedSources.length > 0 && (
                    <div className="saved-source-list">
                      {savedSources.map((src) => (
                        <div key={src.id} className="saved-source-row">
                          <div style={{ minWidth: 0 }}>
                            <strong style={{ fontSize: 13 }}>{src.name}</strong>
                            <div className="mono" style={{ fontSize: 11, color: "var(--zinc-note)" }}>
                              {src.kind.toUpperCase()} · {src.base_url}
                            </div>
                          </div>
                          <div className="btn-row">
                            <button
                              type="button"
                              className="btn btn-sm cyan"
                              disabled={probing}
                              onClick={() => {
                                setActiveSourceId(src.id);
                                setSelectedComic(null);
                                void probeSource({ kind: src.kind, url: src.base_url, source_id: src.id });
                              }}
                            >
                              浏览
                            </button>
                            <button
                              type="button"
                              className="btn btn-sm danger-btn"
                              onClick={() => void handleDeleteSource(src.id)}
                            >
                              删除
                            </button>
                          </div>
                        </div>
                      ))}
                    </div>
                  )}

                  <details className="subtle-details" open={savedSources.length === 0}>
                    <summary>添加新 OPDS / JSON 书源</summary>
                    <form className="import-advanced-body" onSubmit={(e) => void handleSaveSource(e)}>
                      <div className="settings-grid-2">
                        <input
                          type="text"
                          value={newSrcName}
                          onChange={(e) => setNewSrcName(e.target.value)}
                          placeholder="书源名称（如：本地 Komga）"
                        />
                        <select value={newSrcKind} onChange={(e) => setNewSrcKind(e.target.value)}>
                          <option value="opds">OPDS 1.2 (Komga / Kavita)</option>
                          <option value="json_manifest">JSON 清单</option>
                        </select>
                      </div>
                      <input
                        type="url"
                        value={newSrcUrl}
                        onChange={(e) => setNewSrcUrl(e.target.value)}
                        aria-label="OPDS 目录地址"
                        placeholder="粘贴 OPDS 目录的完整网址"
                      />
                      <div className="source-search-row">
                        <input
                          type="text"
                          style={{ flex: 1 }}
                          value={newSrcAuthHeader}
                          onChange={(e) => setNewSrcAuthHeader(e.target.value)}
                          placeholder="可选 Authorization 头"
                        />
                        <button
                          type="submit"
                          className="btn btn-sm primary"
                          disabled={probing || !newSrcName.trim() || !newSrcUrl.trim()}
                        >
                          保存书源
                        </button>
                      </div>
                    </form>
                  </details>
                </div>
              )}

              {/* Browse Results */}
              {browse && (
                <div className="browse-results">
                  <div className="browse-results-head">
                    <strong>{selectedComic ? selectedComic.title : browse.title || "解析结果"}</strong>
                    {selectedComic && (
                      <button
                        type="button"
                        className="link-btn"
                        onClick={() => {
                          setSelectedComic(null);
                          if (onlineSub === "mangadex") {
                            void probeSource({ kind: "mangadex_search", query: mdQuery });
                          }
                        }}
                      >
                        ← 返回列表
                      </button>
                    )}
                  </div>

                  {browse.kind === "comics" && browse.comics && (
                    <div className="source-comic-grid">
                      {browse.comics.map((c) => (
                        <button
                          key={c.id}
                          type="button"
                          className="source-comic-card"
                          onClick={() => handleOpenComic(c)}
                        >
                          <div className="source-comic-cover">
                            {c.cover_url ? (
                              <img
                                src={`/api/v1/sources/cover?url=${encodeURIComponent(c.cover_url)}`}
                                alt={c.title}
                                loading="lazy"
                              />
                            ) : (
                              <span className="mono">COMIC</span>
                            )}
                          </div>
                          <div className="source-comic-info">
                            <div className="source-comic-title">{c.title}</div>
                            {c.description && <div className="source-comic-desc">{c.description}</div>}
                            <div className="source-comic-meta mono">
                              {c.languages?.slice(0, 4).join(" / ") || c.source_kind}
                            </div>
                          </div>
                        </button>
                      ))}
                    </div>
                  )}

                  {browse.kind === "chapters" && browse.chapters && (
                    <div className="chapter-list">
                      {browse.chapters.length === 0 ? (
                        <div className="empty-inline">该筛选条件下暂无可用章节，可切换语言为「全部语言」重试。</div>
                      ) : (
                        browse.chapters.map((ch) => (
                          <div key={ch.id} className="chapter-row">
                            <div>
                              <div className="chapter-title">{ch.title}</div>
                              <div className="chapter-sub mono">
                                {ch.language ? `${ch.language.toUpperCase()} · ` : ""}
                                {(ch.page_count ?? 0) > 0 ? `${ch.page_count} 页` : "远程归档"}
                              </div>
                            </div>
                            <button
                              type="button"
                              className="btn btn-sm primary"
                              disabled={launchingOnline}
                              onClick={() => handleLaunchChapter(ch)}
                            >
                              <IconZap size={12} /> {launchingOnline ? "启动中..." : "开始译制"}
                            </button>
                          </div>
                        ))
                      )}
                    </div>
                  )}

                  {(browse.kind === "pages" || browse.kind === "archive") && (
                    <div className="direct-ready-box">
                      <div>
                        <strong>{browse.title || "远程漫画已就绪"}</strong>
                        <div className="mono" style={{ fontSize: 11, color: "var(--zinc-note)" }}>
                          {browse.kind === "archive"
                            ? `远程压缩包：${browse.archive_url}`
                            : `共识别 ${browse.pages?.length || 0} 页图片，支持流式边下边译`}
                        </div>
                      </div>
                      <button
                        type="button"
                        className="btn btn-sm primary"
                        disabled={launchingOnline}
                        onClick={() =>
                          void launchOnlineJob({
                            source_kind: browse.source_kind || "direct_urls",
                            work_title: onlineTitle.trim() || browse.title || "在线漫画",
                            chapter_title: "第01话",
                            archive_url: browse.archive_url,
                            pages: browse.pages,
                            source_id: activeSourceId || undefined,
                          })
                        }
                      >
                        <IconZap size={12} /> {launchingOnline ? "启动中..." : "立即流式译制"}
                      </button>
                    </div>
                  )}
                </div>
              )}
            </div>

            {showOnlineLaunchBar && (
              <div className="online-launch-footer">
                <div className="online-launch-grid">
                  <input
                    type="text"
                    value={onlineTitle}
                    onChange={(e) => setOnlineTitle(e.target.value)}
                    placeholder="入库书名"
                  />
                  <select value={onlineProfile} onChange={(e) => setOnlineProfile(e.target.value)}>
                    {FORMAT_OPTIONS.map((o) => (
                      <option key={o.id} value={o.id}>
                        {o.label}
                      </option>
                    ))}
                  </select>
                  <select value={targetLang} onChange={(e) => setTargetLang(e.target.value)}>
                    <option value="zh-CN">简体中文</option>
                    <option value="zh-TW">繁體中文</option>
                    <option value="en-US">English</option>
                  </select>
                  <select
                    value={onlineMaxPages}
                    onChange={(e) => setOnlineMaxPages(Number(e.target.value))}
                    title="试看页数上限"
                  >
                    <option value={0}>整话译制</option>
                    <option value={3}>试看前 3 页</option>
                    <option value={5}>试看前 5 页</option>
                    <option value={10}>试看前 10 页</option>
                  </select>
                </div>
                <div className="online-launch-flags">
                  <label className="check-inline">
                    <input
                      type="checkbox"
                      checked={analyzeOnly}
                      onChange={(e) => setAnalyzeOnly(e.target.checked)}
                    />
                    <span>仅物理去字</span>
                  </label>
                  {onlineSub === "mangadex" && (
                    <label className="check-inline">
                      <input
                        type="checkbox"
                        checked={mdDataSaver}
                        onChange={(e) => setMdDataSaver(e.target.checked)}
                      />
                      <span>省流压缩图</span>
                    </label>
                  )}
                </div>
              </div>
            )}
          </div>
        )}
      </div>
    </div>
  );
}
