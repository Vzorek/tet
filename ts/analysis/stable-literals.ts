import type { Literal } from "./expressions.js";

function object(value: Literal | undefined): Record<string, Literal> | undefined {
  return value !== null && typeof value === "object" && !Array.isArray(value) ? value : undefined;
}

function nonemptyText(value: Literal | undefined): boolean {
  return typeof value === "string" && value.length !== 0;
}

function join(value: Literal | undefined, counterMinimum: number): boolean {
  const entry = object(value);
  switch (entry?.kind) {
    case "flag": return true;
    case "set": return typeof entry.value === "string";
    case "max": return typeof entry.value === "number" && Number.isFinite(entry.value);
    case "counter": return typeof entry.value === "number" && Number.isSafeInteger(entry.value) &&
        entry.value >= counterMinimum;
    default: return false;
  }
}

export function stableThreshold(value: Literal | undefined): boolean {
  const entry = object(value);
  return !!entry && nonemptyText(entry.target) && join(entry.threshold, 0);
}

export function ledgerContribution(value: Literal | undefined): boolean {
  const entry = object(value);
  if (!entry || !nonemptyText(entry.target) || !join(entry.join, 1)) return false;
  const authorization = object(entry.authorization);
  if (authorization?.kind === "unconditional") return Object.keys(authorization).length === 1;
  if (authorization?.kind !== "stable" || !Array.isArray(authorization.requires)) return false;
  const { requires, when } = authorization;
  if (when === undefined && !requires.length) return false;
  if (when !== undefined && !stableThreshold(when)) return false;
  return requires.every(value => {
    const id = object(value);
    return !!id && nonemptyText(id.replica) && typeof id.sequence === "number" &&
      Number.isSafeInteger(id.sequence) && id.sequence > 0;
  });
}
