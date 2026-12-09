/** Native rg_box screen contract. Import this helper from a device adapter. */
export interface Button {
  label: string;
  enabled?: boolean;
}

export interface Panel {
  title?: string;
  body?: string;
  buttons?: { primary?: Button; secondary?: Button; back?: Button };
}

/** Game-owned area beneath the permanent native status bar. */
export interface Screen extends Panel {
  /** Ordered card steps: try alternatives, then repeat only while an event applies. */
  card?: { try: string[]; repeat?: number }[];
  /** A changed cue/id pair plays once; removing sound rearms the same pair. */
  sound?: { cue: "accept" | "beep" | "drop" | "error" | "points"; id: string };
  /** Optional contributions to native identity and clock slots. */
  status?: { label?: string; countdownSeconds?: number };
  /** Modal game panel; its buttons replace main-panel input until removed. */
  popup?: Panel;
}

export function screen(view: Screen): string;
