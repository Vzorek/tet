import * as monaco from "monaco-editor";
import {
  initialize,
  getService,
  IEditorService,
  IViewsService,
  ICommandService,
  IMarkerService,
} from "@codingame/monaco-vscode-api";
import getViews, {
  attachPart,
  Parts,
} from "@codingame/monaco-vscode-views-service-override";
import getExplorer from "@codingame/monaco-vscode-explorer-service-override";
import getConfiguration, {
  initUserConfiguration,
} from "@codingame/monaco-vscode-configuration-service-override";
import getFiles, {
  InMemoryFileSystemProvider,
  registerFileSystemOverlay,
  FileType,
  type IFileWriteOptions,
  type IFileDeleteOptions,
  type IFileOverwriteOptions,
} from "@codingame/monaco-vscode-files-service-override";
import getLanguages from "@codingame/monaco-vscode-languages-service-override";
import getModels from "@codingame/monaco-vscode-model-service-override";
import getKeybindings from "@codingame/monaco-vscode-keybindings-service-override";
import getTheme from "@codingame/monaco-vscode-theme-service-override";
import getTextmate from "@codingame/monaco-vscode-textmate-service-override";
import getDialogs from "@codingame/monaco-vscode-dialogs-service-override";
import getNotifications from "@codingame/monaco-vscode-notifications-service-override";
import * as tsLanguage from "@codingame/monaco-vscode-standalone-typescript-language-features";
import { jsonDefaults } from "@codingame/monaco-vscode-standalone-json-language-features";
import "@codingame/monaco-vscode-theme-defaults-default-extension";
import "@codingame/monaco-vscode-theme-seti-default-extension";
import "@codingame/monaco-vscode-typescript-basics-default-extension";
import "@codingame/monaco-vscode-json-default-extension";
import EditorWorker from "monaco-editor/esm/vs/editor/editor.worker?worker";
import TsWorker from "@codingame/monaco-vscode-standalone-typescript-language-features/worker?worker";
import JsonWorker from "@codingame/monaco-vscode-standalone-json-language-features/worker?worker";
import TextmateWorker from "@codingame/monaco-vscode-textmate-service-override/worker?worker";
import authoring from "../../ts/games/authoring.d.ts?raw";
import schwi from "../simulator/schwi.d.ts?raw";
import verification from "../../ts/verification/model.ts?raw";
import type { BuildDiagnostic } from "./diagnostics";
import { validateProject, type Project } from "./project";
import { projectLibs } from "./editor-files";

