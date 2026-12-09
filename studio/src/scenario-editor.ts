import {
  validateScenario,
  removeScenarioDevice,
  type Scenario,
} from "./scenario";
import "./scenario-editor.css";
export interface ScenarioEditorOptions {
  read(): string;
  write(text: string): Promise<void>;
  onError?(error: unknown): void;
}
export function mountScenarioEditor(
  container: HTMLElement,
  options: ScenarioEditorOptions,
) {
  container.classList.add("scenario-editor");
  let current: Scenario | undefined,
    source = "",
    classes: string[] = [],
    disposed = false;
  let writing = false,
    queue = Promise.resolve(),
    persisted = "";
  let writeError: unknown;
  const status = document.createElement("p");
  status.className = "scenario-status";
  status.setAttribute("role", "status");
  const body = document.createElement("div");
  container.replaceChildren(status, body);
  function error(e: unknown) {
    status.textContent = e instanceof Error ? e.message : String(e);
    options.onError?.(e);
  }
  function commit(next: Scenario, redraw = false) {
    try {
      next = validateScenario(next);
      // Refuse to overwrite raw edits made since the currently displayed revision.
      if (!writing && options.read() !== source) {
        sync();
        throw new Error(
          "Scenario changed in the source editor; retry your edit.",
        );
      }
      current = next;
      source = JSON.stringify(next, null, 2) + "\n";
      const text = source;
      writing = true;
      writeError = undefined;
      status.textContent = "Saving scenario…";
      queue = queue
        .then(async () => {
          if (options.read() !== persisted)
            throw new Error(
              "Scenario source changed before saving; the raw edit has been kept.",
            );
          await options.write(text);
          persisted = text;
        })
        .then(() => {
          if (text === source) status.textContent = "Scenario saved";
        })
        .catch((e) => {
          writeError = e;
          error(e);
        })
        .finally(() => {
          if (text === source) {
            writing = false;
            if (options.read() !== source) sync();
          }
        });
      if (redraw) render();
      else updateMap();
    } catch (e) {
      error(e);
    }
  }
  function edit(change: (s: Scenario) => void, redraw = false) {
    if (!current) return;
    const next = structuredClone(current);
    change(next);
    commit(next, redraw);
  }
  function button(
    label: string,
    fn: () => void,
    parent: HTMLElement,
    disabled = false,
  ) {
    const b = document.createElement("button");
    b.type = "button";
    b.textContent = label;
    b.disabled = disabled;
    b.onclick = fn;
    parent.append(b);
    return b;
  }
  function field(
    parent: HTMLElement,
    label: string,
    value: unknown,
    apply: (v: string) => void,
    numeric = false,
  ) {
    const l = document.createElement("label");
    l.append(document.createTextNode(label));
    const input = document.createElement("input");
    input.type = numeric ? "number" : "text";
    if (numeric) input.step = "any";
    input.value = String(value ?? "");
    input.onchange = () => apply(input.value);
    l.append(input);
    parent.append(l);
    return input;
  }
  function updateMap() {
    if (!current) return;
    const extent = Math.max(
      10,
      ...current.devices.flatMap((d) => [
        Math.abs(d.x ?? 0),
        Math.abs(d.y ?? 0),
      ]),
    );
    body.querySelectorAll(".scenario-map g").forEach((g, i) => {
      const d = current!.devices[i];
      if (!d) return;
      const x = ((d.x ?? 0) / extent) * 90,
        y = ((d.y ?? 0) / extent) * 50;
      g.children[0].setAttribute("cx", String(x));
      g.children[0].setAttribute("cy", String(y));
      g.children[1].setAttribute("x", String(x + 6));
      g.children[1].setAttribute("y", String(y + 2));
      g.children[1].textContent = `${i}: ${d.name || "Device"}`;
    });
  }
  function render() {
    body.replaceChildren();
    if (!current) return;
    const header = document.createElement("p");
    header.textContent =
      "Author scenario.json. Changes apply on the next simulation load. Device 0 is the root.";
    body.append(header);
    const settings = document.createElement("fieldset");
    const legend = document.createElement("legend");
    legend.textContent = "Scenario";
    settings.append(legend);
    body.append(settings);
    for (const [key, label, fallback] of [
      ["seed", "Seed", 1],
      ["range", "Radio range", 15],
      ["duration", "Duration (ms)", 30000],
      ["deliveryDelayMs", "Delivery delay (ms)", 2],
      ["pollMs", "Poll interval (ms)", 20],
    ] as const)
      field(
        settings,
        label,
        current[key] ?? fallback,
        (v) =>
          edit((s) => {
            s[key] = Number(v);
          }),
        true,
      );
    const canvas = document.createElementNS(
      "http://www.w3.org/2000/svg",
      "svg",
    );
    canvas.setAttribute("viewBox", "-110 -70 220 140");
    canvas.setAttribute("aria-label", "Authored device positions");
    canvas.classList.add("scenario-map");
    const extent = Math.max(
      10,
      ...current.devices.flatMap((d) => [
        Math.abs(d.x ?? 0),
        Math.abs(d.y ?? 0),
      ]),
    );
    current.devices.forEach((d, i) => {
      const g = document.createElementNS(canvas.namespaceURI, "g");
      const c = document.createElementNS(canvas.namespaceURI, "circle");
      c.setAttribute("cx", String(((d.x ?? 0) / extent) * 90));
      c.setAttribute("cy", String(((d.y ?? 0) / extent) * 50));
      c.setAttribute("r", "4");
      const text = document.createElementNS(canvas.namespaceURI, "text");
      text.setAttribute("x", String(((d.x ?? 0) / extent) * 90 + 6));
      text.setAttribute("y", String(((d.y ?? 0) / extent) * 50 + 2));
      text.textContent = `${i}: ${d.name || "Device"}`;
      g.append(c, text);
      canvas.append(g);
      g.setAttribute("tabindex", "0");
      g.setAttribute("role", "button");
      g.setAttribute("aria-label", `Move device ${i}: ${d.name || "Device"}`);
      const title = document.createElementNS(canvas.namespaceURI, "title");
      title.textContent =
        "Drag to author initial position, or use arrow keys (one unit)";
      g.append(title);
      g.addEventListener("keydown", (event) => {
        const e = event as KeyboardEvent;
        const delta: Record<string, [number, number]> = {
          ArrowLeft: [-1, 0],
          ArrowRight: [1, 0],
          ArrowUp: [0, -1],
          ArrowDown: [0, 1],
        };
        const step = delta[e.key];
        if (!step) return;
        e.preventDefault();
        edit((s) => {
          s.devices[i].x = (s.devices[i].x ?? 0) + step[0];
          s.devices[i].y = (s.devices[i].y ?? 0) + step[1];
        });
      });
      g.addEventListener("pointerdown", (event) => {
        const e = event as PointerEvent;
        if (e.button !== 0 || !current) return;
        e.preventDefault();
        const scale = Math.max(
          10,
          ...current.devices.flatMap((d) => [
            Math.abs(d.x ?? 0),
            Math.abs(d.y ?? 0),
          ]),
        );
        canvas.setPointerCapture(e.pointerId);
        const position = (ev: PointerEvent) => {
          const matrix = canvas.getScreenCTM();
          if (!matrix) return undefined;
          const p = new DOMPoint(ev.clientX, ev.clientY).matrixTransform(
            matrix.inverse(),
          );
          return {
            x: Math.round((p.x / 90) * scale * 100) / 100,
            y: Math.round((p.y / 50) * scale * 100) / 100,
          };
        };
        const move = (ev: PointerEvent) => {
          if (ev.pointerId !== e.pointerId) return;
          const p = position(ev);
          if (!p) return;
          c.setAttribute("cx", String((p.x / scale) * 90));
          c.setAttribute("cy", String((p.y / scale) * 50));
          text.setAttribute("x", String((p.x / scale) * 90 + 6));
          text.setAttribute("y", String((p.y / scale) * 50 + 2));
        };
        const cleanup = () => {
          canvas.removeEventListener("pointermove", move);
          canvas.removeEventListener("pointerup", up);
          canvas.removeEventListener("pointercancel", cancel);
        };
        const up = (ev: PointerEvent) => {
          if (ev.pointerId !== e.pointerId) return;
          cleanup();
          const p = position(ev);
          if (p)
            edit((s) => {
              s.devices[i].x = p.x;
              s.devices[i].y = p.y;
            }, true);
        };
        const cancel = () => {
          cleanup();
          updateMap();
        };
        canvas.addEventListener("pointermove", move);
        canvas.addEventListener("pointerup", up);
        canvas.addEventListener("pointercancel", cancel);
      });
    });
    body.append(canvas);
    const deviceHeading = document.createElement("h3");
    deviceHeading.textContent = "Devices";
    body.append(deviceHeading);
    const list = document.createElement("datalist");
    list.id = "scenario-class-choices";
    for (const name of classes) {
      const o = document.createElement("option");
      o.value = name;
      list.append(o);
    }
    body.append(list);
    current.devices.forEach((d, index) => {
      const row = document.createElement("fieldset");
      const title = document.createElement("legend");
      title.textContent = index === 0 ? "0 · Root" : `Device ${index}`;
      row.append(title);
      body.append(row);
      field(row, "Name", d.name ?? "", (v) =>
        edit((s) => {
          s.devices[index].name = v;
        }),
      );
      field(row, "Class (blank = unassigned)", d.className ?? "", (v) =>
        edit((s) => {
          s.devices[index].className = v;
        }),
      ).setAttribute("list", list.id);
      for (const key of ["x", "y"] as const)
        field(
          row,
          key.toUpperCase(),
          d[key] ?? 0,
          (v) =>
            edit((s) => {
              s.devices[index][key] = Number(v);
            }),
          true,
        );
      field(
        row,
        "Setup values (JSON u32 map)",
        JSON.stringify(d.values ?? {}),
        (v) => {
          try {
            const values = JSON.parse(v);
            edit((s) => {
              s.devices[index].values = values;
            });
          } catch (e) {
            error(e);
          }
        },
      );
      button(
        "Remove device and its actions",
        () => {
          if (current) commit(removeScenarioDevice(current, index), true);
        },
        row,
        index === 0,
      );
    });
    button(
      "Add device",
      () =>
        edit((s) => {
          s.devices.push({
            name: `Device ${s.devices.length}`,
            className: "",
            x: s.devices.length * 2,
            y: 0,
            values: {},
          });
        }, true),
      body,
      current.devices.length >= 32,
    );
    const actionHeading = document.createElement("h3");
    actionHeading.textContent = "Timed actions";
    body.append(actionHeading);
    (current.actions ?? []).forEach((a, index) => {
      const row = document.createElement("fieldset");
      body.append(row);
      field(
        row,
        "Time (ms)",
        a.time,
        (v) =>
          edit((s) => {
            s.actions![index].time = Number(v);
          }),
        true,
      );
      const label = document.createElement("label");
      label.textContent = "Action";
      const select = document.createElement("select");
      for (const kind of ["input", "start", "pause", "move"]) {
        const o = document.createElement("option");
        o.value = kind;
        o.textContent = kind;
        select.append(o);
      }
      select.value = a.type === "command" ? a.name! : a.type;
      label.append(select);
      row.append(label);
      select.onchange = () =>
        edit((s) => {
          const kind = select.value;
          s.actions![index] = {
            ...s.actions![index],
            type: kind === "start" || kind === "pause" ? "command" : kind,
            name: kind === "input" ? "tap" : kind,
            device: 0,
            x: 0,
            y: 0,
          };
        }, true);
      if (a.type !== "command")
        field(
          row,
          "Device index",
          a.device,
          (v) =>
            edit((s) => {
              s.actions![index].device = Number(v);
            }),
          true,
        );
      if (a.type === "input")
        field(row, "Input name", a.name, (v) =>
          edit((s) => {
            s.actions![index].name = v;
          }),
        );
      if (a.type === "move")
        for (const key of ["x", "y"] as const)
          field(
            row,
            key.toUpperCase(),
            a[key],
            (v) =>
              edit((s) => {
                s.actions![index][key] = Number(v);
              }),
            true,
          );
      button(
        "Remove action",
        () =>
          edit((s) => {
            s.actions!.splice(index, 1);
          }, true),
        row,
      );
    });
    button(
      "Add timed action",
      () =>
        edit((s) => {
          (s.actions ??= []).push({ type: "command", name: "start", time: 0 });
        }, true),
      body,
      (current.actions?.length ?? 0) >= 2048,
    );
  }
  function sync() {
    if (disposed || writing) return;
    const text = options.read();
    if (text === source && current) return;
    source = text;
    persisted = text;
    try {
      current = validateScenario(JSON.parse(text));
      status.textContent = "";
      render();
    } catch (e) {
      current = undefined;
      body.replaceChildren();
      error(e);
    }
  }
  sync();
  return {
    sync,
    async flush() {
      await queue;
      if (writeError) throw writeError;
    },
    setClasses(next: string[]) {
      classes = [...new Set(next)];
      if (current && !body.contains(document.activeElement)) render();
    },
    dispose() {
      disposed = true;
      container.replaceChildren();
    },
  };
}
