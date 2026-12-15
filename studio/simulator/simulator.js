// Runs the admin's own page (admin/web) against a simulated game: answers what the page asks of the service and of its root, and
// adds speed, step, a device's buttons and the switch between the god view, where dots are where devices really are and show their
// true state, and the root view, which shows what the root knows. See docs/app.md and docs/tutorial.md. With `watch` on its address, it
// runs no game of its own: it shows the game of an agent session, which runs in `tet studio --session` (docs/tet.md#agents-in-the-app),
// and asks that what it would ask its worker.
import { IsolatedWorker } from "./isolated.js";
import { simulatorAgent } from "./agent.js";
import { buttonsFor } from "./buttons.js";
import { fromBuilt, mostSetups } from "./setups.js";

const $ = id => document.getElementById(id);
const make = (tag, text = "", props = {}) => Object.assign(document.createElement(tag), { textContent: text, ...props });
const texts = {
  en: { speed: "Speed", step: "A second further", again: "Play it again from the start", take: "Take this player over", give: "Let the player play again", time: "Time of the game",
    dragMe: "Drag the dot to walk", going: "goes to", hold: "Hold", god: "God view: where devices really are, and the state of each. Press for the root view",
    rootView: "Root view: only what the root knows. Press for the god view",
    stopped: "{name} has stopped: {why}", noRoom: "Not in Prepare: {names}. There is room for {n} setups, Scenario included.", card: "Hold it to the station", sure: "Once more to hold it there", away: "Take it away" },
  cs: { speed: "Rychlost", step: "O sekundu dál", again: "Hrát znovu od začátku", take: "Převzít hráče", give: "Vrátit hráče", time: "Čas hry", dragMe: "Táhni tečku a jdi", going: "jde k",
    hold: "Drž", god: "Pohled boha: kde zařízení opravdu jsou a stav každého. Stiskem pohled ústředny", rootView: "Pohled ústředny: jen co ví ústředna. Stiskem pohled boha",
    stopped: "{name} se zastavilo: {why}", noRoom: "V Přípravě chybí: {names}. Vejde se {n} příprav, i se Scenario.", card: "Přilož ke stanovišti", sure: "Ještě jednou a přiložíš", away: "Odeber" },
};

/// The page keeps what it remembers here, so that a simulated game leaves nothing in the admin's own memory.
function memory(real, shared) {
  const kept = new Map();
  return {
    getItem: key => shared.includes(key) ? real.getItem(key) : kept.get(key) ?? null,
    setItem: (key, value) => { if (shared.includes(key)) real.setItem(key, value); else kept.set(key, String(value)); },
    removeItem: key => { if (shared.includes(key)) real.removeItem(key); else kept.delete(key); },
  };
}
for (const [name, shared] of [["localStorage", ["bricks-language", "bricks-theme", "tet-simulator-view"]], ["sessionStorage", []]]) {
  const own = memory(window[name], shared);
  Object.defineProperty(window, name, { configurable: true, get: () => own });
}

const here = name => new URL(name, location.href);
const watching = new URLSearchParams(location.search).has("watch"), send = window.fetch.bind(window);
/// How fast time passes, and whether the game is asked to let it pass now; `paced` shows the speed, once it can.
let speed = 1, playing = false, paced = () => {};
const [script, engine, wasm] = watching ? [] : await Promise.all([
  fetch(here("./worker.js")).then(reply => reply.text()), fetch(here("../wasm/tet_simulator.js")).then(reply => reply.text()),
  fetch(here("../wasm/tet_simulator.wasm")).then(reply => reply.arrayBuffer())]);
const worker = watching ? null : new IsolatedWorker(script), calls = new Map(), patienceMs = 10000;
let lastCall = 0, ended = "";

if (worker) {
  worker.onmessage = ({ data }) => {
    const its = calls.get(data?.id);

    if (!its)
      return;

    calls.delete(data.id);
    clearTimeout(its.timer);
    data.error !== undefined ? its.reject(Object.assign(new Error(String(data.error)), { place: data.place })) : its.resolve(data.result);
  };
  worker.onerror = event => end(event.message);
}

