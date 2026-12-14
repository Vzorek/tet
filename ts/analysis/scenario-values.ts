// The values a setup tool works out for a scenario's devices, as for a setup file's rows (docs/tutorial.md#scenariojson). Apart
// from setup-file.ts, which needs TypeScript, so that Studio's page and its simulator take it without the compiler.
import type { RuntimePackage } from "./runtime-package.js";

/** A scenario's device, as `scenarioValues` reads it (docs/tutorial.md#scenariojson). */
interface ScenarioDevice {
  className?: string;
  identifier?: string;
  values?: Record<string, number>;
}

/**
 * A scenario with the values a setup tool works out for a row (docs/tutorial.md#scenariojson), as the setup file's rows
 * get them (`derivedValues` in setup-file.ts): each device with an `identifier` gets, of its class or, without one, of every class a
 * device may play, the position of its identifier in a list read by `setup.fromIdentifier`, and, for a graph the
 * scenario's values give as links (`"network": ["A-B", "B-C"]`), the bits of its node's neighbours. A list the
 * scenario does not give is "1", "2" and so on, as few as the game takes, and joins the values. A value the device gives
 * itself must be the one worked out. The graphs leave the values, as they go to no device.
 * @throws Error Naming a link or a value that does not fit.
 */
export function scenarioValues<S extends { values?: Record<string, unknown>; devices: readonly ScenarioDevice[] }>(
  game: RuntimePackage, scenario: S): S & { values?: Record<string, unknown> } {
  const values = scenario.values ?? {};
  const lists = new Map<string, readonly string[]>();
  for (const key of game.keys.filter(item => item.kind === "names")) {
    const given = values[key.name];
    lists.set(key.name, Array.isArray(given) ? given.map(String) : Array.from({ length: key.min }, (_, i) => String(i + 1)));
  }
  // Of each graph the scenario gives: per node, the bits of the nodes it links to.
  const graphs = new Map<string, number[]>();
  for (const key of game.keys) {
    if (!key.derived || !("graph" in key.derived) || graphs.has(key.derived.graph)) continue;
    const { graph, nodes: listName } = key.derived;
    const given = values[graph];
    const nodes = lists.get(listName) ?? [];
    if (given === undefined) continue;
    if (!Array.isArray(given)) throw new Error(`${graph} is a list of links, each two names of ${listName}: ["A-B", "B-C"]`);
    const bits = nodes.map(() => 0);
    for (const link of given) {
      const ends = String(link).split("-");
      const [a, b] = ends.map(end => nodes.indexOf(end));
      if (ends.length !== 2 || a < 0 || b < 0 || a === b) {
        throw new Error(`${link} is not a link of ${graph}: two names of ${listName} with a '-' between: ${nodes.join(", ")}`);
      }
      bits[a] |= 1 << b;
      bits[b] |= 1 << a;
    }
    graphs.set(graph, bits.map(item => item >>> 0));
  }

  const byKey = new Map(game.keys.map(key => [key.key, key]));
  const residents = game.classes.filter(item => !item.root && !item.guest);
  const keysOf = (className: string | undefined) => [...new Set((className ? residents.filter(item => item.name === className)
    : residents).flatMap(item => item.requiredKeys.map(key => byKey.get(key)!).filter(key => key?.derived)))];
  const devices = scenario.devices.map(device => {
    if (!device.identifier) return device;
    const derived = keysOf(device.className);
    const out: Record<string, number> = {};
    for (const key of derived) {
      if (key.derived && "from" in key.derived) {
        const position = lists.get(key.derived.names)?.indexOf(device.identifier) ?? -1;
        if (position >= 0) out[key.name] = position;
      }
    }
    for (const key of derived) {
      if (!key.derived || !("graph" in key.derived)) continue;
      const node = out[key.derived.node];
      const bits = graphs.get(key.derived.graph);
      if (node !== undefined && bits) out[key.name] = bits[node];
    }
    for (const [name, value] of Object.entries(out)) {
      const given = device.values?.[name];
      if (given !== undefined && given !== value) {
        throw new Error(`${device.identifier}'s ${name} is ${value}, from its identifier and the scenario's values; it gives ${given}`);
      }
    }
    return Object.keys(out).length ? { ...device, values: { ...device.values, ...out } } : device;
  });
  // A list it does not give joins the values: the setup that Studio and `tet test --explore` make, as the admin page makes
  // one, names it.
  const kept = Object.fromEntries([...Object.entries(values).filter(([name]) => !graphs.has(name)),
    ...[...lists].filter(([name]) => !Object.hasOwn(values, name))]);
  return { ...scenario, ...Object.keys(kept).length || scenario.values ? { values: kept } : {}, devices };
}
