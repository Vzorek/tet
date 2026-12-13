/*
 * The `rg_box` screen helper, devices/rg_box/screen.js with the types of its screen.d.ts, copied into this folder so
 * that `tet test` and `tet studio` open the folder on its own (docs/screens.md). ts/test/routing-game.test.ts checks
 * that it encodes as the original does.
 */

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

/** Encode a native rg_box v1 screen. */
export function screen(view: Screen): string {
  return JSON.stringify({ rg_box: 1, title: view.title, body: view.body, buttons: view.buttons, card: view.card, sound: view.sound, status: view.status, popup: view.popup });
}
