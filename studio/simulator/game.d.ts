export interface Buttons { held: string[]; pressed: string[] }
export function buttonsOf(
  files: Record<string, string>,
): Record<string, Record<string, Buttons>>;
export function buttonsFor(
  buttons: Record<string, Record<string, Buttons>> | undefined,
  className: string,
  deviceType?: string,
): Buttons;
export function adapterFile(files: Record<string, string>, className: string, deviceType?: string): string | undefined;
export function valuesOf(names: string): Map<string, string[]>;
