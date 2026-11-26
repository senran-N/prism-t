import { useCallback, useEffect, useRef, useState } from "react";
import type {
  CharacterPersona,
  CharacterRelation,
  GlossaryTerm,
  HealthResponse,
  PageDOM,
  PageSummary,
  RuntimeSettingsResponse,
  TextNode,
  TranslationJob,
  WorkItem,
} from "./types";
import SettingsModal from "./SettingsModal";
import ImportModal from "./components/ImportModal";
import type { ImportModalTab } from "./components/ImportModal";
import JobMonitorDrawer, { stageShortLabel } from "./components/JobMonitorDrawer";
import BookshelfView from "./components/BookshelfView";
import { playControlFocus, playControlImpact } from "./utils/controlImpact";
import { playToastSkid } from "./utils/sakugaFx";
import PageFilmstrip from "./components/PageFilmstrip";
import CanvasStage from "./components/CanvasStage";
import type { CanvasToolMode, CanvasViewMode } from "./components/CanvasStage";
import InspectorPanel from "./components/InspectorPanel";
import { useJobStream } from "./hooks/useJobStream";
import {
  IconActivity,
  IconAlert,
  IconBookshelf,
  IconBrandMark,
  IconCheck,
  IconChevronDown,
  IconClose,
  IconDownload,
  IconHelp,
  IconPanelLeft,
  IconPanelRight,
  IconPlus,
  IconSettings,
  IconSparkles,
  IconStudio,
} from "./components/Icons";
import { extractFilesFromDataTransfer } from "./utils/folderFiles";

const TOKEN_STORAGE_KEY = "prism_t_admin_token";

type AppView = "bookshelf" | "reader";

interface ToastItem {
  id: number;
  kind: "ok" | "err" | "info";
  text: string;
}

function SakugaToastCard({ toast }: { toast: ToastItem }) {
  const ref = useRef<HTMLDivElement | null>(null);

  useEffect(() => {
    const el = ref.current;
    if (!el) return;
    const raf = requestAnimationFrame(() => {
      playToastSkid(el.getBoundingClientRect(), toast.kind);
    });
    return () => cancelAnimationFrame(raf);
  }, [toast.id, toast.kind]);

  return (
    <div ref={ref} className={`toast-item ${toast.kind}`}>
      <span className="toast-badge" aria-hidden="true">
        {toast.kind === "ok" ? (
          <IconCheck size={13} />
        ) : toast.kind === "err" ? (
          <IconAlert size={13} />
        ) : (
          <IconSparkles size={13} />
        )}
      </span>
      <span>{toast.text}</span>
    </div>
  );
}

function readInitialToken(): string {
  try {
    const meta = document.querySelector('meta[name="prism-local-token"]');
    const metaTok = meta?.getAttribute("content")?.trim() || "";
    if (metaTok) {
      localStorage.setItem(TOKEN_STORAGE_KEY, metaTok);
      return metaTok;
    }
  } catch {
    // ignore storage failures
  }
  const hash = window.location.hash || "";
  const prefix = "#token=";
  if (hash.startsWith(prefix)) {
    const tok = decodeURIComponent(hash.slice(prefix.length)).trim();
    if (tok) {
      try {
        localStorage.setItem(TOKEN_STORAGE_KEY, tok);
      } catch {
        // ignore
      }
      window.history.replaceState(null, "", window.location.pathname + window.location.search);
      return tok;
    }
  }
  try {
    return localStorage.getItem(TOKEN_STORAGE_KEY) || "";
  } catch {
    return "";
  }
}

