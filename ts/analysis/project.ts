import { relative, resolve } from "node:path";
import ts from "typescript";
import { errorsDocs } from "./game-diagnostics.js";

export function loadProject(project: string, overrides?: ts.CompilerOptions): { program?: ts.Program; diagnostics: readonly ts.Diagnostic[] } {
  const path = resolve(project);
  const configPath = ts.sys.directoryExists(path)
    ? ts.findConfigFile(path, ts.sys.fileExists, "tsconfig.json")
    : path;
  if (!configPath) {
    return {
      diagnostics: [{
        category: ts.DiagnosticCategory.Error,
        code: 5081,
        file: undefined,
        start: undefined,
        length: undefined,
        messageText: `Cannot find a tsconfig.json file from ${path}.`,
      }],
    };
  }
  const configErrors: ts.Diagnostic[] = [];
  const host: ts.ParseConfigFileHost = {
    ...ts.sys,
    onUnRecoverableConfigFileDiagnostic: diagnostic => configErrors.push(diagnostic),
  };
  const parsed = ts.getParsedCommandLineOfConfigFile(configPath, overrides, host);
  if (!parsed) {
    return {
      diagnostics: configErrors.length ? configErrors : [{
        category: ts.DiagnosticCategory.Error,
        code: 5083,
        file: undefined,
        start: undefined,
        length: undefined,
        messageText: `Could not parse ${configPath}.`,
      }],
    };
  }
  const program = ts.createProgram({
    rootNames: parsed.fileNames,
    options: parsed.options,
    projectReferences: parsed.projectReferences,
  });
  return { program, diagnostics: [...configErrors, ...parsed.errors, ...ts.getPreEmitDiagnostics(program)] };
}

/**
 * A diagnostic as TypeScript prints one, `file(line,column): error CODE: message`, then each place it relates to on a
 * line of its own, indented (as where a helper was called, or the arms that cover one), so that none is lost; last, for a
 * code of the build, the link to its section of docs/errors.md.
 */
export function formatDiagnostic(diagnostic: ts.Diagnostic, base = ts.sys.getCurrentDirectory()): string {
  const host = {
    getCanonicalFileName: (file: string) => file,
    getCurrentDirectory: () => base,
    getNewLine: () => ts.sys.newLine,
  };
  const formatted = ts.formatDiagnostic({ ...diagnostic, relatedInformation: undefined }, host);
  const own = diagnostic.source === "GAME"
    ? formatted.replace(` TS${diagnostic.code}: `, ` GAME${diagnostic.code}: `)
    : formatted;
  const related = (diagnostic.relatedInformation ?? []).map(item => {
    const text = ts.flattenDiagnosticMessageText(item.messageText, ts.sys.newLine + "    ");
    if (!item.file || item.start === undefined) return `  ${text}${ts.sys.newLine}`;
    const { line, character } = item.file.getLineAndCharacterOfPosition(item.start);
    return `  ${relative(base, item.file.fileName)}(${line + 1},${character + 1}): ${text}${ts.sys.newLine}`;
  });
  const docs = errorsDocs(diagnostic.code, diagnostic.source);
  return own + related.join("") + (docs ? `  see ${docs}${ts.sys.newLine}` : "");
}
