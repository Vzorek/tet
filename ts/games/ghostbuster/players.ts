import type { Players, Player } from "./schwi.js";

const artefacts = ["Crown", "Idol", "Mask"];
const packs = ["Ann", "Ben", "Cat", "Dan", "Eve", "Filip", "Gus", "Hana", "Olga", "Petr"];
// What the semaphores' LEDs show (*-semaphore.ts): an artefact's bar is green from its goal on, a pack's while it fires.
const green = "#00ff00";
const beaming = "#4b6432";

// Each stays as long as it says, then goes on.
const chargers = {
  West: { position: "West", dwellSeconds: { min: 2, max: 4 } },
  Middle: { position: "Middle", dwellSeconds: { min: 2, max: 4 } },
  East: { position: "East", dwellSeconds: { min: 2, max: 4 } },
};
const station = (position: string) => ({ position, dwellSeconds: { min: 12, max: 18 } });
const stations = { Crown: station("Crown"), Idol: station("Idol"), Mask: station("Mask") };

// The charger by each place.
const beside: Record<string, string> = { Crown: "West", Idol: "Middle", Mask: "East" };

// A player beams wherever there is something to beam at.
function beam(player: Player, place: string) {
  if (!(place in chargers)) player.hold("sw1");
}

// The first artefact this player did not see green.
function unfinished(player: Player) {
  return artefacts.find(place => !player.saw(place)?.includes(green));
}

// Somebody who keeps an artefact charged, and fetches charge when they need it.
const keep = (artefact: "Crown" | "Idol" | "Mask") => ({
  objectives: { ...chargers, [artefact]: station(artefact) },
  speed: { min: 1.4, max: 2 },
  strategy: (player: Player) => ({ [player.state.charge < 150 ? beside[artefact] : artefact]: 1 }),
  onObjectiveReached: beam,
});

export default {
  // Knows the rules: every artefact green at the same time wins. One beam cannot outpace an artefact's fade, so the
  // hunters gather: they all take the first artefact that is not green, then the next. When they saw all of them green,
  // they go round them, to keep them so.
  hunter: {
    objectives: { ...chargers, ...stations },
    speed: { min: 1.6, max: 2.2 },
    strategy(player, place) {
      if (player.state.charge < 150) return { [beside[place] ?? "Middle"]: 1 };

      const next = unfinished(player);
      return next ? { [next]: 1 } : { Crown: 1, Idol: 1, Mask: 1 };
    },
    onObjectiveReached: beam,
  },

  // Stay behind, each by their own artefact, so that it keeps what the hunters charged.
  crownKeeper: keep("Crown"),
  idolKeeper: keep("Idol"),

  // Plays for the first time: wanders anywhere, and finds a charger by chance.
  novice: {
    objectives: { ...chargers, ...stations },
    speed: { min: 0.8, max: 1.4 },
    onObjectiveReached: beam,
  },

  // Plays against them: gets angry beside an artefact, unless a beam repels it, and moves on.
  ghost: {
    objectives: {
      Crown: { position: "Crown", dwellSeconds: { min: 2, max: 4 } },
      Idol: { position: "Idol", dwellSeconds: { min: 2, max: 4 } },
      Mask: { position: "Mask", dwellSeconds: { min: 2, max: 4 } },
      hideout: { position: { x: 70, y: 8 }, dwellSeconds: { min: 10, max: 25 } },
    },
    speed: { min: 1.2, max: 1.8 },
    onObjectiveReached(player, place) {
      if (!packs.some(pack => player.saw(pack)?.includes(beaming))) player.hold("sw1");
    },
  },
} satisfies Players;
