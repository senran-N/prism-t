/**
 * Sakuga VFX Full-Viewport Canvas Engine
 * Procedural cel-shaded anime effects inspired by sakuga-vfx.vercel.app/gallery:
 * - Multi-lobe cel-shaded smoke clouds (#1D1A4A outline, #FFFFFF body, #B8B3FF/#8F8DF7 shadow)
 * - Faceted two-tone shatter shards with gravity & spin
 * - Katakana manga SFX lettering (solid brush, white-outlined pop, Ben-Day halftone skid)
 * - Sakura-pink (#FF5FA8) accent burst wedges, 4-point sparkles, motion arcs & completion checks
 * Automatically disabled under prefers-reduced-motion: reduce, and sleeps at 0% CPU when idle.
 */

const INK = "#1D1A4A";
const WHITE = "#FFFFFF";
const SOFT = "#B8B3FF";
const PRI = "#8F8DF7";
const ACC = "#FF5FA8";

const SFX_FONT_STACK =
  '"Hiragino Kaku Gothic ProN", "Yu Gothic", "Meiryo", "Noto Sans SC", "Microsoft YaHei", system-ui, sans-serif';

interface SmokeLobe {
  ox: number;
  oy: number;
  r: number;
}

interface SmokeParticle {
  kind: "smoke";
  x: number;
  y: number;
  vx: number;
  vy: number;
  scale: number;
  maxScale: number;
  rot: number;
  vrot: number;
  age: number;
  life: number;
  lobes: SmokeLobe[];
}

interface ShardParticle {
  kind: "shard";
  x: number;
  y: number;
  vx: number;
  vy: number;
  size: number;
  rot: number;
  vrot: number;
  age: number;
  life: number;
  tint: string;
}

interface SparkleParticle {
  kind: "sparkle";
  x: number;
  y: number;
  vx: number;
  vy: number;
  size: number;
  rot: number;
  vrot: number;
  age: number;
  life: number;
  color: string;
}

interface WedgeBurstParticle {
  kind: "wedges";
  x: number;
  y: number;
  baseAngle: number;
  spread: number;
  len: number;
  age: number;
  life: number;
  color: string;
}

interface RingParticle {
  kind: "ring";
  x: number;
  y: number;
  rx: number;
  ry: number;
  maxRx: number;
  maxRy: number;
  age: number;
  life: number;
  color: string;
}

interface MotionArcsParticle {
  kind: "arcs";
  leftX: number;
  rightX: number;
  cy: number;
  h: number;
  age: number;
  life: number;
}

interface MangaSfxParticle {
  kind: "sfx";
  text: string;
  x: number;
  y: number;
  vy: number;
  size: number;
  tilt: number;
  style: "solid" | "outlined" | "halftone";
  age: number;
  life: number;
}

interface CheckFlashParticle {
  kind: "check";
  x: number;
  y: number;
  size: number;
  age: number;
  life: number;
}

type FxParticle =
  | SmokeParticle
  | ShardParticle
  | SparkleParticle
  | WedgeBurstParticle
  | RingParticle
  | MotionArcsParticle
  | MangaSfxParticle
  | CheckFlashParticle;

function prefersReducedMotion(): boolean {
  if (typeof window === "undefined" || typeof window.matchMedia !== "function") return true;
  return window.matchMedia("(prefers-reduced-motion: reduce)").matches;
}

function easeOutCubic(t: number): number {
  return 1 - Math.pow(1 - t, 3);
}

function easeOutBack(t: number): number {
  const c1 = 1.9;
  const c3 = c1 + 1;
  return 1 + c3 * Math.pow(t - 1, 3) + c1 * Math.pow(t - 1, 2);
}

class SakugaCanvasEngine {
  private canvas: HTMLCanvasElement | null = null;
  private ctx: CanvasRenderingContext2D | null = null;
  private halftonePattern: CanvasPattern | null = null;
  private particles: FxParticle[] = [];
  private rafId: number | null = null;
  private lastTs = 0;
  private resizeBound = false;