/// The simulation is over: it crashed, or somebody's code runs without an end.
function end(why) {
  if (ended)
    return;

  ended = why;
  worker?.terminate();

  for (const { reject, timer } of calls.values()) {
    clearTimeout(timer);
    reject(new Error(why));
  }

  calls.clear();
  trouble(why);
}
function call(method, ...args) {
  if (ended)
    return Promise.reject(new Error(ended));

  if (watching)
    return remote(method, args);

  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => end("The simulation was stopped: for 10 seconds it did not answer. Does something in players.ts repeat without an end?"), patienceMs);
    calls.set(++lastCall, { resolve, reject, timer });
    worker.postMessage({ id: lastCall, method, args });
  });
}

/// What the agent session's game answers, for the simulation that this page watches; and how fast time passes there.
async function remote(method, args) {
  const reply = await send("/api/tet/session/call", { method: "POST", headers: { Authorization: "Bearer " + payload.game.session.token,
    "Content-Type": "application/json" }, body: JSON.stringify({ run: payload.game.session.run, method, args }) });
  const body = await reply.json().catch(() => ({}));

  if (!reply.ok)
    throw new Error(body.error ?? `The session answered ${reply.status}`);

  if (body.speed !== undefined && body.speed !== speed) {
    speed = body.speed;
    paced();
  }

  return body.result;
}

const payload = await new Promise(resolve => {
  addEventListener("message", ({ data, origin }) => {
    if (origin === location.origin && data?.type === "tet-simulated-game")
      resolve(data);
  });
  parent.postMessage({ type: "tet-simulator-ready" }, location.origin);
});
let view, seen, seenAt = 0;
/// The devices whose stop was told.
const stopped = new Set();

try {
  view = seen = watching ? await call("play", 0) : await call("load", { engine, wasm }, payload.game);
} catch (error) {
  parent.postMessage({ type: "tet-simulator-failed", message: error.message, place: error.place }, location.origin);
  throw error;
}

/// The app keeps the workspace and what Prepare made of the setup for the next game of the project (docs/app.md).
/// The session keeps it for its own: a page that watches keeps nothing.
const kept = async () => {
  if (watching)
    return null;

  const made = await call("keep");
  parent.postMessage({ type: "tet-simulator-kept", kept: made }, location.origin);
  return made;
};
const made = await kept();

// The game's own setups, which the simulated root has, as the page keeps them: so it says which of them Prepare changed (ownSetups in app.js).
localStorage.setItem("tet-game-setups-service", JSON.stringify((payload.game.setups ?? []).map(fromBuilt)));

// The page asks its service as ever, and the simulation answers. Its root is the simulated one: there is no other at a USB.
const ownFetch = window.fetch.bind(window);
window.fetch = async (url, init) => {
  const json = (body, status) => new Response(body, { status, headers: { "Content-Type": "application/json" } });

  try {
    if (url === "/api/host")
      return json("{}", 404);

    if (url === "/api/workspace") {
      const result = await call("execute", String(init.body));
      if (result.changed) void kept();
      return json(JSON.stringify(result), 200);
    }

    if (url === "/api/root") {
      const { status, body } = await call("ask", String(init.body));
      return json(body, status);
    }
  } catch (error) {
    // What the page would say of a service that does not answer would hide why it ended.
    if (ended)
      return new Promise(() => {});

    throw error;
  }

  return ownFetch(url, init);
};

localStorage.setItem("bricks-nicknames", JSON.stringify({ session: view.session, names: view.devices.map(d => [d.id, d.name]) }));
const deviceOf = id => view.devices.find(device => device.id === id);

/// The god view, or else the root view (docs/app.md#god-view-and-root-view). Prepare is the same in both.
let god = localStorage.getItem("tet-simulator-view") !== "root";
const godly = () => god && location.hash !== "#prepare";

/// What admin/web looks for (docs/admin-internals.md).
window.tetSimulator = {
  refreshMs: 1000,
  placements: () => godly() ? view.devices.filter(d => d.on).map(d => ({ device: d.id, x: d.x * 10000, y: d.y * 10000, kind: d.mobile ? "mobile" : "static" })) : null,
  // Players who carry no device, only cards: the root knows nothing of them, so only the god sees them.
  people: () => godly() ? view.devices.filter(d => !d.device).map(d => ({ id: d.id, kind: "member", class: "", name: d.name, heard: 0, values: [], broken: false })) : [],
  // A device whose game stopped by itself needs a look; the root only stops hearing from it.
  stopped: id => godly() && !!deviceOf(id)?.stopped,
  fill,
  bar: () => bar(),
};

const live = await import("./live.js");
const say = key => texts[live.language === "cs" ? "cs" : "en"][key];


