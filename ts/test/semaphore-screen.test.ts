import assert from "node:assert/strict";
import { test } from "node:test";
import { screenHelpers } from "./screen-copies.js";

// devices/semaphore/screen.js, the helper of semaphore device adapters (docs/screens.md): charge() draws a bar of rounded
// twelfths on the render's `api.leds`.
const helpers = await screenHelpers("semaphore", ["ghostbuster/semaphore-screen.ts"]);

// The original and the copy in the GhostBuster folder (screen-copies.ts).
for (const [name, helper] of helpers) {
  test(`The semaphore screen helper lights a bar of rounded twelfths on all 12 LEDs (${name})`, async () => {
    const { charge } = await import(helper) as {
      charge(leds: { set(index: number, colour: number): void }, value: number, max: number, colour: number): void;
    };
    // The LEDs as the render's `api.leds` was told.
    const bar = (value: number, max: number) => {
      const leds: number[] = Array(12).fill(-1);
      charge({ set: (index, colour) => { leds[index] = colour; } }, value, max, 0xff0000);
      return leds;
    };
    const lit = (leds: number[]) => leds.filter(led => led === 0xff0000).length;

    // Every LED is set, lit or dark.
    assert.deepEqual(bar(45, 360), [0xff0000, 0xff0000, ...Array(10).fill(0)]);
    assert.deepEqual(bar(0, 360), Array(12).fill(0));

    // 360 in twelfths of 30, rounded: none for 0, half a twelfth lights one, all 12 at 360.
    assert.deepEqual([0, 14, 15, 30, 44, 45, 180, 344, 345, 360, 400].map(value => lit(bar(value, 360))),
      [0, 0, 1, 1, 1, 2, 6, 11, 12, 12, 12]);

    // A max below 12, down to 1, and one that is no multiple of 12: 0 none, max all, in between in proportion.
    assert.deepEqual([0, 1].map(value => lit(bar(value, 1))), [0, 12]);
    assert.deepEqual([0, 1, 2, 3, 4, 5].map(value => lit(bar(value, 5))), [0, 2, 5, 7, 10, 12]);
    assert.deepEqual([0, 1, 50, 89, 100].map(value => lit(bar(value, 100))), [0, 0, 6, 11, 12]);
  });
}
