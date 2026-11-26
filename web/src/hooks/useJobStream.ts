import { useCallback, useEffect, useRef, useState } from "react";
import type { TranslationJob } from "../types";

export type StreamConnectionState = "connecting" | "live" | "reconnecting";

interface UseJobStreamOptions {
  onUnitProgress?: (job: TranslationJob, newlyDonePageIds: number[]) => void;
  onJobTerminal?: (job: TranslationJob) => void;
}

interface JobsEnvelope {
  version?: number;
  jobs?: TranslationJob[];
  active?: TranslationJob | null;
}

/**
 * Single authoritative SSE-backed job state synchronizer (`GET /api/v1/events`).
 * Eliminates interval teardown loops, stale closures, and missed state transitions.
 */
export function useJobStream(options: UseJobStreamOptions) {
  const [jobs, setJobs] = useState<TranslationJob[]>([]);
  const [connectionState, setConnectionState] = useState<StreamConnectionState>("connecting");

  const onUnitProgressRef = useRef(options.onUnitProgress);
  const onJobTerminalRef = useRef(options.onJobTerminal);
  useEffect(() => {
    onUnitProgressRef.current = options.onUnitProgress;
    onJobTerminalRef.current = options.onJobTerminal;
  }, [options.onUnitProgress, options.onJobTerminal]);

  const seenVersionRef = useRef<number>(0);
  const seenPagesByJobRef = useRef<Map<string, Set<number>>>(new Map());
  const seenTerminalRef = useRef<Set<string>>(new Set());
  const initializedRef = useRef<boolean>(false);

  const ingestJobs = useCallback((incoming: TranslationJob[], version?: number) => {
    if (typeof version === "number" && version > 0 && version < seenVersionRef.current) {
      return;
    }
    if (typeof version === "number" && version > seenVersionRef.current) {
      seenVersionRef.current = version;
    }

    const safe = Array.isArray(incoming) ? incoming : [];

    // On the very first snapshot after page load, seed already-finished jobs so we don't fire stale toasts.
    if (!initializedRef.current) {
      initializedRef.current = true;
      for (const j of safe) {
        seenPagesByJobRef.current.set(j.id, new Set(j.page_ids || []));
        if (j.status !== "running") {
          seenTerminalRef.current.add(j.id);
        }
      }
      setJobs(safe);
      return;
    }

    for (const j of safe) {
      let knownPages = seenPagesByJobRef.current.get(j.id);
      if (!knownPages) {
        knownPages = new Set<number>();
        seenPagesByJobRef.current.set(j.id, knownPages);
      }
      const newlyDone: number[] = [];
      for (const pid of j.page_ids || []) {
        if (pid > 0 && !knownPages.has(pid)) {
          knownPages.add(pid);
          newlyDone.push(pid);
        }
      }
      if (newlyDone.length > 0) {
        onUnitProgressRef.current?.(j, newlyDone);
      }

      if (j.status !== "running" && !seenTerminalRef.current.has(j.id)) {
        seenTerminalRef.current.add(j.id);
        onJobTerminalRef.current?.(j);
      }
    }

    setJobs(safe);
  }, []);

  const refreshNow = useCallback(async () => {
    try {
      const res = await fetch("/api/v1/jobs");
      if (!res.ok) return;
      const data = (await res.json()) as JobsEnvelope;
      ingestJobs(data.jobs || [], data.version);
    } catch {
      // backend starting or transient network glitch
    }
  }, [ingestJobs]);

  const upsertOptimisticJob = useCallback((job: TranslationJob) => {
    if (!seenPagesByJobRef.current.has(job.id)) {
      seenPagesByJobRef.current.set(job.id, new Set(job.page_ids || []));
    }
    setJobs((prev) => {
      const filtered = prev.filter((item) => item.id !== job.id);
      return [job, ...filtered];
    });
  }, []);

  useEffect(() => {
    let closed = false;
    let es: EventSource | null = null;
    let fallbackTimer: number | null = null;

    const startFallbackPoll = () => {
      if (fallbackTimer !== null) return;
      fallbackTimer = window.setInterval(() => {
        void refreshNow();
      }, 2500);
    };

    const stopFallbackPoll = () => {
      if (fallbackTimer !== null) {
        window.clearInterval(fallbackTimer);
        fallbackTimer = null;
      }
    };

    const connect = () => {
      if (closed) return;
      setConnectionState((prev) => (prev === "live" ? "reconnecting" : "connecting"));
      try {
        es = new EventSource("/api/v1/events");
      } catch {
        setConnectionState("reconnecting");
        startFallbackPoll();
        return;
      }

      es.onopen = () => {
        if (closed) return;
        setConnectionState("live");
        stopFallbackPoll();
      };

      const handlePayload = (ev: MessageEvent) => {
        if (closed) return;
        setConnectionState("live");
        stopFallbackPoll();
        try {
          const data = JSON.parse(ev.data) as JobsEnvelope;
          ingestJobs(data.jobs || [], data.version);
        } catch {
          // ignore malformed heartbeat
        }
      };

      es.addEventListener("jobs", handlePayload as EventListener);
      es.onmessage = handlePayload;

      es.onerror = () => {
        if (closed) return;
        setConnectionState("reconnecting");
        startFallbackPoll();
      };
    };

    void refreshNow();
    connect();

    return () => {
      closed = true;
      stopFallbackPoll();
      if (es) {
        es.close();
        es = null;
      }
    };
  }, [ingestJobs, refreshNow]);

  const activeJob = jobs.find((j) => j.status === "running") || null;
  const latestJob = activeJob || jobs[0] || null;

  return {
    jobs,
    activeJob,
    latestJob,
    connectionState,
    refreshNow,
    upsertOptimisticJob,
  };
}
