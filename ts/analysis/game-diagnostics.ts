import ts from "typescript";

// The build's own codes, and the `// tet-ignore` comments that quiet a warning (docs/errors.md).

/** Every code the build gives: each has its section in docs/errors.md. A new code is added here and there together. */
export const gameCodes: readonly number[] = [
  1003, 1004, 1005, 1011, 1012, 1013, 1014, 1015, 1017, 1018, 1019, 1020, 1022, 1023, 1024, 1025, 1026, 1030, 1031, 1032, 1033, 1034, 1035, 1036, 1090, 1099,
];

/** The build itself failed, not because of the game: a bug in Tet (docs/errors.md#game1099). */
export const internalCode = 1099;

/** What the build says when it fails inside: the error's own words, and that it is Tet's, to report. */
export function internalMessage(error: unknown): string {
  return `The build failed inside Tet, not because of your game: ${error instanceof Error ? error.message : String(error)}. ` +
    "Please report it, with the game.";
}

/** Where the docs of this Tet are read: the published repository's (studio/src/main.ts links its pages there too). */
export const docsBase = "https://github.com/Vzorek/tet/blob/main/docs/";

/** The section of docs/errors.md that explains a code of the build, `GAME1003`; none for TypeScript's own. */
export function errorsDocs(code: number, source?: string): string | undefined {
  return source === "GAME" && gameCodes.includes(code) ? `${docsBase}errors.md#game${code}` : undefined;
}

/** A `tet-ignore` comment that names no known code, or that quiets nothing (docs/errors.md#game1090). */
export const ignoreCode = 1090;

interface Ignore {
  file: ts.SourceFile;
  /** The comment, for the warnings about it. */
  start: number;
  length: number;
  /** The zero-based line whose diagnostics it quiets. */
  line: number;
  codes: { code: number; used: boolean }[];
}

function ignoreDiagnostic(ignore: Ignore, messageText: string): ts.Diagnostic {
  return {
    file: ignore.file, start: ignore.start, length: ignore.length,
    code: ignoreCode, source: "GAME", category: ts.DiagnosticCategory.Warning, messageText,
  };
}

/**
 * The `tet-ignore` comments of a project's own files, with the warnings for those that name an unknown code or none. A
 * comment after code on its line quiets that line; a comment alone on its line, the next line that has code.
 */
function readIgnores(program: ts.Program): { ignores: Ignore[]; problems: ts.Diagnostic[] } {
  const ignores: Ignore[] = [], problems: ts.Diagnostic[] = [];
  for (const file of program.getSourceFiles()) {
    if (file.isDeclarationFile || program.isSourceFileFromExternalLibrary(file)) continue;
    const text = file.text;
    if (!text.includes("tet-ignore")) continue;
    const seen = new Set<number>();
    const comment = (range: ts.CommentRange) => {
      if (seen.has(range.pos)) return;
      seen.add(range.pos);
      const body = text.slice(range.pos + 2, range.kind === ts.SyntaxKind.MultiLineCommentTrivia ? range.end - 2 : range.end);
      const match = /^\s*tet-ignore\b(.*)$/s.exec(body);
      if (!match) return;
      const words = match[1].trim().split(/\s+/).filter(Boolean);
      const named = words.slice(0, words.findIndex(word => !/^GAME\d+$/i.test(word)) >>> 0);
      const commentLine = file.getLineAndCharacterOfPosition(range.pos).line;
      const ignore: Ignore = { file, start: range.pos, length: range.end - range.pos, line: commentLine, codes: [] };
      const lineStart = file.getPositionOfLineAndCharacter(commentLine, 0);
      if (!text.slice(lineStart, range.pos).trim()) ignore.line = codeLineAfter(file, range.end);
      if (!named.length) {
        problems.push(ignoreDiagnostic(ignore, "This tet-ignore names no code: write the code of the warning it quiets, as `// tet-ignore GAME1015`."));
        return;
      }
      for (const word of named) {
        const code = Number(word.slice(4));
        if (gameCodes.includes(code)) ignore.codes.push({ code, used: false });
        else problems.push(ignoreDiagnostic(ignore, `This tet-ignore names ${word.toUpperCase()}, which the build does not give (docs/errors.md).`));
      }
      if (ignore.codes.length) ignores.push(ignore);
    };
    // Every token too, not only nodes: a comment after a comma or a bracket follows no node's end.
    const visit = (node: ts.Node) => {
      for (const range of ts.getLeadingCommentRanges(text, node.pos) ?? []) comment(range);
      for (const range of ts.getTrailingCommentRanges(text, node.end) ?? []) comment(range);
      for (const child of node.getChildren(file)) visit(child);
    };
    visit(file);
    for (const range of ts.getLeadingCommentRanges(text, file.endOfFileToken.pos) ?? []) comment(range);
  }
  return { ignores, problems };
}

/** The zero-based line of the first code after `position`: past blank lines and lines of comments only. */
function codeLineAfter(file: ts.SourceFile, position: number): number {
  const lines = file.getLineStarts();
  let line = file.getLineAndCharacterOfPosition(position).line + 1;
  while (line < lines.length) {
    const content = file.text.slice(lines[line], lines[line + 1] ?? file.text.length).trim();
    if (content && !content.startsWith("//") && !content.startsWith("/*") && !content.startsWith("*")) break;
    line++;
  }
  return line;
}

function lineOf(diagnostic: { file?: ts.SourceFile; start?: number }): number | undefined {
  return diagnostic.file && diagnostic.start !== undefined
    ? diagnostic.file.getLineAndCharacterOfPosition(diagnostic.start).line : undefined;
}

/**
 * Quiets each warning and information that a `tet-ignore` comment names on its line, or on a line of its related
 * locations: errors stay, as the game cannot be built with them. Once the build ran to its end (`complete`), a comment
 * that quieted nothing is a warning of its own, as is one that names an unknown code. Returns what stays, and what was
 * quieted, which the build still lists.
 */
export function applyIgnores(program: ts.Program, diagnostics: readonly ts.Diagnostic[], complete: boolean):
  { diagnostics: ts.Diagnostic[]; ignored: ts.Diagnostic[] } {
  const { ignores, problems } = readIgnores(program);
  if (!ignores.length && !problems.length) return { diagnostics: [...diagnostics], ignored: [] };
  const kept: ts.Diagnostic[] = [], ignored: ts.Diagnostic[] = [];
  for (const diagnostic of diagnostics) {
    const places = [diagnostic, ...diagnostic.relatedInformation ?? []];
    const matched = diagnostic.source === "GAME" && diagnostic.category !== ts.DiagnosticCategory.Error
      ? ignores.flatMap(ignore => places.some(place => place.file?.fileName === ignore.file.fileName && lineOf(place) === ignore.line)
        ? ignore.codes.filter(item => item.code === diagnostic.code) : [])
      : [];
    for (const item of matched) item.used = true;
    (matched.length ? ignored : kept).push(diagnostic);
  }
  if (complete) {
    for (const ignore of ignores) {
      for (const { code, used } of ignore.codes) {
        if (!used) kept.push(ignoreDiagnostic(ignore, `This tet-ignore quiets nothing: the build gives no warning GAME${code} on the line it applies to. Remove it.`));
      }
    }
  }
  return { diagnostics: [...kept, ...problems], ignored };
}
