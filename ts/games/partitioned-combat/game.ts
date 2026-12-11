import { definePartitionedGame } from "../authoring.js";

// An attack admitted while its attacker locally appeared alive still lands on replay.
export default definePartitionedGame({
  fields: { aHealth: 100, bHealth: 100, reconciledKills: 0 },
  targets: {},
  predicates: {
    aAlive: { source: "field", name: "aHealth", atLeast: 1 },
    bAlive: { source: "field", name: "bHealth", atLeast: 1 },
  },
  operations: {
    environmentA: {
      apply: [{ field: "aHealth", kind: "subtract", value: 100 }],
      reconcile: [{ field: "aHealth", kind: "subtract", value: 100 }],
    },
    killA: {
      predicate: "bAlive",
      apply: [{ field: "aHealth", kind: "subtract", value: 100 }],
      reconcile: [
        { field: "aHealth", kind: "subtract", value: 100 },
        { field: "reconciledKills", kind: "add", value: 1 },
      ],
    },
    killB: {
      predicate: "aAlive",
      apply: [{ field: "bHealth", kind: "subtract", value: 100 }],
      reconcile: [
        { field: "bHealth", kind: "subtract", value: 100 },
        { field: "reconciledKills", kind: "add", value: 1 },
      ],
    },
  },
});
