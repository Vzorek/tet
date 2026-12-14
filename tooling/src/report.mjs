const MOST_CHANGES = 200;
/** What a person or an agent reads of a scenario that was played; the whole, with its radio messages, is megabytes. */
export function report({ ok, error, diagnostics, failures, warnings, frame, changes, actions }) {
  if (!frame) return { ok, ...(error ? { error } : {}), diagnostics };
  const lines = changes
    .filter(({ shown, on }) => on !== undefined || shown !== null)
    .map(({ time, device, shown, on }) =>
      `${time / 1000} s, ${device}: ${on === undefined ? shown : on ? "joins" : "leaves"}`);
  if (lines.length > MOST_CHANGES)
    lines.splice(
      MOST_CHANGES,
      Infinity,
      `and ${lines.length - MOST_CHANGES} more`,
    );
  return {
    ok,
    ...(error ? { error } : {}),
    diagnostics,
    failures,
    ...(warnings ? { warnings } : {}),
    actions,
    changes: lines,
    devices: frame.devices.map(
      ({ index, name, className, x, y, status, shown, error, problem }) => ({
        index,
        name,
        className,
        x,
        y,
        status,
        shown,
        ...(error ? { error } : {}),
        ...(problem ? { problem } : {}),
      }),
    ),
  };
}
