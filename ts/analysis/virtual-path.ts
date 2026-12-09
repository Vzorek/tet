/** POSIX virtual paths. Shared compiler callers supply absolute paths. */
export function resolve(...parts: string[]): string {
  let path = "";
  for (const part of parts) path = part.startsWith("/") ? part : `${path}/${part}`;
  const segments: string[] = [];
  for (const segment of path.split("/")) {
    if (!segment || segment === ".") continue;
    if (segment === "..") segments.pop(); else segments.push(segment);
  }
  return "/" + segments.join("/");
}
export function dirname(path: string): string {
  const normalized = resolve(path);
  return normalized.slice(0, normalized.lastIndexOf("/")) || "/";
}
export function extname(path: string): string {
  const name = path.slice(path.lastIndexOf("/") + 1);
  const dot = name.lastIndexOf(".");
  return dot < 0 ? "" : name.slice(dot);
}
