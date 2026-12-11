import ts from "typescript";
import schwi from "../simulator/schwi.d.ts?raw";

/** What a project's players.ts may name. */
export interface PlayerNames {
  /** The values of the game's classes. */
  values: string[];
  /** The buttons of its devices. */
  buttons: string[];
}

/**
 * Compiles players.ts, or says what is wrong with it: also a misspelt value or button of the game. `lines` has the line
 * of players.ts of each line of `code`.
 */
export function compilePlayers(
  source: string,
  libraries: Readonly<Record<string, string>>,
  names: PlayerNames,
) {
  const union = (all: string[]) =>
    all.length ? all.map((name) => JSON.stringify(name)).join(" | ") : "string";
  const types = schwi
    .replace("Record<string, number>>;", `Record<${union(names.values)}, number>>;`)
    .replaceAll("(button: string)", `(button: ${union(names.buttons)})`);
  const files = new Map([
    ...Object.entries(libraries),
    ["/players.ts", source],
    ["/schwi.d.ts", types],
  ]);
  const out = new Map<string, string>();
  const options: ts.CompilerOptions = {
    target: ts.ScriptTarget.ES2022,
    module: ts.ModuleKind.ESNext,
    moduleResolution: ts.ModuleResolutionKind.Bundler,
    lib: ["lib.es2022.d.ts"],
    strict: true,
    types: [],
    sourceMap: true,
  };
  const program = ts.createProgram(["/players.ts"], options, {
    fileExists: (file) => files.has(file),
    readFile: (file) => files.get(file),
    getSourceFile: (file, version) => {
      const text = files.get(file);
      return text === undefined
        ? undefined
        : ts.createSourceFile(file, text, version, true);
    },
    getDefaultLibFileName: () => "/lib/lib.es2022.d.ts",
    getDefaultLibLocation: () => "/lib",
    getCurrentDirectory: () => "/",
    getCanonicalFileName: (file) => file,
    useCaseSensitiveFileNames: () => true,
    getNewLine: () => "\n",
    writeFile: (file, text) => out.set(file, text),
    directoryExists: () => true,
    getDirectories: () => [],
  });
  const diagnostics = ts.getPreEmitDiagnostics(program).map((item) => {
    const at = item.file?.getLineAndCharacterOfPosition(item.start ?? 0);
    return {
      category: item.category,
      code: "TS" + item.code,
      file: item.file?.fileName ?? "players.ts",
      line: (at?.line ?? 0) + 1,
      column: (at?.character ?? 0) + 1,
      length: item.length,
      message: ts.flattenDiagnosticMessageText(item.messageText, "\n"),
    };
  });
  if (diagnostics.some((item) => item.category === ts.DiagnosticCategory.Error))
    return { diagnostics };
  program.emit();
  return {
    diagnostics,
    code: out.get("/players.js")!.replace(/\/\/# sourceMappingURL=.*\s*$/, ""),
    lines: sourceLines(JSON.parse(out.get("/players.js.map")!).mappings),
  };
}

/** The source line of each line, of a source map of one source. */
function sourceLines(mappings: string): number[] {
  const digits =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  let source = 0;

  return mappings.split(";").map((line) => {
    let first: number | undefined;

    for (const segment of line ? line.split(",") : []) {
      const numbers: number[] = [];
      let value = 0,
        shift = 0;

      for (const digit of segment) {
        const bits = digits.indexOf(digit);
        value |= (bits & 31) << shift;
        shift += 5;

        if (!(bits & 32)) {
          numbers.push(value & 1 ? -(value >> 1) : value >> 1);
          value = shift = 0;
        }
      }

      source += numbers[2] ?? 0;
      first ??= source;
    }

    return (first ?? source) + 1;
  });
}
