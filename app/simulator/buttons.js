// A game's buttons, read from its device adapters, for the simulated players and the device's box in Play. A module of its own,
// without imports, because the simulator's page (simulator.js) loads it beside itself, where game.js's imports do not resolve.

/**
 * The buttons of each device class on each device type, from the game's device adapters: those held and those pressed,
 * as `buttons[className][deviceType]`. An adapter's type is the one its `defineAdapter<typeof cls, "type">` names, else
 * the key that names its file in the package's `adapters` (a family, such as `logic`, as it is), else `*`, any type.
 */
export function buttonsOf(files) {
  const out = {};

  for (const { name, type, text } of adaptersOf(files)) {
    const held = [...text.matchAll(/\.read\(\s*["'`]([^"'`]+)/g)].map(match => match[1]);
    (out[name] ??= {})[type] = { held: [...new Set(held)], pressed: keys(text, /\bon:\s*\{/.exec(text)) };
  }

  return out;
}

/** The file of the device adapter that a device of `className` and `deviceType` runs, as `buttonsOf` finds them; undefined if none. */
export function adapterFile(files, className, deviceType = "generic") {
  const own = adaptersOf(files).filter(({ name }) => name === className);
  const of = wanted => own.findLast(({ type }) => wanted(type))?.file;
  return of(type => type === deviceType) ?? of(type => deviceType.startsWith(type + "-")) ?? of(type => type === "*");
}

/** The device adapters among the game's files: each its file, its text, its class's name and its device type (`buttonsOf`). */
function adaptersOf(files) {
  const types = new Map();

  for (const text of Object.values(files))
    for (const [, type, file] of text.matchAll(/["']?([\w.-]+)["']?\s*:\s*["'`]\.\/([\w.-]+)\.(?:ts|js)["'`]/g))
      types.set(file, type);

  const out = [];

  for (const [file, text] of Object.entries(files)) {
    const adapter = /defineAdapter<\s*typeof\s+(\w+)\s*(?:,\s*["'`]([\w.-]+)["'`]\s*)?>/.exec(text);

    if (!adapter)
      continue;

    const [, name, typed] = adapter;
    const type = typed ?? types.get(file.replace(/^.*\//, "").replace(/\.ts$/, "")) ?? "*";
    out.push({ file, text, name, type });
  }

  return out;
}

/** The buttons of a device of `className` and `deviceType` (`buttonsOf`): its type's, its family's, or any type's. */
export function buttonsFor(buttons, className, deviceType = "generic") {
  const types = buttons?.[className] ?? {};
  const family = Object.keys(types).find(key => deviceType.startsWith(key + "-"));
  return types[deviceType] ?? (family && types[family]) ?? types["*"] ?? { held: [], pressed: [] };
}

/** The keys of the object that `start` found the beginning of. */
function keys(text, start) {
  const out = [];
  let depth = 0, due = true;

  for (let i = start ? start.index + start[0].length : text.length; i < text.length && depth >= 0; ++i) {
    const key = due && /^(\w+|"[^"]+"|'[^']+')/.exec(text.slice(i));

    if (key) {
      out.push(key[1].replace(/["']/g, ""));
      due = false;
    }

    if (text[i] === "," && depth === 0)
      due = true;

    depth += "{[(".includes(text[i]) ? 1 : "}])".includes(text[i]) ? -1 : 0;
  }

  return out;
}