  private ensureCanvas(): CanvasRenderingContext2D | null {
    if (typeof document === "undefined") return null;
    if (!this.canvas || !this.canvas.isConnected) {
      const existing = document.querySelector<HTMLCanvasElement>("canvas.sakuga-fx");
      this.canvas = existing || document.createElement("canvas");
      this.canvas.className = "sakuga-fx";
      this.canvas.setAttribute("aria-hidden", "true");
      if (!existing) {
        document.body.appendChild(this.canvas);
      }
      this.ctx = this.canvas.getContext("2d");
      this.resize();
      if (!this.resizeBound) {
        window.addEventListener("resize", this.resize, { passive: true });
        this.resizeBound = true;
      }
    }
    return this.ctx;
  }

  private resize = () => {
    if (!this.canvas || !this.ctx) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const w = window.innerWidth;
    const h = window.innerHeight;
    this.canvas.width = Math.round(w * dpr);
    this.canvas.height = Math.round(h * dpr);
    this.canvas.style.width = `${w}px`;
    this.canvas.style.height = `${h}px`;
    this.ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    this.halftonePattern = null;
  };

  private getHalftonePattern(ctx: CanvasRenderingContext2D): CanvasPattern | null {
    if (this.halftonePattern) return this.halftonePattern;
    const tile = document.createElement("canvas");
    tile.width = 6;
    tile.height = 6;
    const tctx = tile.getContext("2d");
    if (!tctx) return null;
    tctx.fillStyle = WHITE;
    tctx.fillRect(0, 0, 6, 6);
    tctx.fillStyle = INK;
    tctx.beginPath();
    tctx.arc(1.7, 1.7, 1.35, 0, Math.PI * 2);
    tctx.arc(4.7, 4.7, 1.35, 0, Math.PI * 2);
    tctx.fill();
    this.halftonePattern = ctx.createPattern(tile, "repeat");
    return this.halftonePattern;
  }

  public add(p: FxParticle) {
    if (prefersReducedMotion()) return;
    if (!this.ensureCanvas()) return;
    // Cap particle count to keep rapid clicks silky smooth
    if (this.particles.length > 90) {
      this.particles.splice(0, this.particles.length - 75);
    }
    this.particles.push(p);
    if (this.rafId === null) {
      this.lastTs = performance.now();
      this.rafId = requestAnimationFrame(this.tick);
    }
  }

  private tick = (now: number) => {
    const dt = Math.min(0.05, Math.max(0.004, (now - this.lastTs) / 1000));
    this.lastTs = now;

    const ctx = this.ctx;
    if (!ctx || !this.canvas) {
      this.rafId = null;
      return;
    }

    const w = window.innerWidth;
    const h = window.innerHeight;
    ctx.clearRect(0, 0, w, h);

    const alive: FxParticle[] = [];
    for (const p of this.particles) {
      p.age += dt;
      if (p.age >= p.life) continue;
      this.updateParticle(p, dt);
      this.drawParticle(ctx, p);
      alive.push(p);
    }
    this.particles = alive;

    if (this.particles.length > 0) {
      this.rafId = requestAnimationFrame(this.tick);
    } else {
      ctx.clearRect(0, 0, w, h);
      this.rafId = null;
    }
  };

