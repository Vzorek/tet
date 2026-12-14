export interface BuildDiagnostic {
  file?: string;
  line: number;
  column: number;
  length: number;
  severity: "error" | "warning" | "info";
  code: string;
  message: string;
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
  for (const item of items) {
    const row = document.createElement("button");
    row.type = "button";
    row.className = "diagnostic " + item.severity;
    const location = item.file
      ? `${item.file}:${item.line}:${item.column}`
      : "Build";
    row.textContent = `${item.severity.toUpperCase()} · ${location}${item.code ? " · " + item.code : ""}\n${item.message}`;
    row.disabled = !item.file || !Object.hasOwn(files, item.file);
    row.title = row.disabled
      ? "Diagnostic has no editable project source location"
      : "Open source at this location";
    row.onclick = () => {
      if (item.file)
        void navigate(item.file, item.line, item.column).catch(onError);
    };
    container.append(row);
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
