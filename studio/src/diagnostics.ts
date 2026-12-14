export interface BuildDiagnostic {
  file?: string;
  line: number;
  column: number;
  length: number;
  severity: "error" | "warning" | "info";
  code: string;
  message: string;
  /** Where else it applies: the calls of a helper that led to it, or the arms that cover one. */
  related?: BuildDiagnostic[];
  /** The section of docs/errors.md that explains its code. */
  docs?: string;
}
function messageText(value: unknown): string {
  if (typeof value === "string") return value;
  if (value && typeof value === "object") {
    const item = value as { messageText?: unknown; next?: unknown[] };
    return [
      messageText(item.messageText),
      ...(item.next ?? []).map(messageText),
    ]
      .filter(Boolean)
      .join("\n");
  }
  return value == null ? "" : String(value);
}
export function normalizeDiagnostic(value: any): BuildDiagnostic {
  const path = String(value.file ?? value.fileName ?? "")
    .replace(/^file:\/\//, "")
    .replace(/^\/?project\//, "")
    .replace(/^\//, "");
  const positive = (n: unknown, fallback: number) =>
    typeof n === "number" && Number.isInteger(n) && n > 0 ? n : fallback;
  return {
    file: path || undefined,
    line: positive(value.line, 1),
    column: positive(value.column, 1),
    length: positive(value.length, 1),
    severity:
      value.category === "error" || value.category === 1
        ? "error"
        : value.category === "warning" || value.category === 0
          ? "warning"
          : "info",
    code: String(value.code ?? ""),
    message:
      messageText(value.message ?? value.messageText) || "Compiler diagnostic",
    ...(typeof value.docs === "string" && /^https:\/\//.test(value.docs)
      ? { docs: value.docs }
      : {}),
    ...(Array.isArray(value.related) && value.related.length
      ? { related: value.related.map(normalizeDiagnostic) }
      : {}),
  };
}
export function renderBuildDiagnostics(
  container: HTMLElement,
  items: BuildDiagnostic[],
  files: Record<string, string>,
  navigate: (file: string, line: number, column: number) => Promise<void>,
  onError: (e: unknown) => void,
) {
  container.replaceChildren();
  const button = (item: BuildDiagnostic, className: string, text: string) => {
    const row = document.createElement("button");
    row.type = "button";
    row.className = className;
    row.textContent = text;
    row.disabled = !item.file || !Object.hasOwn(files, item.file);
    row.title = row.disabled
      ? "Diagnostic has no editable project source location"
      : "Open source at this location";
    row.onclick = () => {
      if (item.file)
        void navigate(item.file, item.line, item.column).catch(onError);
    };
    return row;
  };
  const location = (item: BuildDiagnostic) =>
    item.file ? `${item.file}:${item.line}:${item.column}` : "Build";
  for (const item of items) {
    const row = button(
      item,
      "diagnostic " + item.severity,
      `${item.severity.toUpperCase()} · ${location(item)}${item.code ? " · " + item.code : ""}\n${item.message}`,
    );
    if (item.docs) {
      // Its code's section of the docs, as an icon beside the message: a link cannot be inside the button.
      const line = document.createElement("div");
      line.className = "diagnostic-line";
      const link = document.createElement("a");
      link.className = "diagnostic-docs";
      link.href = item.docs;
      link.target = "_blank";
      link.rel = "noopener";
      link.textContent = "?";
      link.title = `${item.code} in Errors and limits`;
      link.setAttribute("aria-label", link.title);
      line.append(row, link);
      container.append(line);
    } else container.append(row);
    // Each place it relates to, under it, to open as the diagnostic itself.
    for (const related of item.related ?? [])
      container.append(
        button(
          related,
          "diagnostic related " + item.severity,
          `↳ ${location(related)} · ${related.message}`,
        ),
      );
  }
}
export function runtimeProblems(
  devices: any[],
): { id: number; name: string; problem: string }[] {
  return devices.flatMap((d) => {
    const error = d.state?.error ?? d.error;
    const problem = d.state?.problem ?? d.problem;
    const parts = [error, problem].filter(
      (v) =>
        v != null &&
        !["", "0", "none", "ok", "false"].includes(String(v).toLowerCase()),
    );
    return parts.length
      ? [
          {
            id: Number(d.id ?? d.index),
            name: String(d.name ?? `Device ${d.id ?? d.index}`),
            problem: [...new Set(parts.map(String))].join(" · "),
          },
        ]
      : [];
  });
}
/** Each device's render calls out of range, which the board ignores: warnings, not problems (docs/screens.md#what-a-device-can-do). */
export function renderWarnings(
  devices: any[],
): { id: number; name: string; warning: string }[] {
  return devices.flatMap((d) =>
    ((d.renderWarnings ?? []) as string[]).map((warning) => ({
      id: Number(d.id ?? d.index),
      name: String(d.name ?? `Device ${d.id ?? d.index}`),
      warning,
    })),
  );
}
