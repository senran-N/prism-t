import type { FocusEvent, MouseEvent } from "react";
import {
  playButtonImpact,
  playCheckPop,
  playInputFocus,
  playReviewCelebrate,
  playTabPop,
} from "./sakugaFx";

/**
 * Delegated Sakuga VFX click handler attached to .studio-shell.
 * Triggers authentic cel-shaded impacts for primary buttons, folder tabs,
 * and checkbox/radio interactions without coupling individual buttons.
 */
export function playControlImpact(event: MouseEvent<HTMLElement>) {
  if (!(event.target instanceof Element)) return;

  const primaryBtn = event.target.closest<HTMLButtonElement>("button.btn.primary");
  if (primaryBtn && !primaryBtn.disabled) {
    const rect = primaryBtn.getBoundingClientRect();
    if (primaryBtn.dataset.sakuga === "celebrate") {
      playReviewCelebrate(rect);
    }
    playButtonImpact(rect, primaryBtn);
    return;
  }

  const tabBtn = event.target.closest<HTMLButtonElement>(
    'button[role="tab"], button.seg-btn, button.pill-btn, button.subtab-pill'
  );
  if (tabBtn && !tabBtn.disabled && !tabBtn.classList.contains("active") && !tabBtn.classList.contains("active-cyan")) {
    playTabPop(tabBtn.getBoundingClientRect());
    return;
  }

  const inputEl = event.target.closest<HTMLInputElement>('input[type="checkbox"], input[type="radio"]');
  if (inputEl && !inputEl.disabled) {
    const rect = inputEl.getBoundingClientRect();
    // Read post-click checked state on next microtask
    queueMicrotask(() => playCheckPop(rect, inputEl.checked));
  }
}

/**
 * Delegated focus handler for Sakuga corner accent ticks on key inputs.
 */
export function playControlFocus(event: FocusEvent<HTMLElement>) {
  if (!(event.target instanceof HTMLElement)) return;
  const field = event.target.closest<HTMLElement>(
    ".search-input-wrap, textarea.target-editor, .import-modal input[type='text'], .modal-dialog input[type='text']"
  );
  if (!field) return;
  playInputFocus(field.getBoundingClientRect());
}
