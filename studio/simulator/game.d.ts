export function buttonsOf(
  files: Record<string, string>,
): Record<string, { held: string[]; pressed: string[] }>;
export function valuesOf(names: string): Map<string, string[]>;
