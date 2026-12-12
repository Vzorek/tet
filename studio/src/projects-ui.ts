import { exampleProject, type Project } from "./project";
import type { ProjectLibrary, StoredProject } from "./project-library";
export function mountProjectLibrary(
  library: ProjectLibrary,
  hooks: {
    currentId: () => string | undefined;
    flush: () => Promise<Project>;
    activate: (record: StoredProject) => Promise<void>;
    available: () => boolean;
    onError: (e: unknown) => void;
  },
) {
  const dialog = document.getElementById(
    "projects-dialog",
  ) as HTMLDialogElement;
  const list = document.getElementById("projects-list")!;
  const archived = document.getElementById("show-archived") as HTMLInputElement;
  const notice = document.getElementById("projects-status")!;
  let working = false;
  async function render() {
    const records = await library.list({ archived: archived.checked });
    list.replaceChildren();
    for (const record of records) {
      const row = document.createElement("div");
      row.className = "project-row";
      row.dataset.projectId = record.id;
      const name = document.createElement("strong");
      name.textContent =
        record.name + (record.id === hooks.currentId() ? " · open" : "");
      row.append(name);
      function action(label: string, run: () => Promise<void>) {
        const button = document.createElement("button");
        button.textContent = label;
        button.onclick = () => void operation(run);
        row.append(button);
      }
      if (record.archived)
        action("Restore", async () => {
          await library.restore(record.id);
        });
      else {
        action("Open", async () => {
          await hooks.flush();
          await hooks.activate(await library.read(record.id));
          dialog.close();
        });
        action("Duplicate", async () => {
          await hooks.flush();
          await hooks.activate(await library.duplicate(record.id));
          dialog.close();
        });
        action("Archive", async () => {
          if (record.id === hooks.currentId()) {
            await hooks.flush();
            const other = (await library.list()).find(
              (item) => item.id !== record.id,
            );
            await hooks.activate(
              other
                ? await library.read(other.id)
                : await library.create(exampleProject()),
            );
          }
          await library.archive(record.id);
        });
      }
      list.append(row);
    }
    if (!records.length)
      list.textContent = archived.checked
        ? "No archived projects."
        : "No projects yet.";
  }
  async function operation(run: () => Promise<void>) {
    if (working || !hooks.available()) return;
    working = true;
    notice.textContent = "";
    dialog
      .querySelectorAll("button,input")
      .forEach((e) => ((e as HTMLInputElement).disabled = true));
    try {
      await run();
      await render();
    } catch (e) {
      notice.textContent = String(e);
      hooks.onError(e);
    } finally {
      working = false;
      dialog
        .querySelectorAll("button,input")
        .forEach((e) => ((e as HTMLInputElement).disabled = false));
    }
  }
  dialog.addEventListener("cancel", (e) => {
    if (working) e.preventDefault();
  });
  /** File → Open project…, or with `create` File → New project…: the name to give first. */
  function show(create = false) {
    if (!hooks.available()) return;
    dialog.showModal();
    if (create) document.getElementById("new-project-name")!.focus();
    void render().catch(hooks.onError);
  }
  archived.onchange = () => void render().catch(hooks.onError);
  document.getElementById("new-project-form")!.onsubmit = (e) => {
    e.preventDefault();
    void operation(async () => {
      await hooks.flush();
      const input = document.getElementById(
        "new-project-name",
      ) as HTMLInputElement;
      const project = exampleProject();
      project.name = input.value.trim();
      if (!project.name) throw new Error("Enter a project name");
      project.files["game.build.json"] = JSON.stringify(
        {
          name:
            project.name
              .toLowerCase()
              .replace(/[^a-z0-9_-]+/g, "-")
              .replace(/^-|-$/g, "")
              .slice(0, 60) || "new-game",
          revision: 1,
        },
        null,
        2,
      );
      await hooks.activate(await library.create(project));
      input.value = "";
      dialog.close();
    });
  };
  return { refresh: render, show };
}
