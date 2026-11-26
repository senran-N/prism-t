import type { KeyboardEvent, ReactNode } from "react";

interface StudioTabsProps<T extends string> {
  label: string;
  panelId: string;
  className: string;
  buttonClass: string;
  tabs: { value: T; label: ReactNode }[];
  value: T;
  onChange: (value: T) => void;
}

export default function StudioTabs<T extends string>({
  label, panelId, className, buttonClass, tabs, value, onChange,
}: StudioTabsProps<T>) {
  function navigate(event: KeyboardEvent<HTMLButtonElement>, index: number) {
    let next = index;
    switch (event.key) {
      case "ArrowLeft": next = (index + tabs.length - 1) % tabs.length; break;
      case "ArrowRight": next = (index + 1) % tabs.length; break;
      case "Home": next = 0; break;
      case "End": next = tabs.length - 1; break;
      default: return;
    }
    event.preventDefault();
    event.stopPropagation();
    document.getElementById(`${panelId}-${tabs[next].value}`)?.focus();
    onChange(tabs[next].value);
  }

  return (
    <div role="tablist" aria-label={label} className={className}>
      {tabs.map((item, index) => (
        <button key={item.value} type="button" role="tab" id={`${panelId}-${item.value}`}
          aria-selected={item.value === value} aria-controls={panelId}
          tabIndex={item.value === value ? 0 : -1}
          className={`${buttonClass}${item.value === value ? " active" : ""}`}
          onClick={() => onChange(item.value)} onKeyDown={event => navigate(event, index)}>
          {item.label}
        </button>
      ))}
    </div>
  );
}
