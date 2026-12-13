// Runs the admin's own page (admin/web) against a simulated game: answers what the page asks of the service, moves the
// dots to where the players are, and adds speed, step and a device's screen and buttons. See docs/tutorial.md.
import { IsolatedWorker } from "./isolated.js";

const $ = id => document.getElementById(id);
const make = (tag, text = "", props = {}) => Object.assign(document.createElement(tag), { textContent: text, ...props });
const texts = {
  en: { speed: "Speed", step: "A second further", back: "Back to the game's code", code: "Code", again: "Play it again from the start", take: "Take this player over", give: "Let the player play again", time: "Time of the game", root: "What the organizer's device shows",
    dragMe: "Drag the dot to walk", going: "goes to", hold: "Hold",
    card: "Hold it to the station", sure: "Once more to hold it there", away: "Take it away" },
  cs: { speed: "Rychlost", step: "O sekundu dál", back: "Zpět ke kódu hry", code: "Kód", again: "Hrát znovu od začátku", take: "Převzít hráče", give: "Vrátit hráče", time: "Čas hry", root: "Co ukazuje zařízení organizátora", dragMe: "Táhni tečku a jdi", going: "jde k",
    hold: "Drž", card: "Přilož ke stanovišti", sure: "Ještě jednou a přiložíš", away: "Odeber" },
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
for (const [name, shared] of [["localStorage", ["bricks-language", "bricks-theme"]], ["sessionStorage", []]]) {
  const own = memory(window[name], shared);
  Object.defineProperty(window, name, { configurable: true, get: () => own });
}

const here = name => new URL(name, location.href);
const [script, engine, wasm] = await Promise.all([
  fetch(here("./worker.js")).then(reply => reply.text()), fetch(here("../wasm/tet_simulator.js")).then(reply => reply.text()),
  fetch(here("../wasm/tet_simulator.wasm")).then(reply => reply.arrayBuffer())]);
const worker = new IsolatedWorker(script), calls = new Map(), patienceMs = 10000;
let lastCall = 0, ended = "";
worker.onmessage = ({ data }) => {
  const its = calls.get(data?.id);

  if (!its)
    return;

  calls.delete(data.id);
  clearTimeout(its.timer);
  data.error !== undefined ? its.reject(new Error(String(data.error))) : its.resolve(data.result);
};
worker.onerror = event => end(event.message);

/// The simulation is over: it crashed, or somebody's code runs without an end.
function end(why) {
  if (ended)
    return;

  ended = why;
  worker.terminate();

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

  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => end("The simulation was stopped: for 10 seconds it did not answer. Does something in players.ts repeat without an end?"), patienceMs);
    calls.set(++lastCall, { resolve, reject, timer });
    worker.postMessage({ id: lastCall, method, args });
  });
}

const payload = await new Promise(resolve => {
  addEventListener("message", ({ data, origin }) => {
    if (origin === location.origin && data?.type === "tet-simulated-game")
      resolve(data);
  });
  parent.postMessage({ type: "tet-simulator-ready" }, location.origin);
});
let view, seen, seenAt = 0;

try {
  view = seen = await call("load", { engine, wasm }, payload.game);
} catch (error) {
  parent.postMessage({ type: "tet-simulator-failed", message: error.message }, location.origin);
  throw error;
}

