import { openSerial, rootOver } from "../../admin/offline/root-link.js";
/** Device control uses the same RootProxy protocol implementation as the organizer. */
export interface Observed {
  mac: string;
  session: string;
  setup: string;
  game: string;
  seq: string;
  running: string;
  error: string;
  /** Whether the root has a session, and whether it was ever started: the root's own word, not its digits. */
  loaded: boolean;
  started: boolean;
}
export interface RootReply {
  observed?: Observed;
  acknowledged?: boolean;
  object?: string;
  games?: unknown[];
  package?: { id: string; name: string; revision: number };
  runtime?: unknown;
  error?: string;
  uncertain?: boolean;
}
export interface RootTransport {
  execute(form: string): Promise<{ status: number; body: RootReply }>;
  close(): Promise<void>;
}
interface SerialChooser {
  requestPort(): Promise<unknown>;
}
export class ProxyTransport implements RootTransport {
  async execute(form: string) {
    const response = await fetch("/api/root", {
      method: "POST",
      headers: {
        "X-Bricks-Admin": "1",
        "Content-Type": "application/x-www-form-urlencoded",
      },
      body: form,
      signal: AbortSignal.timeout(600000),
    });
    return {
      status: response.status,
      body: (await response.json()) as RootReply,
    };
  }
  async close() {}
}
export async function serialTransport(
  port: unknown,
  log: (line: string) => void,
): Promise<RootTransport> {
  const streams = await openSerial(port);
  try {
    const base = new URL("deployment-core/root.js", document.baseURI).href;
    const { default: factory } = await import(/* @vite-ignore */ base);
    return await rootOver(factory, async () => streams, log);
  } catch (e) {
    await streams.close().catch(() => {});
    throw e;
  }
}
export class DeploymentController {
  observed?: Observed;
  uncertain = false;
  private busy = false;
  constructor(private transport: RootTransport) {}
  async request(op: string, artifact?: Uint8Array): Promise<RootReply> {
    if (this.uncertain)
      throw new Error(
        "Connection quarantined: inspect root and staging before reconnecting",
      );
    if (this.busy) throw new Error("Another root request is in progress");
    const guard = this.observed;
    this.observed = undefined;
    const fields = new URLSearchParams({ op });
    if (op === "install-package" || op === "start" || op === "pause") {
      if (!guard) throw new Error("Refresh root status before deciding again");
      for (const key of ["mac", "session", "running"] as const)
        fields.set(key, guard[key]);
    }
    if (artifact)
      fields.set(
        "artifact",
        Array.from(artifact, (b) => b.toString(16).padStart(2, "0")).join(""),
      );
    this.busy = true;
    let definiteFailure = false;
    try {
      const { status, body } = await this.transport.execute(fields.toString());
      if (body.uncertain) this.uncertain = true;
      if (status !== 200 || body.error) {
        definiteFailure =
          !body.uncertain &&
          (status === 400 ||
            status === 409 ||
            (status === 503 && body.error === "No root console configured"));
        throw new Error(body.error || "Root request failed (" + status + ")");
      }
      if (
        (op === "install-package" || op === "start" || op === "pause") &&
        body.acknowledged !== true
      )
        throw new Error("Missing root acknowledgment");
      if (op === "install-package" && !/^[0-9a-f]{16}$/.test(body.object || ""))
        throw new Error("Missing installed object identity");
      if (
        !body.observed ||
        !/^[0-9a-f]{12}$/.test(body.observed.mac) ||
        !/^[0-9a-f]{8}$/.test(body.observed.session) ||
        !/^\d+$/.test(body.observed.seq) ||
        !/^[01]$/.test(body.observed.running) ||
        typeof body.observed.loaded !== "boolean" ||
        typeof body.observed.started !== "boolean"
      )
        throw new Error("Malformed root observation");
      this.observed = body.observed;
      return body;
    } catch (e) {
      // An HTTP/parse/transport failure cannot establish whether a mutation happened.
      if (!definiteFailure) this.uncertain = true;
      throw e;
    } finally {
      this.busy = false;
    }
  }
  /** The package as the root reads it, its `id`, `name` and `revision`: it asks the root nothing, and keeps what was observed. */
  async inspect(artifact: Uint8Array) {
    if (this.busy) throw new Error("Another root request is in progress");
    const fields = new URLSearchParams({
      op: "inspect-package",
      artifact: Array.from(artifact, (b) => b.toString(16).padStart(2, "0")).join(""),
    });
    this.busy = true;
    try {
      const { status, body } = await this.transport.execute(fields.toString());
      if (status !== 200 || body.error || !body.package)
        throw new Error(body.error || "Root request failed (" + status + ")");
      return body.package;
    } finally {
      this.busy = false;
    }
  }
  async close() {
    this.observed = undefined;
    await this.transport.close();
  }
}