function compactSystemLabel(health: HealthResponse | null): string {
  if (!health?.engine_connected) return "引擎离线";
  const hw = health.engine?.hardware;
  const dev = hw
    ? hw.cuda_available && hw.vram_total_mb > 0
      ? `${hw.active_device.toUpperCase()} ${(hw.vram_total_mb / 1024).toFixed(0)}G`
      : `${hw.active_device.toUpperCase()} ${hw.cpu_threads}C`
    : health.device.toUpperCase();
  const llm = health.llm_configured ? health.llm_model || "模型就绪" : "未配模型";
  return `${dev} · ${llm}`;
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

function isEditableElement(target: EventTarget | null): boolean {
  if (!(target instanceof HTMLElement)) return false;
  const tag = target.tagName;
  return tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || target.isContentEditable;
}

export default function App() {
  const [token, setToken] = useState<string>(() => readInitialToken());
  const [authAuthorized, setAuthAuthorized] = useState<boolean>(false);
  const [health, setHealth] = useState<HealthResponse | null>(null);

  const [appView, setAppView] = useState<AppView>("bookshelf");
  const [works, setWorks] = useState<WorkItem[]>([]);
  const [selectedWorkId, setSelectedWorkId] = useState<number>(0);
  const [pages, setPages] = useState<PageSummary[]>([]);
  const [selectedPageId, setSelectedPageId] = useState<number>(0);
  const [reviewOnly, setReviewOnly] = useState<boolean>(false);

  const [pageDOM, setPageDOM] = useState<PageDOM | null>(null);
  const [savedDOMSnapshot, setSavedDOMSnapshot] = useState<string>("");
  const [selectedNodeIdx, setSelectedNodeIdx] = useState<number>(0);
  // Per-page cache version map: prevents global thumbnail flicker when a single page updates
  const [pageVersions, setPageVersions] = useState<Record<number, number>>({});

  const [viewMode, setViewMode] = useState<CanvasViewMode>("composite");
  const [toolMode, setToolMode] = useState<CanvasToolMode>("select");
  const [showOverlay, setShowOverlay] = useState<boolean>(false);
  const [peekingRaw, setPeekingRaw] = useState<boolean>(false);
  const [zenMode, setZenMode] = useState<boolean>(false);
  const [leftOpen, setLeftOpen] = useState(() => !window.matchMedia("(max-width: 760px)").matches);
  const [rightOpen, setRightOpen] = useState(() => !window.matchMedia("(max-width: 760px)").matches);

  const [glossary, setGlossary] = useState<GlossaryTerm[]>([]);
  const [personas, setPersonas] = useState<CharacterPersona[]>([]);
  const [relations, setRelations] = useState<CharacterRelation[]>([]);

  const [targetLang, setTargetLang] = useState<string>("zh-CN");
  const [busy, setBusy] = useState<boolean>(false);
  const [translatingNode, setTranslatingNode] = useState<boolean>(false);

  const [settingsOpen, setSettingsOpen] = useState<boolean>(false);
  const [importOpen, setImportOpen] = useState<boolean>(false);
  const [importInitialTab, setImportInitialTab] = useState<ImportModalTab>("local");
  const [jobsDrawerOpen, setJobsDrawerOpen] = useState<boolean>(false);
  const [exportMenuOpen, setExportMenuOpen] = useState<boolean>(false);
  const [shortcutsOpen, setShortcutsOpen] = useState<boolean>(false);

  const [droppedFiles, setDroppedFiles] = useState<File[]>([]);
  const [droppedFolderName, setDroppedFolderName] = useState<string>("");
  const [globalDragging, setGlobalDragging] = useState<boolean>(false);
  const [toasts, setToasts] = useState<ToastItem[]>([]);

  const dragCounterRef = useRef<number>(0);
  const toastIdRef = useRef<number>(1);
  const selectedWorkIdRef = useRef<number>(0);
  const selectedPageIdRef = useRef<number>(0);
  const reviewOnlyRef = useRef<boolean>(false);
  const isDirtyRef = useRef<boolean>(false);

  const isDirty = Boolean(pageDOM && savedDOMSnapshot && JSON.stringify(pageDOM) !== savedDOMSnapshot);

  useEffect(() => {
    selectedWorkIdRef.current = selectedWorkId;
  }, [selectedWorkId]);
  useEffect(() => {
    selectedPageIdRef.current = selectedPageId;
  }, [selectedPageId]);
  useEffect(() => {
    reviewOnlyRef.current = reviewOnly;
  }, [reviewOnly]);
  useEffect(() => {
    isDirtyRef.current = isDirty;
  }, [isDirty]);

  useEffect(() => {
    if (!exportMenuOpen) return;
    const onDocClick = () => setExportMenuOpen(false);
    window.addEventListener("click", onDocClick);
    return () => window.removeEventListener("click", onDocClick);
  }, [exportMenuOpen]);

  const pushToast = useCallback((kind: ToastItem["kind"], text: string) => {
    const id = toastIdRef.current++;
    setToasts((prev) => [...prev.slice(-2), { id, kind, text }]);
    window.setTimeout(() => {
      setToasts((prev) => prev.filter((t) => t.id !== id));
    }, 3800);
  }, []);

  const bumpPageVersions = useCallback((pageIds: number[]) => {
    if (pageIds.length === 0) return;
    const stamp = Date.now();
    setPageVersions((prev) => {
      const next = { ...prev };
      for (const id of pageIds) {
        if (id > 0) next[id] = stamp;
      }
      return next;
    });
  }, []);

  const authHeaders = useCallback(
    (json = true): HeadersInit => {
      const h: Record<string, string> = {};
      if (json) h["Content-Type"] = "application/json";
      if (token) h["X-Prism-Token"] = token;
      return h;
    },
    [token]
  );

  const handleSaveToken = useCallback((next: string) => {
    setToken(next);
    try {
      if (next.trim()) {
        localStorage.setItem(TOKEN_STORAGE_KEY, next.trim());
      } else {
        localStorage.removeItem(TOKEN_STORAGE_KEY);
      }
    } catch {
      // ignore
    }
  }, []);

  const fetchHealth = useCallback(async () => {
    try {
      const res = await fetch("/api/v1/health");
      if (res.ok) {
        const h = (await res.json()) as HealthResponse;
        setHealth(h);
        if (h.default_target_lang) {
          setTargetLang((prev) => prev || h.default_target_lang);
        }
      }
    } catch {
      // backend starting
    }
  }, []);

  const checkAuth = useCallback(async () => {
    try {
      const res = await fetch("/api/v1/admin/auth", { headers: authHeaders(false) });
      setAuthAuthorized(res.ok);
    } catch {
      setAuthAuthorized(false);
    }
  }, [authHeaders]);

  const fetchWorks = useCallback(async (): Promise<WorkItem[]> => {
    try {
      const res = await fetch("/api/v1/works");
      if (res.ok) {
        const data = await res.json();
        const raw = Array.isArray(data) ? data : data?.works;
        const safe = Array.isArray(raw) ? (raw as WorkItem[]) : [];
        setWorks(safe);
        return safe;
      }
    } catch {
      // ignore
    }
    return [];
  }, []);

  // Decoupled from selectedPageId so switching pages NEVER refetches page list or personas
  const fetchPages = useCallback(async (workId: number, revOnly: boolean, preferredPageId?: number) => {
    if (!workId) {
      setPages([]);
      setSelectedPageId(0);
      setPageDOM(null);
      setSavedDOMSnapshot("");
      return;
    }
    const qs = new URLSearchParams();
    qs.set("work_id", String(workId));
    if (revOnly) qs.set("needs_review", "true");
    try {
      const res = await fetch(`/api/v1/pages?${qs.toString()}`);
      if (res.ok) {
        const data = await res.json();
        const raw = Array.isArray(data) ? data : data?.pages;
        const safe = Array.isArray(raw) ? (raw as PageSummary[]) : [];
        setPages(safe);
        const curSel = preferredPageId && preferredPageId > 0 ? preferredPageId : selectedPageIdRef.current;
        if (safe.length > 0) {
          if (curSel > 0 && safe.some((p) => p.id === curSel)) {
            if (preferredPageId && preferredPageId > 0) setSelectedPageId(preferredPageId);
          } else {
            setSelectedPageId(safe[0].id);
          }
        } else {
          setSelectedPageId(0);
          setPageDOM(null);
          setSavedDOMSnapshot("");
        }
      }
    } catch {
      // ignore
    }
  }, []);

  const fetchPageDetail = useCallback(async (pageId: number, preserveSelection = false) => {
    if (!pageId) return;
    try {
      const res = await fetch(`/api/v1/pages/${pageId}/dom`);
      if (res.ok) {
        const payload = await res.json();
        const data = (payload?.dom ? payload.dom : payload) as PageDOM;
        setPageDOM(data);
        setSavedDOMSnapshot(JSON.stringify(data));
        if (!preserveSelection) {
          setSelectedNodeIdx(0);
        }
      }
    } catch {
      // ignore
    }
  }, []);

  const fetchWorkPersonas = useCallback(async (workId: number) => {
    if (!workId) return;
    try {
      const res = await fetch(`/api/v1/works/${workId}/personas`);
      if (res.ok) {
        const data = await res.json();
        setPersonas(data.characters || []);
        setRelations(data.relations || []);
        setGlossary(data.glossary || []);
      }
    } catch {
      // ignore
    }
  }, []);

  // Real-time SSE job synchronization (replaces broken 900ms interval polling!)
  const { jobs, activeJob, latestJob, connectionState, upsertOptimisticJob } = useJobStream({
    onUnitProgress: (job, newlyDonePageIds) => {
      bumpPageVersions(newlyDonePageIds);
      void fetchWorks();
      if (job.work_id > 0 && selectedWorkIdRef.current === job.work_id) {
        void fetchPages(job.work_id, reviewOnlyRef.current);
        void fetchWorkPersonas(job.work_id);
        // If the user is currently viewing one of the newly finished pages without unsaved edits,
        // refresh its DOM silently so the translated overlay appears seamlessly.
        if (
          selectedPageIdRef.current > 0 &&
          newlyDonePageIds.includes(selectedPageIdRef.current) &&
          !isDirtyRef.current
        ) {
          void fetchPageDetail(selectedPageIdRef.current, true);
        }
      }
    },
    onJobTerminal: (job) => {
      bumpPageVersions(job.page_ids || []);
      void fetchWorks();
      if (job.work_id > 0 && selectedWorkIdRef.current === job.work_id) {
        void fetchPages(job.work_id, reviewOnlyRef.current);
        void fetchWorkPersonas(job.work_id);
        if (selectedPageIdRef.current > 0 && !isDirtyRef.current) {
          void fetchPageDetail(selectedPageIdRef.current, true);
        }
      }
      if (job.status === "completed") {
        pushToast("ok", `《${job.work_title}》已完成 (${job.page_ids?.length || 0} 页)`);
      } else if (job.status === "failed") {
        pushToast("err", `《${job.work_title}》失败：${job.error || "请打开任务观测台查看日志"}`);
      } else if (job.status === "canceled") {
        pushToast("info", `《${job.work_title}》已中止，已完成页面已保留`);
      }
    },
  });

  useEffect(() => {
    void fetchHealth();
    void fetchWorks();
  }, [fetchHealth, fetchWorks]);

  useEffect(() => {
    void checkAuth();
  }, [checkAuth]);

  useEffect(() => {
    if (selectedWorkId > 0) {
      void fetchPages(selectedWorkId, reviewOnly);
      void fetchWorkPersonas(selectedWorkId);
    }
  }, [selectedWorkId, reviewOnly, fetchPages, fetchWorkPersonas]);

  useEffect(() => {
    if (selectedPageId > 0) {
      void fetchPageDetail(selectedPageId);
    }
  }, [selectedPageId, fetchPageDetail]);

  // Global window drag-and-drop -> Unified ImportModal
  useEffect(() => {
    const onDragEnter = (e: DragEvent) => {
      if (!e.dataTransfer?.types?.includes("Files")) return;
      e.preventDefault();
      dragCounterRef.current += 1;
      setGlobalDragging(true);
    };
    const onDragOver = (e: DragEvent) => {
      if (!e.dataTransfer?.types?.includes("Files")) return;
      e.preventDefault();
    };
    const onDragLeave = (e: DragEvent) => {
      if (!e.dataTransfer?.types?.includes("Files")) return;
      e.preventDefault();
      dragCounterRef.current = Math.max(0, dragCounterRef.current - 1);
      if (dragCounterRef.current === 0) setGlobalDragging(false);
    };
    const onDrop = (e: DragEvent) => {
      if (!e.dataTransfer?.types?.includes("Files")) return;
      e.preventDefault();
      dragCounterRef.current = 0;
      setGlobalDragging(false);
      void extractFilesFromDataTransfer(e.dataTransfer).then(({ files: extracted, folderName }) => {
        if (extracted.length === 0) {
          pushToast("err", "拖入的内容中没有找到支持的漫画图片或 CBZ/ZIP 归档");
          return;
        }
        setDroppedFiles(extracted);
        setDroppedFolderName(folderName);
        setImportInitialTab("local");
        setImportOpen(true);
      });
    };
    window.addEventListener("dragenter", onDragEnter);
    window.addEventListener("dragover", onDragOver);
    window.addEventListener("dragleave", onDragLeave);
    window.addEventListener("drop", onDrop);
    return () => {
      window.removeEventListener("dragenter", onDragEnter);
      window.removeEventListener("dragover", onDragOver);
      window.removeEventListener("dragleave", onDragLeave);
      window.removeEventListener("drop", onDrop);
    };
  }, [pushToast]);

  const currentPagePos = pages.findIndex((p) => p.id === selectedPageId);

  const goPrevPage = useCallback(() => {
    if (currentPagePos > 0) setSelectedPageId(pages[currentPagePos - 1].id);
  }, [currentPagePos, pages]);

  const goNextPage = useCallback(() => {
    if (currentPagePos >= 0 && currentPagePos < pages.length - 1) {
      setSelectedPageId(pages[currentPagePos + 1].id);
    }
  }, [currentPagePos, pages]);

  // Keyboard shortcuts
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === "Escape") {
        if (shortcutsOpen) return setShortcutsOpen(false);
        if (jobsDrawerOpen) return setJobsDrawerOpen(false);
        if (importOpen) return setImportOpen(false);
        if (settingsOpen) return setSettingsOpen(false);
        if (toolMode === "draw") return setToolMode("select");
        if (zenMode) return setZenMode(false);
        return;
      }
      if (isEditableElement(e.target) || settingsOpen || importOpen || jobsDrawerOpen) return;
      if (appView !== "reader") return;

      if (e.code === "Space") {
        e.preventDefault();
        setPeekingRaw(true);
      } else if (e.key === "ArrowLeft") {
        e.preventDefault();
        goPrevPage();
      } else if (e.key === "ArrowRight") {
        e.preventDefault();
        goNextPage();
      } else if (e.key === "[") {
        setSelectedNodeIdx((i) => Math.max(0, i - 1));
      } else if (e.key === "]") {
        setSelectedNodeIdx((i) => Math.min((pageDOM?.nodes?.length || 1) - 1, i + 1));
      } else if (e.key === "o" || e.key === "O") {
        setShowOverlay((v) => !v);
      } else if (e.key === "f" || e.key === "F") {
        setZenMode((v) => !v);
      } else if (e.key === "v" || e.key === "V") {
        setToolMode("select");
      } else if (e.key === "a" || e.key === "A") {
        setToolMode("draw");
        setShowOverlay(true);
      } else if (e.key === "h" || e.key === "H") {
        setToolMode("pan");
      } else if (e.key === "1") {
        setViewMode("composite");
      } else if (e.key === "2") {
        setViewMode("split");
      } else if (e.key === "3") {
        setViewMode("side-by-side");
      } else if (e.key === "4") {
        setViewMode("raw");
      } else if (e.key === "?") {
        setShortcutsOpen((v) => !v);
      }
    };
    const onKeyUp = (e: KeyboardEvent) => {
      if (e.code === "Space") setPeekingRaw(false);
    };
    window.addEventListener("keydown", onKeyDown);
    window.addEventListener("keyup", onKeyUp);
    return () => {
      window.removeEventListener("keydown", onKeyDown);
      window.removeEventListener("keyup", onKeyUp);
    };
  }, [
    appView,
    goNextPage,
    goPrevPage,
    importOpen,
    jobsDrawerOpen,
    pageDOM?.nodes?.length,
    settingsOpen,
    shortcutsOpen,
    toolMode,
    zenMode,
  ]);

  // ==================== Navigation & Bookshelf Actions ====================

  const handleOpenImport = (tab: ImportModalTab = "local") => {
    setDroppedFiles([]);
    setDroppedFolderName("");
    setImportInitialTab(tab);
    setImportOpen(true);
  };

  const handleOpenWork = (workId: number, pageId?: number) => {
    setSelectedWorkId(workId);
    setReviewOnly(false);
    setAppView("reader");
    if (pageId && pageId > 0) {
      setSelectedPageId(pageId);
      void fetchPages(workId, false, pageId);
    } else if (workId !== selectedWorkId) {
      setSelectedPageId(0);
    }
  };

  const handleRenameWork = async (workId: number, title: string) => {
    try {
      const res = await fetch(`/api/v1/works/${workId}`, {
        method: "PATCH",
        headers: authHeaders(true),
        body: JSON.stringify({ title }),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        pushToast("err", data.error || `重命名失败: HTTP ${res.status}`);
        return;
      }
      await fetchWorks();
      pushToast("ok", `已重命名为《${title}》`);
    } catch (err) {
      pushToast("err", String(err));
    }
  };

  const handleDeleteWork = async (workId: number) => {
    try {
      const res = await fetch(`/api/v1/works/${workId}`, {
        method: "DELETE",
        headers: authHeaders(false),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        pushToast("err", data.error || `删除失败: HTTP ${res.status}`);
        return;
      }
      const nextWorks = await fetchWorks();
      if (selectedWorkId === workId) {
        setSelectedWorkId(nextWorks[0]?.id || 0);
        setSelectedPageId(0);
        setPageDOM(null);
        setSavedDOMSnapshot("");
        setAppView("bookshelf");
      }
      pushToast("info", "已删除该作品");
    } catch (err) {
      pushToast("err", String(err));
    }
  };

  const handleDeletePage = async (pageId: number) => {
    try {
      const res = await fetch(`/api/v1/pages/${pageId}`, {
        method: "DELETE",
        headers: authHeaders(false),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        pushToast("err", data.error || `删除页面失败: HTTP ${res.status}`);
        return;
      }
      await fetchWorks();
      if (selectedWorkId > 0) {
        await fetchPages(selectedWorkId, reviewOnly);
      }
      pushToast("info", "已删除该页面");
    } catch (err) {
      pushToast("err", String(err));
    }
  };

  const handleCancelJob = async (jobId: string) => {
    try {
      const res = await fetch(`/api/v1/jobs/${jobId}/cancel`, {
        method: "POST",
        headers: authHeaders(false),
      });
      if (res.ok) {
        const data = await res.json();
        if (data.job) upsertOptimisticJob(data.job as TranslationJob);
        pushToast("info", "正在中止当前任务...");
      }
    } catch (err) {
      pushToast("err", String(err));
    }
  };

  // ==================== Interactive Canvas Node Operations ====================

  const updateNodeAt = useCallback((idx: number, mutator: (n: TextNode) => TextNode) => {
    setPageDOM((prev) => {
      if (!prev) return prev;
      const nodes = [...(prev.nodes || [])];
      if (!nodes[idx]) return prev;
      nodes[idx] = mutator(nodes[idx]);
      return { ...prev, nodes };
    });
  }, []);

  const handleAddManualBox = useCallback(
    (bbox: [number, number, number, number]) => {
      if (!pageDOM) return;
      const [bx, by, bw, bh] = bbox;
      const orient: "vertical" | "horizontal" = bh > bw * 1.15 ? "vertical" : "horizontal";
      const existing = pageDOM.nodes || [];
      const newNode: TextNode = {
        id: `manual_${Date.now().toString(36)}`,
        reading_order: existing.length,
        track: "primary",
        bbox: [bx, by, bw, bh],
        polygon: [],
        source_lines: [],
        source_quadrilaterals: [],
        detector_quadrilaterals: [],
        source_readings: [],
        bubble_polygon: [],
        spine_points: [],
        bubble_kind: "speech_oval",
        fusion_mode: "clean_interior",
        restoration_path: "lama_masked",
        speaker_cluster_id: "",
        speaker_appearance_b64: "",
        source_text: "",
        ocr_text: "",
        recognition_pending: false,
        ruby_pairs: [],
        target_text: "",
        target_segments: [],
        target_ruby_pairs: [],
        char_budget_min: 1,
        char_budget_max: Math.max(8, Math.round((bw * bh) / 360)),
        style: {
          orientation: orient,
          font_category: "gothic",
          stroke_width_px: 2,
          stroke_modulation: 0.15,
          tremor_amplitude: 0,
          slant_deg: 0,
          fg_color_rgba: [15, 15, 18, 255],
          outline_color_rgba: [255, 255, 255, 255],
          outline_width_px: 1.5,
          blend_alpha: 1,
          blend_mode: "normal",
          ink_density_orig: 0.12,
          hollow_mode: "solid",
          weight_scale: 1,
          source_font_size_px: Math.max(14, Math.min(36, Math.round(Math.min(bw, bh) * 0.24))),
        },
        layout: {
          font_size: 20,
          line_spacing: 1.15,
          char_spacing: 0,
          lines: [],
          silhouette_score: 1,
          ink_density_rendered: 0,
        },
        patches: {
          roi: [0, 0, 0, 0],
          clean_z0_png_b64: "",
          stroke_alpha_png_b64: "",
          source_observed_ink_png_b64: "",
          source_domain_png_b64: "",
          refined_stroke_png_b64: "",
          inpaint_unknown_png_b64: "",
          inferred_background_png_b64: "",
          boundary_opacity_png_b64: "",
          z2_occluder_mask_png_b64: "",
          shading_map_png_b64: "",
          exemplar_patch_png_b64: "",
          rendered_z1_png_b64: "",
          render_fingerprint: "",
        },
        uncertainty: {
          score: 0,
          ocr_entropy: 0,
          occlusion_ambiguity: 0,
          restoration_residual: 0,
          source_ink_uncovered_ratio: null,
          source_ink_residual_ratio: null,
          automatic_repair_pixels: 0,
          needs_review: true,
          reasons: ["manual_box"],
        },
      };
      const nextNodes = [...existing, newNode];
      setPageDOM({ ...pageDOM, nodes: nextNodes });
      setSelectedNodeIdx(nextNodes.length - 1);
      setShowOverlay(true);
      setRightOpen(true);
      pushToast("info", "已新增手动文本框，可点击「AI 识图翻译」或输入译文后重排");
    },
    [pageDOM, pushToast]
  );

  const handleMoveResizeNode = useCallback(
    (idx: number, bbox: [number, number, number, number]) => {
      updateNodeAt(idx, (n) => ({
        ...n,
        bbox,
        bubble_polygon: [],
      }));
    },
    [updateNodeAt]
  );

  const handleDeleteNode = useCallback(
    (idx: number) => {
      setPageDOM((prev) => {
        if (!prev) return prev;
        const nodes = (prev.nodes || [])
          .filter((_, i) => i !== idx)
          .map((n, i) => ({ ...n, reading_order: i }));
        setSelectedNodeIdx(Math.max(0, Math.min(idx, nodes.length - 1)));
        return { ...prev, nodes };
      });
      pushToast("info", "已移除文本框，点击「实时重排」即可还原原画");
    },
    [pushToast]
  );

  const handleTranslateSingleNode = async (idx: number) => {
    if (!pageDOM || !selectedPageId) return;
    const node = (pageDOM.nodes || [])[idx];
    if (!node) return;
    setTranslatingNode(true);
    try {
      const res = await fetch(`/api/v1/pages/${selectedPageId}/translate-box`, {
        method: "POST",
        headers: authHeaders(true),
        body: JSON.stringify({
          bbox: node.bbox,
          orientation: node.style?.orientation || "vertical",
          target_lang: targetLang || "zh-CN",
        }),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        pushToast("err", data.error || `单框识图失败: HTTP ${res.status}`);
        if (res.status === 412 || res.status === 401) setSettingsOpen(true);
        return;
      }
      if (!data.is_text || (!data.target_text && !data.source_text)) {
        pushToast("info", "框内未识别到有效文字，可直接手动输入译文");
        return;
      }
      updateNodeAt(idx, (n) => ({
        ...n,
        source_text: data.source_text || n.source_text,
        target_text: data.target_text || n.target_text,
        target_segments: Array.isArray(data.target_segments) ? data.target_segments : [],
      }));
      pushToast("ok", "单框识别翻译完成，点击「实时重排」即可嵌字");
    } catch (err) {
      pushToast("err", String(err));
    } finally {
      setTranslatingNode(false);
    }
  };

  const handleRevertChanges = () => {
    if (!savedDOMSnapshot) return;
    try {
      setPageDOM(JSON.parse(savedDOMSnapshot) as PageDOM);
      pushToast("info", "已还原未保存改动");
    } catch {
      // ignore
    }
  };

  const handleRerender = async (markReviewed = false) => {
    if (!pageDOM || !selectedPageId) return;
    setBusy(true);
    try {
      const res = await fetch(`/api/v1/pages/${selectedPageId}/rerender`, {
        method: "POST",
        headers: authHeaders(true),
        body: JSON.stringify({ dom: pageDOM, target_lang: targetLang, mark_reviewed: markReviewed }),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        pushToast("err", data.error || `重排失败: HTTP ${res.status}`);
        if (res.status === 401) setSettingsOpen(true);
        return;
      }
      setPageDOM(data.dom);
      setSavedDOMSnapshot(JSON.stringify(data.dom));
      bumpPageVersions([selectedPageId]);
      await fetchWorks();
      if (selectedWorkId > 0) await fetchPages(selectedWorkId, reviewOnly);
      pushToast(
        "ok",
        markReviewed
          ? "已标记审校通过"
          : `重排完成 (${Math.round(data.dom?.metrics?.render_ms || 0)}ms · L∞=${data.dom?.metrics?.unmasked_linf ?? 0})`
      );
    } catch (err) {
      pushToast("err", String(err));
    } finally {
      setBusy(false);
    }
  };

  const handleRetranslatePage = async () => {
    if (!selectedPageId) return;
    setBusy(true);
    try {
      const res = await fetch(`/api/v1/pages/${selectedPageId}/translate`, {
        method: "POST",
        headers: authHeaders(true),
        body: JSON.stringify({ target_lang: targetLang }),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        pushToast("err", data.error || `AI 重译失败: HTTP ${res.status}`);
        if (res.status === 412 || res.status === 401) setSettingsOpen(true);
        return;
      }
      setPageDOM(data.dom);
      setSavedDOMSnapshot(JSON.stringify(data.dom));
      bumpPageVersions([selectedPageId]);
      await fetchWorks();
      if (selectedWorkId > 0) await fetchPages(selectedWorkId, reviewOnly);
      pushToast("ok", "本页 AI 重译完成");
    } catch (err) {
      pushToast("err", String(err));
    } finally {
      setBusy(false);
    }
  };

  const handleAddGlossary = async (src: string, tgt: string, ruby: string): Promise<boolean> => {
    if (!selectedWorkId) return false;
    try {
      const res = await fetch(`/api/v1/works/${selectedWorkId}/glossary`, {
        method: "POST",
        headers: authHeaders(true),
        body: JSON.stringify({ source_term: src, target_term: tgt, ruby_override: ruby, notes: "" }),
      });
      const data = await parseJsonSafe(res);
      if (!res.ok) {
        pushToast("err", data.error || "保存术语失败");
        return false;
      }
      await fetchWorkPersonas(selectedWorkId);
      pushToast("ok", `已加入术语「${src} → ${tgt}」`);
      return true;
    } catch (err) {
      pushToast("err", String(err));
      return false;
    }
  };

  const handleSavePersona = async (persona: CharacterPersona) => {
    if (!selectedWorkId) return;
    try {
      const res = await fetch(`/api/v1/works/${selectedWorkId}/characters`, {
        method: "POST",
        headers: authHeaders(true),
        body: JSON.stringify(persona),
      });
      if (!res.ok) {
        const data = await parseJsonSafe(res);
        pushToast("err", data.error || "保存角色设定失败");
        return;
      }
      await fetchWorkPersonas(selectedWorkId);
      pushToast("ok", `已保存角色「${persona.name_target || persona.cluster_key}」`);
    } catch (err) {
      pushToast("err", String(err));
    }
  };

  const handleSaveRelation = async (
    fromId: number,
    toId: number,
    honorific: string,
    reg: string
  ): Promise<boolean> => {
    if (!selectedWorkId) return false;
    try {
      const res = await fetch(`/api/v1/works/${selectedWorkId}/relations`, {
        method: "POST",
        headers: authHeaders(true),
        body: JSON.stringify({
          from_char_id: fromId,
          to_char_id: toId,
          honorific_target: honorific,
          register_note: reg,
        }),
      });
      if (!res.ok) {
        const data = await parseJsonSafe(res);
        pushToast("err", data.error || "保存称谓关系失败");
        return false;
      }
      await fetchWorkPersonas(selectedWorkId);
      pushToast("ok", "已绑定称谓关系");
      return true;
    } catch (err) {
      pushToast("err", String(err));
      return false;
    }
  };

  const handleSettingsSaved = (resp: RuntimeSettingsResponse) => {
    if (resp.settings?.target_lang) setTargetLang(resp.settings.target_lang);
    void fetchHealth();
    void checkAuth();
    pushToast("ok", "运行与模型设置已生效");
  };

  const handleCopyText = async (text: string) => {
    if (!text) return;
    try {
      await navigator.clipboard.writeText(text);
      pushToast("info", "已复制到剪贴板");
    } catch {
      pushToast("err", "浏览器拒绝写入剪贴板");
    }
  };

  const llmReady = Boolean(health?.llm_configured);
  const currentWork = works.find((w) => w.id === selectedWorkId) || null;
  const pageCounterLabel =
    pages.length > 0 && currentPagePos >= 0 ? `${reviewOnly ? "待审 " : ""}${currentPagePos + 1} / ${pages.length}` : "";
  const selectedPageCacheKey = selectedPageId > 0 ? pageVersions[selectedPageId] || 1 : 1;

  const effectiveLeftOpen = !zenMode && leftOpen;
  const effectiveRightOpen = !zenMode && rightOpen;

  const runningTotal = activeJob ? Math.max(1, activeJob.total_units || 1) : 1;
  const runningPct = activeJob
    ? Math.min(100, Math.round((activeJob.completed_units / runningTotal) * 100))
    : 0;
  const hasRecentFailure = !activeJob && latestJob?.status === "failed";

  return (
    <div
      className={`studio-shell view-${appView} ${zenMode ? "zen-mode" : ""}`}
      onClickCapture={playControlImpact}
      onFocusCapture={playControlFocus}
    >
      {!zenMode && (
        <header className="studio-topbar">
          {/* Zone 1: Brand + Clean 2-Workspace Switch */}
          <div className="topbar-left">
            <button
              type="button"
              className="brand-mark brand-btn"
              onClick={() => setAppView("bookshelf")}
              title="返回书架"
            >
              <IconBrandMark size={28} />
              <span className="brand-wordmark">Prism-T</span>
              <span className="brand-manga-stamp">漫画工坊</span>
            </button>

            <div className="segmented-control" role="group" aria-label="主视图">
              <button
                type="button"
                aria-pressed={appView === "bookshelf"}
                className={`seg-btn ${appView === "bookshelf" ? "active" : ""}`}
                onClick={() => setAppView("bookshelf")}
              >
                <IconBookshelf size={13} /> 书架
              </button>
              <button
                type="button"
                aria-pressed={appView === "reader"}
                className={`seg-btn ${appView === "reader" ? "active" : ""}`}
                onClick={() => {
                  if (selectedWorkId === 0 && works.length > 0) {
                    setSelectedWorkId(works[0].id);
                  }
                  setAppView("reader");
                }}
              >
                <IconStudio size={13} /> 精修台
              </button>
            </div>
          </div>

          {/* Zone 2: Calm Contextual Title (Reader only) */}
          <div className="topbar-center">
            {appView === "reader" && currentWork && (
              <div className="topbar-context mono" title={currentWork.title}>
                <span className="topbar-work-name">{currentWork.title}</span>
                {pageCounterLabel && <span className="topbar-page-num">{pageCounterLabel}</span>}
              </div>
            )}
          </div>

          {/* Zone 3: Focused Actions (Task Pill · Import · Export▾ · System/Settings) */}
          <div className="topbar-right">
            <button
              type="button"
              className={`task-pill mono ${activeJob ? "is-running" : hasRecentFailure ? "is-failed" : ""}`}
              onClick={() => setJobsDrawerOpen(true)}
              title="打开实时任务观测面板"
            >
              <IconActivity size={13} />
              {activeJob ? (
                <>
                  <span>
                    {stageShortLabel(activeJob.current_stage)} {activeJob.completed_units}/
                    {activeJob.total_units || "?"}
                  </span>
                  <span className="task-pill-bar">
                    <span style={{ width: `${runningPct}%` }} />
                  </span>
                </>
              ) : hasRecentFailure ? (
                <span>任务失败</span>
              ) : (
                <span>任务{jobs.length > 0 ? ` (${jobs.length})` : ""}</span>
              )}
            </button>

            {appView === "reader" && <button
              type="button"
              className="btn btn-sm primary"
              onClick={() => handleOpenImport("local")}
            >
              <IconPlus size={13} /> 导入
            </button>}

            {appView === "reader" && selectedPageId > 0 && (
              <div className="export-dropdown-wrap">
                <button
                  type="button"
                  className="btn btn-sm"
                  onClick={(e) => {
                    e.stopPropagation();
                    setExportMenuOpen((v) => !v);
                  }}
                >
                  <IconDownload size={13} /> 导出 <IconChevronDown size={12} />
                </button>
                {exportMenuOpen && (
                  <div className="dropdown-menu dropdown-right" onClick={(e) => e.stopPropagation()}>
                    <a
                      className="dropdown-item"
                      href={`/api/v1/pages/${selectedPageId}/composite?download=1&v=${selectedPageCacheKey}`}
                      download
                      onClick={() => setExportMenuOpen(false)}
                    >
                      <IconDownload size={13} /> 当前页成品 PNG
                    </a>
                    <a
                      className="dropdown-item"
                      href={`/api/v1/pages/${selectedPageId}/export/psd`}
                      download
                      onClick={() => setExportMenuOpen(false)}
                    >
                      <IconDownload size={13} /> 当前页分层 PSD
                    </a>
                    {selectedWorkId > 0 && (
                      <a
                        className="dropdown-item"
                        href={`/api/v1/works/${selectedWorkId}/export/cbz`}
                        download
                        onClick={() => setExportMenuOpen(false)}
                      >
                        <IconDownload size={13} /> 整本归档 CBZ
                      </a>
                    )}
                  </div>
                )}
              </div>
            )}

            {appView === "reader" && (
              <div className="panel-toggle-group">
                <button
                  type="button"
                  className={`btn btn-sm icon-only ${leftOpen ? "is-on" : ""}`}
                  onClick={() => {
                    if (window.matchMedia("(max-width: 760px)").matches) setRightOpen(false);
                    setLeftOpen((v) => !v);
                  }}
                  title="切换左侧页栏"
                >
                  <IconPanelLeft size={14} />
                </button>
                <button
                  type="button"
                  className={`btn btn-sm icon-only ${rightOpen ? "is-on" : ""}`}
                  onClick={() => {
                    if (window.matchMedia("(max-width: 760px)").matches) setLeftOpen(false);
                    setRightOpen((v) => !v);
                  }}
                  title="切换右侧精修栏"
                >
                  <IconPanelRight size={14} />
                </button>
                <button
                  type="button"
                  className="btn btn-sm icon-only"
                  onClick={() => setShortcutsOpen(true)}
                  title="快捷键 (?)"
                >
                  <IconHelp size={14} />
                </button>
              </div>
            )}

            <button
              type="button"
              className={`system-pill mono ${!health?.engine_connected ? "err" : !llmReady ? "warn" : ""}`}
              onClick={() => setSettingsOpen(true)}
              title="引擎、硬件与模型设置"
            >
              <span
                className={`dot ${!health?.engine_connected ? "err" : llmReady ? "ok" : "warn"}`}
              />
              <span className="system-pill-text">{compactSystemLabel(health)}</span>
              <IconSettings size={13} />
            </button>
          </div>
        </header>
      )}

      {appView === "bookshelf" ? (
        <BookshelfView
          works={works}
          jobs={jobs}
          pageVersions={pageVersions}
          onOpenWork={handleOpenWork}
          onRenameWork={handleRenameWork}
          onDeleteWork={handleDeleteWork}
          onOpenImport={handleOpenImport}
          onOpenJobMonitor={() => setJobsDrawerOpen(true)}
        />
      ) : (
        <div
          className="studio-body"
          style={{
            gridTemplateColumns: `${effectiveLeftOpen ? "232px" : "0px"} minmax(0, 1fr) ${
              effectiveRightOpen ? "344px" : "0px"
            }`,
          }}
        >
          {effectiveLeftOpen ? (
            <PageFilmstrip
              works={works}
              selectedWorkId={selectedWorkId}
              onSelectWork={(id) => {
                setSelectedWorkId(id);
                setSelectedPageId(0);
              }}
              onBackToShelf={() => setAppView("bookshelf")}
              pages={pages}
              selectedPageId={selectedPageId}
              onSelectPage={(id) => {
                setSelectedPageId(id);
                if (window.matchMedia("(max-width: 760px)").matches) setLeftOpen(false);
              }}
              onDeletePage={handleDeletePage}
              reviewOnly={reviewOnly}
              onToggleReviewOnly={setReviewOnly}
              pageVersions={pageVersions}
              onOpenImport={() => handleOpenImport("local")}
            />
          ) : (
            <div />
          )}

          <CanvasStage
            pageId={selectedPageId}
            pageDOM={pageDOM}
            cacheBust={selectedPageCacheKey}
            viewMode={viewMode}
            onChangeViewMode={setViewMode}
            toolMode={toolMode}
            onChangeToolMode={(next) => {
              setToolMode(next);
              if (next === "draw") setShowOverlay(true);
            }}
            showOverlay={showOverlay}
            onToggleOverlay={() => setShowOverlay((v) => !v)}
            peekingRaw={peekingRaw}
            selectedNodeIdx={selectedNodeIdx}
            onSelectNode={(idx) => {
              setSelectedNodeIdx(idx);
              if (!zenMode && !rightOpen) setRightOpen(true);
            }}
            onAddManualBox={handleAddManualBox}
            onMoveResizeNode={handleMoveResizeNode}
            zenMode={zenMode}
            onToggleZen={() => setZenMode((v) => !v)}
            canPrevPage={currentPagePos > 0}
            canNextPage={currentPagePos >= 0 && currentPagePos < pages.length - 1}
            pageCounterLabel={pageCounterLabel}
            onPrevPage={goPrevPage}
            onNextPage={goNextPage}
            onOpenUpload={() => handleOpenImport("local")}
          />

          {effectiveRightOpen ? (
            <InspectorPanel
              pageDOM={pageDOM}
              selectedNodeIdx={selectedNodeIdx}
              onSelectNode={setSelectedNodeIdx}
              onUpdateNodeAt={updateNodeAt}
              onDeleteNode={handleDeleteNode}
              onTranslateSingleNode={handleTranslateSingleNode}
              onStartDrawBox={() => {
                setToolMode("draw");
                setShowOverlay(true);
                if (viewMode === "split") setViewMode("composite");
              }}
              translatingNode={translatingNode}
              isDirty={isDirty}
              onRevertChanges={handleRevertChanges}
              busy={busy}
              onRerender={handleRerender}
              onRetranslatePage={handleRetranslatePage}
              selectedWorkId={selectedWorkId}
              glossary={glossary}
              personas={personas}
              relations={relations}
              onAddGlossary={handleAddGlossary}
              onSavePersona={handleSavePersona}
              onChangePersonaDraft={(idx, next) =>
                setPersonas((prev) => prev.map((p, i) => (i === idx ? next : p)))
              }
              onSaveRelation={handleSaveRelation}
              onCopyText={handleCopyText}
            />
          ) : (
            <div />
          )}
        </div>
      )}

      {globalDragging && (
        <div className="global-drop-overlay">
          <div className="global-drop-box">
            <IconBrandMark size={40} />
            <div style={{ fontSize: 22, fontWeight: 900, fontStyle: "italic" }}>
              松开鼠标 · 立即导入漫画！
            </div>
            <div className="mono" style={{ fontSize: 12, color: "var(--zinc-note)" }}>
              支持整个文件夹、多张 PNG / JPG / WebP / AVIF 或 .cbz / .zip
            </div>
          </div>
        </div>
      )}

      {shortcutsOpen && (
        <div className="modal-backdrop" onClick={() => setShortcutsOpen(false)}>
          <div className="shortcuts-dialog panel-card" onClick={(e) => e.stopPropagation()}>
            <div className="panel-title">
              <span>快捷键速查</span>
              <button type="button" className="btn btn-sm" onClick={() => setShortcutsOpen(false)}>
                <IconClose size={13} /> 关闭
              </button>
            </div>
            <div className="shortcuts-grid mono">
              <kbd>Space (按住)</kbd>
              <span>瞬看原图，松开返回译图</span>
              <kbd>V / A / H</kbd>
              <span>选框移动 / 框选新增 / 抓手平移</span>
              <kbd>← / →</kbd>
              <span>上一页 / 下一页</span>
              <kbd>[ / ]</kbd>
              <span>上一个 / 下一个文本气泡</span>
              <kbd>1 / 2 / 3 / 4</kbd>
              <span>成品 / 拉帘 / 并排 / 原图</span>
              <kbd>O / F</kbd>
              <span>检测框显示 / 沉浸阅读</span>
              <kbd>Ctrl + 滚轮</kbd>
              <span>画布自由缩放</span>
              <kbd>Ctrl + Enter</kbd>
              <span>译文编辑框内一键实时重排</span>
            </div>
          </div>
        </div>
      )}

      <ImportModal
        open={importOpen}
        initialTab={importInitialTab}
        onClose={() => setImportOpen(false)}
        token={token}
        works={works}
        initialFiles={droppedFiles}
        initialFolderName={droppedFolderName}
        defaultTargetLang={targetLang}
        llmReady={llmReady}
        onJobStarted={(job) => {
          upsertOptimisticJob(job);
          setJobsDrawerOpen(true);
        }}
        onToast={pushToast}
        onRequireSettings={() => setSettingsOpen(true)}
      />

      <JobMonitorDrawer
        open={jobsDrawerOpen}
        onClose={() => setJobsDrawerOpen(false)}
        jobs={jobs}
        connectionState={connectionState}
        onCancelJob={handleCancelJob}
        onOpenWorkPage={handleOpenWork}
        onCopyText={handleCopyText}
      />

      <SettingsModal
        open={settingsOpen}
        onClose={() => setSettingsOpen(false)}
        token={token}
        onChangeToken={handleSaveToken}
        authAuthorized={authAuthorized}
        health={health}
        hasActiveJob={Boolean(activeJob)}
        onSaved={handleSettingsSaved}
      />

      {toasts.length > 0 && (
        <div className="toast-stack" aria-live="polite">
          {toasts.map((t) => (
            <SakugaToastCard key={t.id} toast={t} />
          ))}
        </div>
      )}
    </div>
  );
}