  private updateParticle(p: FxParticle, dt: number) {
    switch (p.kind) {
      case "smoke": {
        const drag = Math.pow(0.06, dt);
        p.x += p.vx * dt;
        p.y += p.vy * dt;
        p.vx *= drag;
        p.vy *= drag;
        p.vy -= 14 * dt;
        p.rot += p.vrot * dt;
        break;
      }
      case "shard": {
        p.x += p.vx * dt;
        p.y += p.vy * dt;
        p.vy += 420 * dt;
        p.vx *= Math.pow(0.45, dt);
        p.rot += p.vrot * dt;
        break;
      }
      case "sparkle": {
        const drag = Math.pow(0.12, dt);
        p.x += p.vx * dt;
        p.y += p.vy * dt;
        p.vx *= drag;
        p.vy *= drag;
        p.rot += p.vrot * dt;
        break;
      }
      case "sfx": {
        p.y += p.vy * dt;
        p.vy *= Math.pow(0.08, dt);
        break;
      }
      default:
        break;
    }
  }

  private drawParticle(ctx: CanvasRenderingContext2D, p: FxParticle) {
    const t = Math.min(1, p.age / p.life);
    ctx.save();

    switch (p.kind) {
      case "smoke": {
        const grow = t < 0.25 ? easeOutBack(t / 0.25) : 1 + (t - 0.25) * 0.22;
        const alpha = t < 0.58 ? 1 : 1 - easeOutCubic((t - 0.58) / 0.42);
        const s = Math.max(0.05, p.maxScale * grow * (t > 0.7 ? 1 - (t - 0.7) * 0.65 : 1));
        ctx.globalAlpha = Math.max(0, alpha);
        ctx.translate(p.x, p.y);
        ctx.rotate(p.rot);
        ctx.scale(s, s);

        // Pass 1: Thick unified #1D1A4A manga outline
        ctx.fillStyle = INK;
        for (const l of p.lobes) {
          ctx.beginPath();
          ctx.arc(l.ox, l.oy, l.r + 2.4, 0, Math.PI * 2);
          ctx.fill();
        }
        // Pass 2: Cel shadow base (#B8B3FF)
        ctx.fillStyle = SOFT;
        for (const l of p.lobes) {
          ctx.beginPath();
          ctx.arc(l.ox, l.oy, l.r, 0, Math.PI * 2);
          ctx.fill();
        }
        // Pass 3: Bright white upper-left lit puff creating crisp anime cel crescent shadow
        ctx.fillStyle = WHITE;
        for (const l of p.lobes) {
          ctx.beginPath();
          ctx.arc(l.ox - l.r * 0.16, l.oy - l.r * 0.2, l.r * 0.84, 0, Math.PI * 2);
          ctx.fill();
        }
        // Pass 4: Inner crease hint
        ctx.strokeStyle = PRI;
        ctx.lineWidth = 1.4;
        ctx.lineCap = "round";
        ctx.beginPath();
        ctx.arc(p.lobes[0].ox + 1.5, p.lobes[0].oy + 1.5, p.lobes[0].r * 0.42, 0.2, 1.85);
        ctx.stroke();
        break;
      }

      case "shard": {
        const alpha = t < 0.65 ? 1 : 1 - (t - 0.65) / 0.35;
        const sz = p.size * (1 - t * 0.28);
        ctx.globalAlpha = Math.max(0, alpha);
        ctx.translate(p.x, p.y);
        ctx.rotate(p.rot);

        // Faceted 2-tone crystal diamond
        ctx.beginPath();
        ctx.moveTo(0, -sz);
        ctx.lineTo(sz * 0.65, -sz * 0.1);
        ctx.lineTo(0, sz * 0.9);
        ctx.lineTo(-sz * 0.55, sz * 0.05);
        ctx.closePath();
        ctx.fillStyle = WHITE;
        ctx.fill();

        // Shaded right facet
        ctx.beginPath();
        ctx.moveTo(0, -sz);
        ctx.lineTo(sz * 0.65, -sz * 0.1);
        ctx.lineTo(0, sz * 0.9);
        ctx.closePath();
        ctx.fillStyle = p.tint;
        ctx.fill();

        // Crisp indigo outline + ridge line
        ctx.strokeStyle = INK;
        ctx.lineWidth = 1.6;
        ctx.lineJoin = "round";
        ctx.beginPath();
        ctx.moveTo(0, -sz);
        ctx.lineTo(sz * 0.65, -sz * 0.1);
        ctx.lineTo(0, sz * 0.9);
        ctx.lineTo(-sz * 0.55, sz * 0.05);
        ctx.closePath();
        ctx.stroke();
        ctx.beginPath();
        ctx.moveTo(0, -sz);
        ctx.lineTo(0, sz * 0.9);
        ctx.stroke();
        break;
      }

      case "sparkle": {
        const scale = t < 0.3 ? easeOutBack(t / 0.3) : 1 - (t - 0.3) / 0.7;
        const r = Math.max(0.5, p.size * scale);
        ctx.globalAlpha = Math.max(0, 1 - t * 0.9);
        ctx.translate(p.x, p.y);
        ctx.rotate(p.rot);

        ctx.beginPath();
        ctx.moveTo(0, -r);
        ctx.quadraticCurveTo(0, 0, r, 0);
        ctx.quadraticCurveTo(0, 0, 0, r);
        ctx.quadraticCurveTo(0, 0, -r, 0);
        ctx.quadraticCurveTo(0, 0, 0, -r);
        ctx.closePath();

        ctx.fillStyle = WHITE;
        ctx.fill();
        ctx.strokeStyle = p.color;
        ctx.lineWidth = 2.1;
        ctx.lineJoin = "round";
        ctx.stroke();
        break;
      }

      case "wedges": {
        const p1 = easeOutCubic(Math.min(1, t * 1.6));
        const alpha = t < 0.5 ? 1 : 1 - (t - 0.5) / 0.5;
        ctx.globalAlpha = Math.max(0, alpha);
        ctx.translate(p.x, p.y);
        const offsets = [-p.spread, 0, p.spread];
        const lengths = [p.len * 0.78, p.len, p.len * 0.72];
        offsets.forEach((off, idx) => {
          const ang = p.baseAngle + off;
          const dist = 5 + p1 * 10;
          const len = lengths[idx] * (0.45 + p1 * 0.65);
          ctx.save();
          ctx.rotate(ang);
          ctx.fillStyle = idx === 1 ? p.color : idx === 0 ? p.color : INK;
          ctx.beginPath();
          ctx.moveTo(dist, 0);
          ctx.lineTo(dist + len, -2.5);
          ctx.lineTo(dist + len * 0.94, 2.5);
          ctx.closePath();
          ctx.fill();
          ctx.restore();
        });
        break;
      }

      case "ring": {
        const k = easeOutCubic(t);
        const rx = p.rx + (p.maxRx - p.rx) * k;
        const ry = p.ry + (p.maxRy - p.ry) * k;
        ctx.globalAlpha = Math.max(0, 1 - t);
        ctx.strokeStyle = p.color;
        ctx.lineWidth = Math.max(1, 3 * (1 - t * 0.75));
        ctx.beginPath();
        ctx.ellipse(p.x, p.y, rx, ry, 0, 0, Math.PI * 2);
        ctx.stroke();
        break;
      }

      case "arcs": {
        const k = easeOutCubic(t);
        const alpha = t < 0.45 ? 1 : 1 - (t - 0.45) / 0.55;
        ctx.globalAlpha = Math.max(0, alpha * 0.85);
        ctx.strokeStyle = INK;
        ctx.lineWidth = 2;
        ctx.lineCap = "round";
        const spread = 6 + k * 14;
        const arcH = p.h * 0.44;
        for (let i = 0; i < 2; i++) {
          const off = spread + i * 7;
          const r = arcH * (1 - i * 0.22);
          ctx.beginPath();
          ctx.arc(p.leftX - off + r * 0.5, p.cy, r, Math.PI * 0.68, Math.PI * 1.32);
          ctx.stroke();
          ctx.beginPath();
          ctx.arc(p.rightX + off - r * 0.5, p.cy, r, -Math.PI * 0.32, Math.PI * 0.32);
          ctx.stroke();
        }
        break;
      }

      case "sfx": {
        const pop = t < 0.22 ? easeOutBack(t / 0.22) : 1 + (t - 0.22) * 0.08;
        const alpha = t < 0.62 ? 1 : 1 - easeOutCubic((t - 0.62) / 0.38);
        ctx.globalAlpha = Math.max(0, alpha);
        ctx.translate(p.x, p.y);
        ctx.rotate(p.tilt);
        ctx.transform(1, 0, -0.22, 1, 0, 0); // kinetic manga slant
        ctx.scale(pop, pop);

        ctx.font = `900 ${p.size}px ${SFX_FONT_STACK}`;
        ctx.textAlign = "center";
        ctx.textBaseline = "middle";
        ctx.lineJoin = "round";
        ctx.miterLimit = 2;

        // Hard lavender offset shadow
        ctx.fillStyle = SOFT;
        ctx.fillText(p.text, 4, 5);

        if (p.style === "solid") {
          ctx.strokeStyle = WHITE;
          ctx.lineWidth = 6;
          ctx.strokeText(p.text, 0, 0);
          ctx.fillStyle = INK;
          ctx.fillText(p.text, 0, 0);
        } else if (p.style === "halftone") {
          ctx.strokeStyle = INK;
          ctx.lineWidth = 6.5;
          ctx.strokeText(p.text, 0, 0);
          const pat = this.getHalftonePattern(ctx);
          ctx.fillStyle = pat || WHITE;
          ctx.fillText(p.text, 0, 0);
        } else {
          ctx.strokeStyle = INK;
          ctx.lineWidth = 6;
          ctx.strokeText(p.text, 0, 0);
          ctx.fillStyle = WHITE;
          ctx.fillText(p.text, 0, 0);
        }
        break;
      }

      case "check": {
        const drawT = easeOutCubic(Math.min(1, t / 0.38));
        const alpha = t < 0.62 ? 1 : 1 - (t - 0.62) / 0.38;
        ctx.globalAlpha = Math.max(0, alpha);
        ctx.translate(p.x, p.y);

        const s = p.size;
        const ax = -s * 0.55;
        const ay = 0;
        const bx = -s * 0.1;
        const by = s * 0.45;
        const cx = s * 0.62;
        const cy = -s * 0.46;

        ctx.lineCap = "round";
        ctx.lineJoin = "round";

        // Outer white halo + Sakura pink checkmark
        for (const pass of [
          { w: 10, col: WHITE },
          { w: 6, col: ACC },
        ]) {
          ctx.strokeStyle = pass.col;
          ctx.lineWidth = pass.w;
          ctx.beginPath();
          ctx.moveTo(ax, ay);
          if (drawT <= 0.45) {
            const u = drawT / 0.45;
            ctx.lineTo(ax + (bx - ax) * u, ay + (by - ay) * u);
          } else {
            const u = (drawT - 0.45) / 0.55;
            ctx.lineTo(bx, by);
            ctx.lineTo(bx + (cx - bx) * u, by + (cy - by) * u);
          }
          ctx.stroke();
        }
        break;
      }
    }

    ctx.restore();
  }
}

