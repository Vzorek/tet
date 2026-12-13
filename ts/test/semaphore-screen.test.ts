import assert from "node:assert/strict";
import { test } from "node:test";
import { screenHelpers } from "./screen-copies.js";

// devices/semaphore/screen.js, the helper of semaphore device adapters (docs/screens.md): show() writes the 12 LEDs'
// colours, LED 0 first, and charge() draws a bar of rounded twelfths.
const helpers = await screenHelpers("semaphore", ["ghostbuster/semaphore-screen.ts"]);

// The original and the copy in the GhostBuster folder (screen-copies.ts).
for (const [name, helper] of helpers) {
  test(`The semaphore screen helper lights a bar of rounded twelfths and writes 12 colours (${name})`, async () => {
    const { fill, charge, show } = await import(helper) as {
      fill(colour: string): string[];
      charge(value: number, max: number, colour: string): string[];
      show(leds: string[]): string;
    };
    const lit = (leds: string[]) => leds.filter(led => led === "#ff0000").length;

    assert.equal(show(fill("#00ff00")), JSON.stringify(Array(12).fill("#00ff00")));

    // 360 in twelfths of 30, rounded: none for 0, half a twelfth lights one, all 12 at 360.
    assert.deepEqual([0, 14, 15, 30, 44, 45, 180, 344, 345, 360, 400].map(value => lit(charge(value, 360, "#ff0000"))),
      [0, 0, 1, 1, 1, 2, 6, 11, 12, 12, 12]);
    assert.deepEqual(charge(45, 360, "#ff0000"), ["#ff0000", "#ff0000", ...Array(10).fill("#000000")]);
    assert.equal(show(charge(0, 360, "#ff0000")), JSON.stringify(Array(12).fill("#000000")));

    // A max below 12, down to 1, and one that is no multiple of 12: 0 none, max all, in between in proportion.
    assert.deepEqual([0, 1].map(value => lit(charge(value, 1, "#ff0000"))), [0, 12]);
    assert.deepEqual([0, 1, 2, 3, 4, 5].map(value => lit(charge(value, 5, "#ff0000"))), [0, 2, 5, 7, 10, 12]);
    assert.deepEqual([0, 1, 50, 89, 100].map(value => lit(charge(value, 100, "#ff0000"))), [0, 0, 6, 11, 12]);
  });
}