// The page asks its service as ever, and the simulation answers.
const ownFetch = window.fetch.bind(window);
window.fetch = async (url, init) => {
  const json = (body, status) => new Response(body, { status, headers: { "Content-Type": "application/json" } });

  try {
    if (url === "/api/workspace")
      return json(JSON.stringify(await call("execute", String(init.body))), 200);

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

/// What admin/web looks for (docs/admin-internals.md).
window.tetSimulator = {
  refreshMs: 1000,
  placements: () => view.devices.filter(d => d.on).map(d => ({ device: d.id, x: d.x * 10000, y: d.y * 10000, kind: d.mobile ? "mobile" : "static" })),
  // Players who carry no device, only cards: the root knows nothing of them.
  people: () => view.devices.filter(d => !d.device).map(d => ({ id: d.id, kind: "member", class: "", name: d.name, heard: 0, values: [], broken: false })),
  fill,
  bar: () => bar(),
};

const live = await import("./live.js"), { icons } = live;
const say = key => texts[live.language === "cs" ? "cs" : "en"][key];

let speed = 1, playing = false;

/// The screen, lights and buttons of a device, in its box.
function fill({ id }, box) {
  const device = deviceOf(id);

  if (!device)
    return;

  if (!box.simulated) {
    box.simulated = make("div", "", { className: "simulated" });
    box.screen = make("div", "", { className: "screen" });
    box.screen.append(make("i"), make("span"));
    box.going = make("p", "", { className: "hint" });
    box.controls = make("div", "", { className: "controls" });
    box.simulated.append(box.screen, box.going, box.controls);
    box.body.prepend(box.simulated);
    const { held = [], pressed = [] } = payload.game.buttons[device.className] ?? {};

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

  // Somebody who carries no device has no screen.
  box.screen.hidden = !device.device;
  const text = device.on ? readable(device.shown ?? "") : "";
  const light = lightOf(device);
  box.screen.firstElementChild.hidden = !light;
  box.screen.firstElementChild.style.background = light ?? "";
  write(box.screen.lastElementChild, text || "–");
  write(box.going, device.taken ? say("dragMe") : device.going && device.going !== "start" ? `${say("going")} ${device.going}` : "");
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
/// The light of a device whose screen names a colour.
const lights = { red: "#d6402f", green: "#2fa84f", blue: "#2f6fd0", yellow: "#e3b81f", orange: "#e0761f", white: "#ffffff", purple: "#8a4fd0" };
function lightOf(device) { return lights[/\b(red|green|blue|yellow|orange|white|purple)\b/.exec(device.on && device.shown || "")?.[1]]; }
function write(element, text) { if (element.textContent !== text) element.textContent = text; }
/// A screen that is JSON, as lines.
function readable(shown) {
  try {
    const data = JSON.parse(shown);
    return typeof data === "object" && data ? Object.entries(data).map(([key, value]) => `${key} ${value}`).join("\n") : shown;
  } catch { return shown; }
}

// Speed and step, beside start and pause.
const speeds = [1, 2, 5, 10, 20];
const tool = (id, html, key, onclick) => {
  const button = make("button", "", { id, className: "icon", innerHTML: html, onclick });
  button.dataset.say = key;
  return button;
};
const pace = tool("tool-speed", "1×", "speed", () => { speed = speeds[(speeds.indexOf(speed) + 1) % speeds.length]; pace.textContent = speed + "×"; });
const step = tool("tool-step", '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M6 4l9 8-9 8zM19 5v14"/></svg>', "step", async () => { if (!view.running) show(await call("step")); });
const clock = make("span", "0:00", { id: "simulated-time" });
clock.dataset.say = "time";
// What the first device, the root, shows: how far the players are, and once they won, when.
const root = make("span", "", { id: "simulated-root" });
root.dataset.say = "root";
let wonAt = "";
$("tool-play").after(pace, step, clock, root);
pace.oncontextmenu = event => { event.preventDefault(); speed = 1; pace.textContent = "1×"; };

/// The game begins anew by loading the simulation again, and setting up is done where the game is written.
addEventListener("click", event => {
  const button = event.target.closest?.("#tool-new,#switch,.brand");

  if (!button)
    return;

  event.preventDefault(); event.stopImmediatePropagation();

  if (button.id === "switch" && !event.target.closest("a:last-child")) parent.postMessage({ type: "tet-simulator-back" }, location.origin);
  if (button.id === "tool-new") parent.postMessage({ type: "tet-simulator-again" }, location.origin);
}, true);
function bar() {
  for (const item of document.querySelectorAll("[data-say]")) { item.title = say(item.dataset.say); item.setAttribute("aria-label", item.title); }
  if (!step.isConnected) return;

  const [code] = $("switch").children;
  code.title = say("back"); code.firstElementChild.innerHTML = icons.pen; code.lastElementChild.textContent = say("code");
  $("tool-new").title = say("again"); $("tool-new").setAttribute("aria-disabled", false);
  step.setAttribute("aria-disabled", view.running);
}

document.body.classList.add("simulating");
await import("./app.js");

bar();

function show(next) {
  seen = view; view = next; seenAt = performance.now();
  const s = Math.floor(view.time);
  write(clock, `${Math.floor(s / 60)}:${String(s % 60).padStart(2, "0")}`);
  const shown = view.devices[0]?.shown ?? "", won = shown.startsWith("won");
  wonAt = won ? wonAt || clock.textContent : "";
  root.classList.toggle("won", won);
  write(root, won ? `${shown} ${wonAt}` : shown);

  if (view.problem)
    trouble(view.problem);
}
let troubled = "";
function trouble(message) {
  if (message === troubled)
    return;

  troubled = message;
  $("notice").textContent = message; $("notice").className = "error"; $("notice-close").hidden = false;
}

// Time passes in tenths of a second of the game; between them the dots walk on.
let wall = performance.now(), owed = 0;
async function pass() {
  if (ended)
    return;

  const now = performance.now();
  owed = Math.min(owed + (now - wall) / 1000 * speed, 0.2 * speed);
  wall = now;
  const seconds = Math.floor(owed * 10) / 10;

  if (view.running && seconds > 0 && !playing) {
    owed -= seconds; playing = true;

    try { show(await call("play", seconds)); } catch (error) { trouble(error.message); } finally { playing = false; }
  } else if (!view.running) {
    owed = 0;
    if (!playing) { playing = true; try { show(await call("play", 0)); } catch (error) { trouble(error.message); } finally { playing = false; } }
  }
}
setInterval(pass, 50);

let drag = null;
function draw() {
  const part = Math.min(1, (performance.now() - seenAt) / 100);

  for (const dot of document.querySelectorAll("#map-field .dot")) {
    const id = dot.dataset.at?.slice(4), device = deviceOf(id), from = seen.devices.find(d => d.id === id) ?? device;

    if (!device)
      continue;

    const at = drag?.id === id && drag.at ? drag.at : { x: from.x + (device.x - from.x) * part, y: from.y + (device.y - from.y) * part };
    dot.style.left = at.x * 100 + "%"; dot.style.top = at.y * 100 + "%";
    dot.classList.toggle("taken", device.taken); dot.classList.toggle("busy", device.held.length > 0);
    // Nobody is out of sight here, and whoever is not there is not seen.
    dot.hidden = !device.on; dot.style.opacity = 1;
    const light = lightOf(device);
    dot.classList.toggle("lit", !!light);
    dot.style.setProperty("--kind", light ?? kinds.get(device.className));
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

  if (event.button || !device?.taken)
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