const engine = new SakugaCanvasEngine();

function makeCloudLobes(baseR: number): SmokeLobe[] {
  return [
    { ox: 0, oy: 0, r: baseR },
    { ox: -baseR * 0.68, oy: baseR * 0.22, r: baseR * 0.72 },
    { ox: baseR * 0.66, oy: baseR * 0.18, r: baseR * 0.68 },
    { ox: baseR * 0.14, oy: -baseR * 0.52, r: baseR * 0.64 },
  ];
}

/**
 * Primary CTA anime impact: brief inverted impact-frame, cel smoke puffs,
 * crystal shatter shards, flanking motion arcs, and bold manga katakana SFX!
 */
export function playButtonImpact(rect: DOMRect, el?: HTMLElement | null) {
  if (prefersReducedMotion()) return;

  if (el) {
    el.classList.remove("sk-impact-frame");
    // Trigger reflow to restart brief impact flash
    void el.offsetWidth;
    el.classList.add("sk-impact-frame");
    window.setTimeout(() => el.classList.remove("sk-impact-frame"), 85);
  }

  const cx = rect.left + rect.width / 2;
  const cy = rect.top + rect.height / 2;

  // Flanking motion arcs
  engine.add({
    kind: "arcs",
    leftX: rect.left,
    rightX: rect.right,
    cy,
    h: Math.max(30, rect.height),
    age: 0,
    life: 0.34,
  });

  // 4 billowing cel-shaded smoke clouds around corners
  const smokeAngles = [-2.55, -0.58, 2.55, 0.52];
  smokeAngles.forEach((ang, i) => {
    const speed = 78 + (i % 2) * 34;
    const rx = (i === 0 || i === 2 ? -1 : 1) * (rect.width * 0.44);
    const ry = (i < 2 ? -1 : 1) * (rect.height * 0.4);
    engine.add({
      kind: "smoke",
      x: cx + rx,
      y: cy + ry,
      vx: Math.cos(ang) * speed,
      vy: Math.sin(ang) * speed,
      scale: 0.4,
      maxScale: 0.72 + (i % 2) * 0.22,
      rot: (Math.random() - 0.5) * 0.5,
      vrot: (Math.random() - 0.5) * 1.1,
      age: 0,
      life: 0.52 + i * 0.04,
      lobes: makeCloudLobes(10 + (i % 2) * 2.5),
    });
  });

  // 6 faceted shatter shards
  for (let i = 0; i < 6; i++) {
    const ang = -Math.PI + (i / 5) * Math.PI * 1.8 + (Math.random() - 0.5) * 0.35;
    const spd = 115 + Math.random() * 125;
    engine.add({
      kind: "shard",
      x: cx + (Math.random() - 0.5) * rect.width * 0.6,
      y: cy + (Math.random() - 0.5) * rect.height * 0.5,
      vx: Math.cos(ang) * spd,
      vy: Math.sin(ang) * spd - 65,
      size: 5 + Math.random() * 3.5,
      rot: Math.random() * Math.PI * 2,
      vrot: (Math.random() - 0.5) * 12,
      age: 0,
      life: 0.58 + Math.random() * 0.16,
      tint: i % 2 === 0 ? SOFT : PRI,
    });
  }

  // Manga SFX above button (avoid clipping off top viewport)
  const sfxY = rect.top > 56 ? rect.top - 22 : rect.bottom + 24;
  engine.add({
    kind: "sfx",
    text: "ドッ!",
    x: cx + (rect.width > 120 ? 12 : 4),
    y: sfxY,
    vy: -42,
    size: 26,
    tilt: -0.09,
    style: "solid",
    age: 0,
    life: 0.54,
  });

  // Pink accent wedges at top-right
  engine.add({
    kind: "wedges",
    x: rect.right - 2,
    y: rect.top + 2,
    baseAngle: -Math.PI / 4,
    spread: 0.38,
    len: 17,
    age: 0,
    life: 0.32,
    color: ACC,
  });
}