export function mountDeployment(
  element: HTMLElement,
  options: {
    getArtifact: () => Promise<Uint8Array | null>;
    hasArtifact?: () => boolean;
  },
) {
  element.innerHTML = `<div class="deployment-toolbar"><button id="connect-root">Connect host root</button><button id="connect-serial">Connect USB serial</button><button id="disconnect-root" disabled>Disconnect</button><button id="refresh-root" disabled>Refresh</button><button id="install-root" disabled>Install built package</button><button id="start-root" disabled>Start session</button><button id="pause-root" disabled>Pause session</button></div><p id="root-status" role="status">Disconnected. Connect a root through the host or USB serial.</p><pre class="deployment-details"></pre><p>Observations describe the connected root. Mesh participant delivery and readiness are not reported by this API.</p><details><summary>Serial console logs (latest 200 lines)</summary><pre class="deployment-logs"></pre></details>`;
  const button = (id: string) =>
    element.querySelector<HTMLButtonElement>("#" + id)!;
  const status = element.querySelector<HTMLElement>("#root-status")!;
  const detail = element.querySelector<HTMLElement>(".deployment-details")!;
  const logs = element.querySelector<HTMLElement>(".deployment-logs")!;
  let controller: DeploymentController | undefined;
  let busy = false,
    disposed = false,
    needsReconciliation = false;
  let timer: ReturnType<typeof setTimeout> | undefined;
  const lines: string[] = [];
  function controls() {
    const o = controller?.observed;
    for (const id of ["connect-root", "connect-serial"])
      button(id).disabled = busy || !!controller;
    button("disconnect-root").disabled = busy || !controller;
    button("refresh-root").disabled =
      busy || !controller || controller.uncertain;
    button("install-root").disabled =
      busy ||
      !o ||
      o.running !== "0" ||
      (options.hasArtifact ? !options.hasArtifact() : false);
    button("start-root").disabled =
      busy || !o || o.running !== "0" || !o.loaded;
    button("pause-root").disabled = busy || !o || o.running !== "1";
  }
  async function refresh() {
    if (!controller) return;
    await controller.request("status");
    const catalog = await controller.request("catalog");
    let runtime: unknown = "No session loaded";
    if (controller.observed?.loaded)
      runtime = (await controller.request("session")).runtime;
    const o = controller.observed!;
    status.textContent = `Root ${o.mac} · ${o.running === "1" ? "running" : "paused"} · error: ${o.error}`;
    detail.textContent = JSON.stringify(
      {
        root: controller.observed,
        installedGames: catalog.games,
        session: runtime,
      },
      null,
      2,
    );
  }
  function schedule() {
    clearTimeout(timer);
    if (!disposed && controller && !controller.uncertain)
      timer = setTimeout(() => {
        void run(refresh);
      }, 5000);
  }
  async function run(action: () => Promise<void>) {
    if (busy || disposed) return;
    busy = true;
    clearTimeout(timer);
    controls();
    try {
      await action();
    } catch (e) {
      status.textContent = String(e instanceof Error ? e.message : e);
      if (controller?.uncertain) {
        needsReconciliation = true;
        status.textContent +=
          " Connection quarantined. No commands will be retried. Disconnect, inspect the root and staging, then explicitly reconnect.";
      }
    } finally {
      busy = false;
      controls();
      schedule();
    }
  }
  function reconcile() {
    return (
      !needsReconciliation ||
      window.confirm(
        "The previous connection had an uncertain result. Have you inspected the root and any staged data and reconciled the outcome? Reconnecting does not prove that the previous command failed.",
      )
    );
  }
  button("connect-root").onclick = () => {
    if (!reconcile()) return;
    void run(async () => {
      controller = new DeploymentController(new ProxyTransport());
      await refresh();
    });
  };
  button("connect-serial").onclick = () => {
    if (!reconcile()) return;
    const serial = (navigator as Navigator & { serial?: SerialChooser }).serial;
    if (!serial) {
      status.textContent =
        "USB serial requires a browser with Web Serial in a secure context. Use the same-origin host connection or export the package for the organizer.";
      return;
    }
    // The chooser must be invoked directly in the click gesture, before loading Wasm.
    const chosen = serial.requestPort();
    void run(async () => {
      const port = await chosen;
      status.textContent = "Opening USB serial…";
      controller = new DeploymentController(
        await serialTransport(port, (line) => {
          lines.push(line);
          if (lines.length > 200) lines.shift();
          logs.textContent = lines.join("\n");
        }),
      );
      await refresh();
    });
  };
  button("disconnect-root").onclick = () => {
    void run(async () => {
      const old = controller;
      controller = undefined;
      await old?.close();
      status.textContent = "Disconnected";
    });
  };
  button("refresh-root").onclick = () => {
    void run(refresh);
  };
  button("install-root").onclick = () => {
    void run(async () => {
      const artifact = await options.getArtifact();
      if (!artifact)
        throw new Error(
          "Build the current source successfully before installation",
        );
      // Refresh immediately before mutation; shared RootProxy checks these guards again.
      await controller!.request("status");
      const reply = await controller!.request("install-package", artifact);
      status.textContent = `Installed package ${reply.object}. Verified on root ${reply.observed!.mac}`;
      detail.textContent = JSON.stringify(reply, null, 2);
    });
  };
  for (const op of ["start", "pause"])
    button(op + "-root").onclick = () => {
      void run(async () => {
        await controller!.request(op);
        await refresh();
      });
    };
  controls();
  return {
    update: controls,
    dispose: async () => {
      disposed = true;
      clearTimeout(timer);
      await controller?.close();
    },
    refresh: () => run(refresh),
  };
}
