import { resolve } from "node:path";
import ts from "typescript";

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

export function formatDiagnostic(diagnostic: ts.Diagnostic, base = ts.sys.getCurrentDirectory()): string {
  const host = {
    getCanonicalFileName: (file: string) => file,
    getCurrentDirectory: () => base,
    getNewLine: () => ts.sys.newLine,
  };
  const formatted = ts.formatDiagnostic(diagnostic, host);
  return diagnostic.code >= 1001 && diagnostic.code <= 1005 && diagnostic.source === "GAME"
    ? formatted.replace(` TS${diagnostic.code}: `, ` GAME${diagnostic.code}: `)
    : formatted;
}