/// The buttons of a device, in its box. What a device's render shows is the board's: the map shows its dot and icons.
function fill({ id }, box) {
  const device = deviceOf(id);

  if (!device)
    return;

  if (!box.simulated) {
    box.simulated = make("div", "", { className: "simulated" });
    box.stopped = make("p", "", { className: "stopped" });
    box.going = make("p", "", { className: "hint" });
    box.controls = make("div", "", { className: "controls" });
    box.simulated.append(box.stopped, box.going, box.controls);
    box.body.prepend(box.simulated);
    const { held, pressed } = buttonsFor(payload.game.buttons, device.className, device.deviceType);

    for (const name of held) {
      const button = make("button", name, { className: "secondary hold", title: say("hold") });
      const hold = on => { button.classList.toggle("on", on); void call("hold", device.index, name, on); };
      button.onpointerdown = event => { button.setPointerCapture(event.pointerId); hold(true); };
      button.onpointerup = button.onpointercancel = () => hold(false);
      button.onkeydown = event => { if (!event.repeat && [" ", "Enter"].includes(event.key)) hold(true); };
      button.onkeyup = event => { if ([" ", "Enter"].includes(event.key)) hold(false); };
      button.onblur = () => { if (button.classList.contains("on")) hold(false); };
      box.controls.append(button);
    }

    for (const name of pressed)
      box.controls.append(make("button", name, { className: "secondary", onclick: () => call("press", device.index, name) }));

    if (device.mobile) {
      box.take = make("button", "", { className: "icon", innerHTML: hand });
      box.take.onclick = async () => { show(await call("takeOver", device.index, !deviceOf(id).taken)); fill({ id }, box); };
      box.controls.prepend(box.take);
      // Their cards, and the loose ones: each held to the station they touch, confirmed by a second press.
      box.cards = device.cards.map(card => {
        const button = make("button", "", { className: "icon card", innerHTML: cardIcon });
        button.dataset.card = card.index;
        button.onclick = async () => {
          const now = deviceOf(id), its = now.cards.find(one => one.index === card.index);

          if (its.held && its.host === now.touching) {
            show(await call("withdraw", card.index));
          } else if (button.classList.contains("armed")) {
            disarm(button);
            show(await call("present", now.index, card.index));
          } else {
            button.classList.add("armed");
            button.innerHTML = sureIcon;
            button.title = `${card.name}: ${say("sure")}`;
            button.setAttribute("aria-label", button.title);
            button.timer = setTimeout(() => { disarm(button); fill({ id }, box); }, 3000);
          }

          fill({ id }, box);
        };
        box.controls.append(button);
        return button;
      });
    }
  }

  // The god knows each device's own state, which a partial root, and a full one a moment late, does not.
  if (godly() && device.state && box.pre)
    write(box.pre, JSON.stringify(device.state, null, 1));

  write(box.stopped, godly() && device.stopped ? stoppedText(device) : "");
  write(box.going, !godly() ? "" : device.taken ? say("dragMe") : device.going && device.going !== "start" ? `${say("going")} ${device.going}` : "");
  box.controls.hidden = !box.pinned || !device.on || !box.controls.childElementCount;

  if (box.take) {
    box.take.setAttribute("aria-pressed", device.taken);
    box.take.title = say(device.taken ? "give" : "take");
    box.take.setAttribute("aria-label", box.take.title);
    // A simulated player's buttons are theirs until taken over.
    for (const button of box.controls.querySelectorAll(".secondary"))
      button.disabled = !device.taken;

    for (const button of box.cards) {
      const card = device.cards.find(one => one.index === Number(button.dataset.card));
      const here = card.held && card.host === device.touching;
      button.disabled = !device.taken || device.touching === null || (card.held && !here);
      button.setAttribute("aria-pressed", here);

      if (button.disabled)
        disarm(button);

      if (!button.classList.contains("armed")) {
        const values = Object.entries(card.state).map(([key, value]) => `${key} ${value}`).join(", ");
        button.title = `${card.name}${values ? ` (${values})` : ""}: ${say(here ? "away" : "card")}`;
        button.setAttribute("aria-label", button.title);
      }
    }
  }
}
const stoppedText = ({ name, stopped }) => say("stopped").replace("{name}", name).replace("{why}", () => stopped);
/// A card button back from asking to be pressed once more.
function disarm(button) {
  clearTimeout(button.timer);

  if (button.classList.contains("armed")) {
    button.classList.remove("armed");
    button.innerHTML = cardIcon;
  }
}
const cardIcon = '<svg viewBox="0 0 24 24" aria-hidden="true"><rect x="3" y="6" width="14" height="12" rx="2"/><path d="M19.500 9a5 5 0 010 6M21.500 7a8 8 0 010 10"/></svg>';
const sureIcon = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M5 12.500l4.500 4.500L19 7.500"/></svg>';
const hand = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M8 13V5a1.500 1.500 0 013 0v6M11 11V4a1.500 1.500 0 013 0v7M14 11V5a1.500 1.500 0 013 0v8M8 13l-2-2a1.600 1.600 0 00-2.500 2l4 6c1 1.500 2 2 4 2h1c3 0 5-2 5-5v-3"/></svg>';
function write(element, text) { if (element.textContent !== text) element.textContent = text; }

