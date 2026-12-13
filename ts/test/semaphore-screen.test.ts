import assert from "node:assert/strict";
import { test } from "node:test";
import { screenHelpers } from "./screen-copies.js";

// devices/semaphore/screen.js, the helper of semaphore device adapters (docs/screens.md): show() writes the 12 LEDs'
// colours, LED 0 first, and charge() draws a bar as GhostBuster's original firmware did.
const helpers = await screenHelpers("semaphore", ["ghostbuster/semaphore-screen.ts"]);

// The original and the copy in the GhostBuster folder (screen-copies.ts).
for (const [name, helper] of helpers) {
  test(`The semaphore screen helper lights a bar of whole twelfths and writes 12 colours (${name})`, async () => {
    const { fill, charge, show } = await import(helper) as {
      fill(colour: string): string[];
      charge(value: number, max: number, colour: string): string[];
      show(leds: string[]): string;
    };
    const lit = (leds: string[]) => leds.filter(led => led === "#ff0000").length;

    assert.equal(show(fill("#00ff00")), JSON.stringify(Array(12).fill("#00ff00")));

    // 360 in twelfths of 30: one LED for anything over 0, all 12 over 330.
    assert.deepEqual([0, 1, 30, 31, 330, 331, 360].map(value => lit(charge(value, 360, "#ff0000"))), [0, 1, 1, 2, 11, 12, 12]);
    assert.deepEqual(charge(31, 360, "#ff0000"), ["#ff0000", "#ff0000", ...Array(10).fill("#000000")]);
    assert.equal(show(charge(0, 360, "#ff0000")), JSON.stringify(Array(12).fill("#000000")));
  });
}