const ROOT = "/project/";
const uri = (name = "") => monaco.Uri.file(ROOT + name);
function nameOf(resource: monaco.Uri) {
  return resource.scheme === "file" && resource.path.startsWith(ROOT)
    ? resource.path.slice(ROOT.length)
    : undefined;
}
export async function createWorkbench(
  initial: Project,
  onChange: (project: Project) => void,
  onActive: (name: string) => void,
  onError: (error: unknown) => void,
) {
  let project = initial,
    replacing = true;
  const encoder = new TextEncoder(),
    decoder = new TextDecoder();
  class ProjectFiles extends InMemoryFileSystemProvider {
    async writeFile(
      resource: monaco.Uri,
      content: Uint8Array,
      options: IFileWriteOptions,
    ) {
      const name = nameOf(resource);
      if (!replacing && name !== undefined)
        validateProject({
          ...project,
          files: { ...project.files, [name]: decoder.decode(content) },
        });
      return super.writeFile(resource, content, options);
    }
    async mkdir(resource: monaco.Uri) {
      const name = nameOf(resource);
      if (!replacing && name)
        validateProject({
          ...project,
          directories: [...(project.directories ?? []), name],
        });
      return super.mkdir(resource);
    }
    async delete(resource: monaco.Uri, options: IFileDeleteOptions) {
      const name = nameOf(resource);
      if (!replacing) {
        if (resource.path === "/project")
          throw new Error("The project root cannot be deleted");
        if (name !== undefined) {
          const files = Object.fromEntries(
            Object.entries(project.files).filter(
              ([p]) => p !== name && !p.startsWith(name + "/"),
            ),
          );
          validateProject({ ...project, files });
        }
      }
      return super.delete(resource, options);
    }
    async rename(
      from: monaco.Uri,
      to: monaco.Uri,
      options: IFileOverwriteOptions,
    ) {
      const source = nameOf(from),
        target = nameOf(to);
      if (!replacing) {
        if (source === undefined || target === undefined || !source || !target)
          throw new Error("Move files within the project");
        const rename = (p: string) =>
          p === source || p.startsWith(source + "/")
            ? target + p.slice(source.length)
            : p;
        const files: Record<string, string> = {};
        for (const [p, text] of Object.entries(project.files)) {
          const next = rename(p);
          if (Object.hasOwn(files, next))
            throw new Error("Destination already exists");
          files[next] = text;
        }
        validateProject({
          ...project,
          files,
          directories: (project.directories ?? []).map(rename),
        });
      }
      return super.rename(from, to, options);
    }
  }
  const provider = new ProjectFiles();
  registerFileSystemOverlay(10, provider);
  async function mkdir(path: string) {
    let current = "";
    for (const part of path.split("/").filter(Boolean)) {
      current += "/" + part;
      try {
        await provider.stat(monaco.Uri.file(current));
      } catch {
        await provider.mkdir(monaco.Uri.file(current));
      }
    }
  }
  async function fill(next: Project) {
    await mkdir("/project");
    for (const dir of next.directories ?? []) await mkdir(ROOT + dir);
    for (const [name, text] of Object.entries(next.files)) {
      await mkdir(ROOT + name.slice(0, Math.max(0, name.lastIndexOf("/"))));
      await provider.writeFile(uri(name), encoder.encode(text), {
        create: true,
        overwrite: true,
        unlock: false,
        atomic: false,
      });
    }
  }
  await fill(initial);
  (self as any).MonacoEnvironment = {
    getWorker: (_: unknown, label: string) =>
      label === "typescript" || label === "javascript"
        ? new TsWorker()
        : label === "json"
          ? new JsonWorker()
          : label === "TextMateWorker"
            ? new TextmateWorker()
            : new EditorWorker(),
  };
  // TextMate owns syntax coloring; Monaco's standalone tokenizer expects a different theme service.
  jsonDefaults.setModeConfiguration({
    ...jsonDefaults.modeConfiguration,
    tokens: false,
  });
  tsLanguage.typescriptDefaults.setCompilerOptions({
    target: tsLanguage.ScriptTarget.ESNext,
    module: tsLanguage.ModuleKind.ESNext,
    moduleResolution: tsLanguage.ModuleResolutionKind.NodeJs,
    strict: true,
    allowNonTsExtensions: true,
  });
  // The editor's TypeScript knows only open files and these: Tet's declarations, and the project's own `.ts` files, so
  // that a relative import of one nobody opened resolves as in the build (`projectLibs`).
  const declarations = [
    { content: authoring, filePath: "file:///project/authoring.d.ts" },
    { content: schwi, filePath: "file:///project/schwi.d.ts" },
    { content: verification, filePath: "file:///verification/model.ts" },
  ];
  let known = "";
  function showLibs(files: Record<string, string>) {
    const libs = [...declarations, ...projectLibs(files)];
    const key = JSON.stringify(libs.slice(declarations.length));
    if (key === known) return;
    known = key;
    tsLanguage.typescriptDefaults.setExtraLibs(libs);
  }
  showLibs(initial.files);
  await initUserConfiguration(
    JSON.stringify({
      "workbench.colorTheme": "Default Dark Modern",
      "workbench.iconTheme": "vs-seti",
      "workbench.startupEditor": "none",
      "workbench.editor.enablePreview": false,
      "workbench.editor.showTabs": "multiple",
      "files.autoSave": "afterDelay",
      "files.autoSaveDelay": 250,
      "explorer.confirmDelete": true,
      "explorer.confirmDragAndDrop": true,
      "explorer.compactFolders": false,
      // Async TextMate state delivery races model replacement during native file renames.
      "editor.experimental.asyncTokenization": false,
      "editor.minimap.enabled": false,
      "editor.fontSize": 13,
      "editor.scrollBeyondLastLine": false,
      "window.menuBarVisibility": "hidden",
    }),
  );
  await initialize(
    {
      ...getFiles(),
      ...getLanguages(),
      ...getModels(),
      ...getConfiguration(),
      ...getKeybindings(),
      ...getTheme(),
      ...getTextmate(),
      ...getDialogs(),
      ...getNotifications(),
      ...getViews(),
      ...getExplorer(),
    },
    document.body,
    {
      workspaceProvider: {
        trusted: true,
        workspace: { folderUri: monaco.Uri.file("/project") },
        async open() {
          return false;
        },
      },
    },
  );
  attachPart(Parts.SIDEBAR_PART, document.getElementById("files")!);
  attachPart(Parts.EDITOR_PART, document.getElementById("editor")!);
  const editors = await getService(IEditorService);
  await (
    await getService(IViewsService)
  ).openViewContainer("workbench.view.explorer", true);
  function models() {
    return new Map(
      monaco.editor.getModels().flatMap((model) => {
        const name = nameOf(model.uri);
        return name !== undefined ? [[name, model] as const] : [];
      }),
    );
  }
  async function snapshot() {
    const files: Record<string, string> = {},
      directories: string[] = [];
    async function walk(path: string) {
      for (const [name, type] of await provider.readdir(uri(path))) {
        const relative = path ? path + "/" + name : name;
        if (type === FileType.Directory) {
          directories.push(relative);
          await walk(relative);
        } else
          files[relative] = decoder.decode(
            await provider.readFile(uri(relative)),
          );
      }
    }
    await walk("");
    for (const [name, model] of models())
      if (Object.hasOwn(files, name)) files[name] = model.getValue();
    const active = editors.activeEditor?.resource;
    return validateProject({
      ...project,
      files,
      directories,
      active: active ? nameOf(active) : project.active,
    });
  }
  let pending = Promise.resolve();
  function changed() {
    if (replacing) return;
    pending = pending
      .then(async () => {
        if (replacing) return;
        project = await snapshot();
        showLibs(project.files);
        onChange(project);
      })
      .catch(onError);
  }
  provider.onDidChangeFile(changed);
  const watched = new WeakSet<monaco.editor.ITextModel>();
  function watch(model: monaco.editor.ITextModel) {
    if (watched.has(model) || nameOf(model.uri) === undefined) return;
    watched.add(model);
    model.onDidChangeContent(changed);
  }
  monaco.editor.onDidCreateModel(watch);
  for (const model of monaco.editor.getModels()) watch(model);
  editors.onDidActiveEditorChange(() => {
    const resource = editors.activeEditor?.resource;
    const name = resource && nameOf(resource);
    if (name !== undefined && Object.hasOwn(project.files, name)) {
      project.active = name;
      onActive(name);
      changed();
    }
  });
  replacing = false;
  await editors.openEditor({
    resource: uri(project.active),
    options: { pinned: true },
  });
  onActive(project.active);
  const editor = () => {
    const control = editors.activeTextEditorControl;
    return control && "getAction" in control
      ? (control as unknown as monaco.editor.ICodeEditor)
      : undefined;
  };
  return {
    models,
    /** Whether a file is open in the editor, for Edit's commands. */
    hasEditor: () => !!editor(),
    /** One of the editor's own actions on the open file: undo, redo, actions.find, editor.action.startFindReplaceAction. */
    async editorAction(id: string) {
      const control = editor();
      if (!control) return;
      control.focus();
      if (id === "undo" || id === "redo") control.trigger("menu", id, null);
      else await control.getAction(id)?.run();
    },
    async closeEditor() {
      await (
        await getService(ICommandService)
      ).executeCommand("workbench.action.closeActiveEditor");
    },
    async openFile(name: string, line = 1, column = 1) {
      if (!Object.hasOwn(project.files, name))
        throw new Error("Source file is no longer in this project");
      await editors.openEditor({
        resource: uri(name),
        options: {
          pinned: true,
          selection: { startLineNumber: line, startColumn: column },
        },
      });
    },
    async writeFile(name: string, text: string) {
      const current = await snapshot();
      validateProject({
        ...current,
        files: { ...current.files, [name]: text },
      });
      const model = models().get(name);
      if (model) {
        model.pushStackElement();
        model.pushEditOperations(
          [],
          [{ range: model.getFullModelRange(), text }],
          () => null,
        );
        model.pushStackElement();
      } else {
        await provider.writeFile(uri(name), encoder.encode(text), {
          create: true,
          overwrite: true,
          unlock: false,
          atomic: false,
        });
        changed();
      }
      await pending;
    },
    async setDiagnostics(items: BuildDiagnostic[]) {
      const markers = await getService(IMarkerService);
      markers.changeAll(
        "tet",
        items.flatMap((d) =>
          d.file && Object.hasOwn(project.files, d.file)
            ? [
                {
                  resource: uri(d.file),
                  marker: {
                    severity:
                      d.severity === "error"
                        ? monaco.MarkerSeverity.Error
                        : d.severity === "warning"
                          ? monaco.MarkerSeverity.Warning
                          : monaco.MarkerSeverity.Info,
                    message: d.message,
                    // The code links its section of docs/errors.md in the hover.
                    code: d.docs
                      ? { value: d.code, target: monaco.Uri.parse(d.docs) }
                      : d.code,
                    source: "TET",
                    startLineNumber: d.line,
                    endLineNumber: d.line,
                    startColumn: d.column,
                    endColumn: d.column + d.length,
                    relatedInformation: (d.related ?? []).flatMap((r) =>
                      r.file && Object.hasOwn(project.files, r.file)
                        ? [
                            {
                              resource: uri(r.file),
                              message: r.message,
                              startLineNumber: r.line,
                              endLineNumber: r.line,
                              startColumn: r.column,
                              endColumn: r.column + r.length,
                            },
                          ]
                        : [],
                    ),
                  },
                },
              ]
            : [],
        ),
      );
    },
    async replace(next: Project) {
      const validated = validateProject(next);
      await pending;
      replacing = true;
      try {
        await (
          await getService(ICommandService)
        ).executeCommand("workbench.action.closeAllEditors");
        if (editors.editors.length)
          throw new Error(
            "Project replacement cancelled: close the open editors first.",
          );
        await provider.delete(monaco.Uri.file("/project"), {
          recursive: true,
          useTrash: false,
          atomic: false,
        });
        project = validated;
        showLibs(project.files);
        await fill(validated);
        for (const [name, model] of models()) {
          if (Object.hasOwn(project.files, name))
            model.setValue(project.files[name]);
          else model.dispose();
        }
        await editors.openEditor({
          resource: uri(project.active),
          options: { pinned: true },
        });
      } finally {
        replacing = false;
      }
      onChange(project);
      onActive(project.active);
    },
    async flush() {
      await pending;
      project = await snapshot();
      return project;
    },
  };
}