/**
 * Celebratory anime burst (used for Review Pass / completion milestones)
 */
export function playReviewCelebrate(rect: DOMRect) {
  if (prefersReducedMotion()) return;
  const cx = rect.left + rect.width / 2;
  const topY = rect.top > 72 ? rect.top - 26 : rect.bottom + 26;

  engine.add({
    kind: "check",
    x: cx,
    y: topY,
    size: 26,
    age: 0,
    life: 0.62,
  });

  engine.add({
    kind: "sfx",
    text: "ポン!",
    x: Math.min(window.innerWidth - 48, cx + 44),
    y: topY - 4,
    vy: -28,
    size: 22,
    tilt: -0.1,
    style: "outlined",
    age: 0,
    life: 0.62,
  });

  for (let i = 0; i < 4; i++) {
    const ang = -Math.PI * 0.9 + (i / 3) * Math.PI * 0.8;
    engine.add({
      kind: "sparkle",
      x: cx + Math.cos(ang) * 26,
      y: topY + Math.sin(ang) * 18,
      vx: Math.cos(ang) * 68,
      vy: Math.sin(ang) * 58,
      size: 8 + (i % 2) * 3,
      rot: 0,
      vrot: 3,
      age: 0,
      life: 0.55,
      color: i % 2 === 0 ? ACC : INK,
    });
  }
}

