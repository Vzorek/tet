import type { Players, Player } from "./schwi.js";

const artefacts = ["Crown", "Idol", "Mask"];
const portals = ["North", "South"];

// Each stays as long as it says, then goes on.
const chargers = {
  West: { position: "West", dwellSeconds: { min: 2, max: 4 } },
  Middle: { position: "Middle", dwellSeconds: { min: 2, max: 4 } },
  East: { position: "East", dwellSeconds: { min: 2, max: 4 } },
};
const station = (position: string) => ({ position, dwellSeconds: { min: 12, max: 18 } });
const stations = {
  Crown: station("Crown"), Idol: station("Idol"), Mask: station("Mask"),
  North: station("North"), South: station("South"),
};

// The charger by each place.
const beside: Record<string, string> = { Crown: "West", Idol: "Middle", Mask: "East", North: "Middle", South: "East" };

// A player beams wherever there is something to beam at.
function beam(player: Player, place: string) {
  if (!(place in chargers)) player.hold("button");
}

// Of these, the first this player did not see finished: an artefact green, or a portal closed.
function unfinished(player: Player, places: string[], finished: string) {
  return places.find(place => !player.saw(place)?.startsWith(finished));
}

// Somebody who keeps an artefact charged, and fetches charge when they need it.
const keep = (artefact: "Crown" | "Idol" | "Mask") => ({
  objectives: { ...chargers, [artefact]: station(artefact) },
  speed: { min: 1.4, max: 2 },
  strategy: (player: Player) => ({ [player.state.charge < 150 ? beside[artefact] : artefact]: 1 }),
  onObjectiveReached: beam,
});

export default {
  // Knows the rules. One beam cannot outpace an artefact's fade, so the hunters gather: they all take the first artefact
  // that is not green, then the next, and when all are, the portals.
  hunter: {
    objectives: { ...chargers, ...stations },
    speed: { min: 1.6, max: 2.2 },
    strategy(player, place) {
      if (player.state.charge < 150) return { [beside[place] ?? "Middle"]: 1 };

      const next = unfinished(player, artefacts, "green") ?? unfinished(player, portals, "closed");

      // Still locked: some artefact must have faded meanwhile. They look around.
      if (next && player.saw(next)?.startsWith("locked")) return { Crown: 1, Idol: 1, Mask: 1, [next]: 1 };

      return { [next ?? "Crown"]: 1 };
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
      if (player.saw(place)?.includes("beams=0")) player.hold("button");
    },
  },
} satisfies Players;