// Speed and step, beside start and pause.
const speeds = [1, 2, 5, 10, 20];
const tool = (id, html, key, onclick) => {
  const button = make("button", "", { id, className: "icon", innerHTML: html, onclick });
  button.dataset.say = key;
  return button;
};
/// How fast time passes: in an agent session, there.
const pace = tool("tool-speed", "1×", "speed", () => setSpeed(speeds[(speeds.indexOf(speed) + 1) % speeds.length]));
paced = () => { pace.textContent = speed + "×"; };
paced();
function setSpeed(next) {
  speed = next;
  paced();

  if (watching)
    call("speed", next).catch(error => trouble(error.message));
}
const step = tool("tool-step", '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M6 4l9 8-9 8zM19 5v14"/></svg>', "step", async () => { if (!view.flowing) show(await call("step")); });
const godIcon = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M2 12s4-7 10-7 10 7 10 7-4 7-10 7S2 12 2 12zM12 9a3 3 0 100 6 3 3 0 000-6M12 1v2M4 4l1.500 1.500M20 4l-1.500 1.500"/></svg>';
const rootIcon = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M9 3v5M15 3v5M6 8h12v3a6 6 0 01-12 0zM12 17v4"/></svg>';
const seeing = tool("tool-view", "", "god", () => {
  god = !god;
  localStorage.setItem("tet-simulator-view", god ? "god" : "root");
  look();
  live.renderMap();
});
function look() {
  seeing.innerHTML = god ? godIcon : rootIcon;
  seeing.dataset.say = god ? "god" : "rootView";
  seeing.setAttribute("aria-pressed", god);
  document.body.classList.toggle("root-view", !god);
}
look();
const clock = make("span", "0:00", { id: "simulated-time" });
clock.dataset.say = "time";
$("tool-play").after(pace, step, seeing, clock);
pace.oncontextmenu = event => { event.preventDefault(); setSpeed(1); };

/// The game begins anew by loading the simulation again.
addEventListener("click", event => {
  if (!event.target.closest?.("#tool-new"))
    return;

  event.preventDefault(); event.stopImmediatePropagation();
  parent.postMessage({ type: "tet-simulator-again" }, location.origin);
}, true);
function bar() {
  for (const item of document.querySelectorAll("[data-say]")) { item.title = say(item.dataset.say); item.setAttribute("aria-label", item.title); }
  if (!step.isConnected) return;

  $("tool-new").title = say("again"); $("tool-new").setAttribute("aria-label", say("again")); $("tool-new").setAttribute("aria-disabled", false);
  step.setAttribute("aria-disabled", view.flowing);
}

document.body.classList.add("simulating");
await import("./app.js");

bar();

// What an agent does here, through the tet MCP server and the person's page, and what a tool that drives the page may do
// (docs/tet.md#agents-in-the-app, docs/app.md#for-agents).
window.tetSimulator.agent = simulatorAgent({
  call, view: () => view, show, field: payload.game.scenario.field ?? { width: 80, height: 60 },
  speed: next => { if (next !== undefined) setSpeed(next); return speed; },
});

function show(next) {
  seen = view; view = next; seenAt = performance.now();
  const s = Math.floor(view.time);
  write(clock, `${Math.floor(s / 60)}:${String(s % 60).padStart(2, "0")}`);

  if (view.problem)
    trouble(view.problem);

  for (const device of view.devices.filter(one => one.stopped && !stopped.has(one.id))) {
    stopped.add(device.id);
    trouble(stoppedText(device));
    // The app lists it among the Editor's problems, at the device's adapter (docs/app.md#build-and-run).
    parent.postMessage({ type: "tet-simulator-stopped", name: device.name, className: device.className, deviceType: device.deviceType,
      why: device.stopped }, location.origin);
  }
}
let troubled = "";
function trouble(message) {
  if (message === troubled)
    return;

  troubled = message;
  $("notice").textContent = message; $("notice").className = "error"; $("notice-close").hidden = false;
}