/**
 * Snappy Sakuga pop for tab switches & view toggles
 */
export function playTabPop(rect: DOMRect) {
  if (prefersReducedMotion()) return;
  engine.add({
    kind: "wedges",
    x: rect.right - 4,
    y: rect.top + 2,
    baseAngle: -Math.PI / 3.4,
    spread: 0.36,
    len: 13,
    age: 0,
    life: 0.28,
    color: ACC,
  });
  engine.add({
    kind: "sparkle",
    x: rect.left + 8,
    y: rect.top + 3,
    vx: -26,
    vy: -28,
    size: 6.5,
    rot: 0.2,
    vrot: 4,
    age: 0,
    life: 0.32,
    color: INK,
  });
}

/**
 * Crisp shockwave ring & sparkle for checkbox / radio toggles
 */
export function playCheckPop(rect: DOMRect, checked: boolean) {
  if (prefersReducedMotion()) return;
  const cx = rect.left + rect.width / 2;
  const cy = rect.top + rect.height / 2;

  engine.add({
    kind: "ring",
    x: cx,
    y: cy,
    rx: rect.width * 0.45,
    ry: rect.height * 0.45,
    maxRx: rect.width * 1.45,
    maxRy: rect.height * 1.45,
    age: 0,
    life: 0.3,
    color: checked ? ACC : PRI,
  });

  if (checked) {
    engine.add({
      kind: "sparkle",
      x: rect.right + 4,
      y: rect.top - 2,
      vx: 24,
      vy: -28,
      size: 7.5,
      rot: 0,
      vrot: 3.5,
      age: 0,
      life: 0.36,
      color: ACC,
    });
  }
}

