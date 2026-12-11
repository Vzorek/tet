import { definePartitionedGame } from "./authoring.js";

export default definePartitionedGame({
  fields: { resources: 1, purchases: 0, rejected: 0 },
  targets: { factory: "flag", visits: "counter" },
  predicates: {
    hasSupply: { source: "field", name: "resources", atLeast: 1 },
    visitedCamp: { source: "target", name: "visits", atLeast: 1 },
  },
  operations: {
    spend: {
      predicate: "hasSupply",
      apply: [
        { field: "resources", kind: "subtract", value: 1 },
        { field: "purchases", kind: "add", value: 1 },
      ],
      reconcile: [{ field: "rejected", kind: "add", value: 1 }],
    },
    visitCamp: {
      contribution: { target: "visits", value: 1 },
      requiresStable: true,
    },
    unlockFactory: {
      predicate: "visitedCamp",
      contribution: { target: "factory", value: 1 },
      requiresStable: true,
      verification: {
        property: "predicate-monotonicity",
        predicate: { kind: "ge", left: { kind: "field", name: "visits" }, right: { kind: "int", value: 1 } },
        model: {
          fields: { visits: "int" },
          transitions: {},
          order: { kind: "le", left: { kind: "field", name: "visits", scope: "left" }, right: { kind: "field", name: "visits", scope: "right" } },
        },
      },
    },
  },
});
