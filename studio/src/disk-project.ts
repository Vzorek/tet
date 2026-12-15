import type { Project } from "./project";
import type { ProjectLibrary, StoredProject } from "./project-library";
/** The local host binds one folder; browser-only mode keeps its existing library. */
export function diskProjectLibrary():
  { library: ProjectLibrary; changed: () => Promise<boolean>; token: string } | undefined {
  const params = new URLSearchParams(location.hash.slice(1));
  const supplied = params.get("tet");
  if (supplied) sessionStorage.setItem("tet-local-token", supplied);
  const token = supplied ?? sessionStorage.getItem("tet-local-token");
  if (!token) return undefined;
  let revision = "";
  let selected: StoredProject | undefined;
  async function request(method = "GET", body?: unknown) {
    const response = await fetch("/api/tet/project", {
      method,
      headers: {
        Authorization: "Bearer " + token,
        "Content-Type": "application/json",
      },
      body: body === undefined ? undefined : JSON.stringify(body),
    });
    const result = await response.json();
    if (response.status === 401)
      throw Error("This page is of another tet studio: open the address that tet studio printed last. Copy what is not saved first.");
    if (!response.ok)
      throw Error(result.error ?? "Local workspace unavailable");
    return result as { project: Project; revision: string };
  }
  async function read(): Promise<StoredProject> {
    const result = await request();
    revision = result.revision;
    selected = {
      id: "disk",
      project: result.project,
      createdAt: 0,
      updatedAt: Date.now(),
      archived: false,
    };
    return selected;
  }
  const unsupported = async (): Promise<never> => {
    throw Error(
      "Local mode uses one folder. Use tet init to create another project.",
    );
  };
  const library: ProjectLibrary = {
    current: read,
    read,
    // Activation must retain the revision of the snapshot being displayed.
    open: async () => selected ?? read(),
    list: async () => [],
    create: unsupported,
    recover: unsupported,
    duplicate: unsupported,
    archive: unsupported,
    restore: unsupported,
    save: async (_id, project) => {
      const result = await request("POST", { project, revision });
      revision = result.revision;
    },
  };
  return {
    library,
    changed: async () => (await request()).revision !== revision,
    token,
  };
}