/**
 * Signature 3-wedge pink Sakuga accent flash at the top-right of focused inputs
 */
export function playInputFocus(rect: DOMRect) {
  if (prefersReducedMotion()) return;
  engine.add({
    kind: "wedges",
    x: rect.right + 2,
    y: rect.top - 2,
    baseAngle: -Math.PI / 4,
    spread: 0.34,
    len: 14,
    age: 0,
    life: 0.32,
    color: ACC,
  });
}

/**
 * Halftone manga skid SFX ("ズザッ" / "ポン!") + cel brake smoke when a toast arrives
 */
export function playToastSkid(rect: DOMRect, kind: "ok" | "err" | "info") {
  if (prefersReducedMotion()) return;
  const x = rect.left + 32;
  const y = rect.top - 10;

  engine.add({
    kind: "sfx",
    text: kind === "ok" ? "ズザッ" : kind === "err" ? "ガーン!" : "カチッ",
    x,
    y,
    vy: -16,
    size: 21,
    tilt: -0.07,
    style: kind === "ok" ? "halftone" : "outlined",
    age: 0,
    life: 0.64,
  });

  engine.add({
    kind: "smoke",
    x: rect.left + 2,
    y: rect.top + rect.height * 0.65,
    vx: -46,
    vy: -14,
    scale: 0.35,
    maxScale: 0.72,
    rot: 0,
    vrot: -0.8,
    age: 0,
    life: 0.48,
    lobes: makeCloudLobes(9),
  });
}
