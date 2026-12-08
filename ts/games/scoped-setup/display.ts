/** A text gauge; device adapters may import ordinary helper modules and npm packages. */
export function gauge(value: number, max: number, width = 10): string {
  const filled = Math.round((value / max) * width);
  let text = "";
  // Lowering changes syntax only; stay within the ES5 library (no String.prototype.repeat).
  for (let i = 0; i < width; ++i) text += i < filled ? "#" : "-";
  return "[" + text + "]";
}