// The game's own setups that the workspace has no room for: without a word, an author would look for them in Prepare.
if (made?.leftOut.length)
  trouble(say("noRoom").replace("{names}", () => made.leftOut.join(", ")).replace("{n}", mostSetups));

// Time passes in tenths of a second of the game; between them the dots walk on. In an agent session, it passes there, and the page
// looks at it as often.
let wall = performance.now(), owed = 0;
async function pass() {
  if (ended)
    return;

  const now = performance.now();

  if (watching) {
    if (!playing && now - wall >= 100) {
      wall = now; playing = true;
      try { show(await call("play", 0)); } catch (error) { trouble(error.message); } finally { playing = false; }
    }

    return;
  }

  owed = Math.min(owed + (now - wall) / 1000 * speed, 0.2 * speed);
  wall = now;
  const seconds = Math.floor(owed * 10) / 10;

  if (view.flowing && seconds > 0 && !playing) {
    owed -= seconds; playing = true;

    try { show(await call("play", seconds)); } catch (error) { trouble(error.message); } finally { playing = false; }
  } else if (!view.flowing) {
    owed = 0;
    if (!playing) { playing = true; try { show(await call("play", 0)); } catch (error) { trouble(error.message); } finally { playing = false; } }
  }
}
setInterval(pass, 50);

let drag = null;
function draw() {
  const part = Math.min(1, (performance.now() - seenAt) / 100);

  // The root view draws the dots as the page does for a real root.
  for (const dot of godly() ? document.querySelectorAll("#map-field .dot") : []) {
    const id = dot.dataset.at?.slice(4), device = deviceOf(id), from = seen.devices.find(d => d.id === id) ?? device;

    if (!device)
      continue;

    const at = drag?.id === id && drag.at ? drag.at : { x: from.x + (device.x - from.x) * part, y: from.y + (device.y - from.y) * part };
    dot.style.left = at.x * 100 + "%"; dot.style.top = at.y * 100 + "%";
    dot.classList.toggle("taken", device.taken); dot.classList.toggle("busy", device.held.length > 0);
    // Nobody is out of sight here, and whoever is not there is not seen.
    dot.hidden = !device.on; dot.style.opacity = 1;
    dot.style.setProperty("--kind", kinds.get(device.className));
  }

  requestAnimationFrame(draw);
}
/// A colour for each class, as the dots of a game are told apart.
const colours = ["#5f8f55", "#8a5fb0", "#3f7fb5", "#b5722f", "#b04f6f", "#4b8f8c"];
const kinds = new Map([...new Set(view.devices.map(d => d.className))].map((name, i) => [name, colours[i % colours.length]]));
requestAnimationFrame(draw);

// Somebody taken over walks by pulling at their dot.
const board = $("board");
let wasDragged = false;
board.addEventListener("pointerdown", event => {
  const id = event.target.closest(".dot")?.dataset.at?.slice(4), device = id && deviceOf(id);

  if (event.button || !device?.taken || !godly())
    return;

  event.stopImmediatePropagation();
  drag = { id, index: device.index, pointer: event.pointerId, from: [event.clientX, event.clientY] };
}, true);
addEventListener("selectstart", event => { if (drag) event.preventDefault(); });
addEventListener("pointermove", event => {
  if (event.pointerId !== drag?.pointer)
    return;

  if (!drag.at && Math.hypot(event.clientX - drag.from[0], event.clientY - drag.from[1]) < 5)
    return;

  const box = $("map-field").getBoundingClientRect(), inside = value => Math.min(1, Math.max(0, value));
  drag.at = { x: inside((event.clientX - box.left) / box.width), y: inside((event.clientY - box.top) / box.height) };
  void call("move", drag.index, drag.at.x, drag.at.y);
});
for (const type of ["pointerup", "pointercancel"]) addEventListener(type, event => {
  if (event.pointerId !== drag?.pointer)
    return;

  wasDragged = !!drag.at;
  const device = deviceOf(drag.id);
  if (device && drag.at) Object.assign(device, drag.at), seen = view;
  drag = null;
  setTimeout(() => { wasDragged = false; }, 0);
});
addEventListener("click", event => { if (wasDragged) { event.stopImmediatePropagation(); event.preventDefault(); } }, true);
