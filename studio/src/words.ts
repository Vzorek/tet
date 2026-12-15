// The app's own words, around the admin page's (docs/app.md): its bar, its menus, and what it asks. They follow the language that the
// admin page shows, `bricks-language` in the browser, else the browser's (admin/web/live.js), and change with it.
export type Language = "en" | "cs";

const en = {
  editor: "Editor",
  editorTitle: "Editor: the game's files, and its build",
  prepare: "Prepare",
  prepareTitle: "Prepare: the root, the game, its setup, the devices and the map",
  play: "Play",
  playTitle: "Play: start, pause and watch the game",
  mode: "Mode",
  target: "Target",
  targetMenu: "Where Build and run runs",
  simulated: "Simulated devices",
  simulatedTitle: "The simulator: devices and players of scenario.json and players.ts",
  real: "Real devices",
  realTitle: "Real devices need the root of tet studio, or a browser with Web Serial on the site",
  build: "Build",
  buildTitle: "Build (Ctrl+B)",
  run: "Build and run",
  runTitle: "Build and run (F5)",
  stageRunTitle: "Build and run (F5): the game on simulated devices",
  noSimulation: "No simulated devices yet: Build and run makes them.",
  notThere: "The page is not there yet. If it stays so, reload with the browser's button.",
  building: "Building…",
  built: "Built",
  builtWarning: "Built, with a warning in the Editor",
  builtWarnings: "Built, with {n} warnings in the Editor",
  buildFailed: "Build failed: see the problems in the Editor",
  problems: "Problems",
  agentSession: "Agent's session {name}: the game an agent plays, not yours",
  agentShort: "Agent · {name}",
  bundleQ: "Play the game of this bundle, {game}, on simulated devices, with the devices of its setup? It takes the place of this project's game there until ▶.",
  menu: "Menu",
  file: "File",
  edit: "Edit",
  buildMenu: "Build",
  view: "View",
  help: "Help",
};
type Key = keyof typeof en;

const cs: Record<Key, string> = {
  editor: "Editor",
  editorTitle: "Editor: soubory hry a její sestavení",
  prepare: "Příprava",
  prepareTitle: "Příprava: ústředna, hra, nastavení hry, zařízení a mapa",
  play: "Hra",
  playTitle: "Hra: spustit, pozastavit a sledovat hru",
  mode: "Režim",
  target: "Kde se hraje",
  targetMenu: "Kde se hra po sestavení spustí",
  simulated: "Simulovaná zařízení",
  simulatedTitle: "Simulátor: zařízení a hráči ze scenario.json a players.ts",
  real: "Skutečná zařízení",
  realTitle: "Skutečná zařízení potřebují ústřednu z tet studio, nebo prohlížeč s Web Serial na webu",
  build: "Sestavit",
  buildTitle: "Sestavit (Ctrl+B)",
  run: "Sestavit a spustit",
  runTitle: "Sestavit a spustit (F5)",
  stageRunTitle: "Sestavit a spustit (F5): hra na simulovaných zařízeních",
  noSimulation: "Zatím žádná simulovaná zařízení: vytvoří je Sestavit a spustit.",
  notThere: "Stránka tu ještě není. Pokud se neobjeví, načtěte ji znovu tlačítkem prohlížeče.",
  building: "Sestavuji…",
  built: "Sestaveno",
  builtWarning: "Sestaveno, s varováním v Editoru",
  builtWarnings: "Sestaveno, počet varování v Editoru: {n}",
  buildFailed: "Sestavení selhalo: chyby jsou v Editoru",
  problems: "Chyby",
  agentSession: "Relace agenta {name}: hra, kterou hraje agent, ne vaše",
  agentShort: "Agent · {name}",
  bundleQ: "Hrát hru z tohoto balíčku, {game}, na simulovaných zařízeních, se zařízeními její přípravy? Nahradí tam hru tohoto projektu, dokud nestisknete ▶.",
  menu: "Nabídka",
  file: "Soubor",
  edit: "Úpravy",
  buildMenu: "Sestavení",
  view: "Zobrazit",
  help: "Nápověda",
};

const tables: Record<Language, Record<Key, string>> = { en, cs };

/** The menus' labels in Czech, by their English ones; a label not here, such as an example's or a project's name, stays as it is. */
const menuCs: Record<string, string> = {
  File: "Soubor", Edit: "Úpravy", Build: "Sestavení", View: "Zobrazit", Help: "Nápověda",
  "New project…": "Nový projekt…", "Open project…": "Otevřít projekt…", "Open project file…": "Otevřít soubor projektu…",
  "Open recent": "Otevřít nedávné", "Open example": "Otevřít příklad", Save: "Uložit", "Save as…": "Uložit jako…",
  "Reload from disk": "Načíst znovu z disku", "Open bundle…": "Otevřít balíček…", "Export bundle": "Exportovat balíček",
  "Game alone": "Jen hru", "Game and its setups": "Hru a její přípravy", "Export package": "Exportovat soubor hry",
  "Export project file": "Exportovat soubor projektu", "Close editor": "Zavřít editor",
  Undo: "Zpět", Redo: "Znovu", Find: "Najít", Replace: "Nahradit",
  "Build and run": "Sestavit a spustit", "Simulated devices": "Simulovaná zařízení", "Real devices": "Skutečná zařízení",
  Explorer: "Průzkumník", "Build & verification": "Sestavení a ověření", "Scenario editor": "Editor scénáře",
  "Record a trace": "Nahrát průběh", "Deploy & monitor devices": "Nasadit a sledovat zařízení",
  "Your first game": "Vaše první hra", Rules: "Pravidla", State: "Stav", "Screens and buttons": "Obrazovky a tlačítka",
  Setups: "Přípravy", "Build messages": "Hlášení sestavení", "Running a game": "Jak vést hru", "All documentation": "Celá dokumentace",
};
/** A menu's label in the language shown. */
export function menuWord(label: string): string {
  return language() === "cs" ? (menuCs[label] ?? label) : label;
}
const languageKey = "bricks-language";

/** The language the admin page shows. */
export function language(): Language {
  let stored: string | null = null;
  try {
    stored = localStorage.getItem(languageKey);
  } catch {
    /* None kept. */
  }
  if (stored === "en" || stored === "cs") return stored;
  return navigator.languages.map((l) => l.slice(0, 2)).find((l): l is Language => l === "en" || l === "cs") ?? "en";
}

/** The words of `key`, with `{name}` and the like filled in from `values`. */
export function say(key: Key, values: Record<string, string | number> = {}): string {
  return tables[language()][key].replace(/\{(\w+)\}/g, (all, name) => (name in values ? String(values[name]) : all));
}

/**
 * Puts the words on the page: `data-say` is an element's own, `data-say-title` what it shows when pointed at, `data-say-label` its name;
 * again each time the admin page, in its frame, changes the language, and then `then`.
 */
export function translatePage(then: () => void = () => {}) {
  const put = (again = false) => {
    document.documentElement.lang = language();
    for (const item of document.querySelectorAll<HTMLElement>("[data-say],[data-say-title],[data-say-label]")) {
      const { say: own, sayTitle, sayLabel } = item.dataset;
      if (own) item.textContent = say(own as Key);
      if (sayTitle) item.title = say(sayTitle as Key);
      if (sayLabel) item.setAttribute("aria-label", say(sayLabel as Key));
    }
    if (again) then();
  };
  window.addEventListener("storage", (event: StorageEvent) => {
    if (event.key === languageKey) put(true);
  });
  put();
}
