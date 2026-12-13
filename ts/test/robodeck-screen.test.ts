import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { test } from "node:test";

import { deviceEvents } from "../analysis/device-types.js";
import { screenHelpers } from "./screen-copies.js";

// devices/robodeck/screen.js, the drawing helper of robodeck device adapters (docs/screens.md): each render draws on a
// new canvas, which keeps nothing from another, and show() writes a palette of at most 16 colours and the pixels, row by
// row from the top left, as runs of one letter.
const helpers = await screenHelpers("robodeck", ["flag-race/robodeck-screen.ts"]);

type Canvas = {
  set(x: number, y: number, c: object): void;
  rect(x: number, y: number, w: number, h: number, c: object): void;
  show(): string;
};

/** Each pixel's palette letter, from show()'s runs. */
const expand = (pixels: string) => pixels.replace(/(\d*)([a-p])/g, (_, count: string, mark: string) =>
  mark.repeat(count ? Number(count) : 1));

// The original and the copy in the flag-race folder (screen-copies.ts).
for (const [name, helper] of helpers) {
  test(`robodeck's canvas keeps a palette and writes the pixels as runs, row by row (${name})`, async () => {
    const { canvas } = await import(helper) as { canvas(): Canvas };
    const read = (c: Canvas) => JSON.parse(c.show()) as { palette: string; pixels: string };

    assert.equal(canvas().show(), '{"palette":"000000","pixels":"4096a"}');

    const c = canvas();
    c.set(2, 4, { r: 18, g: 171, b: 12 });
    c.set(63, 0, { r: 300, g: -5, b: 1.9 });
    c.set(64, 0, { r: 255, g: 255, b: 255 });
    c.set(0, -1, { r: 255, g: 255, b: 255 });
    c.rect(-2, 62, 4, 9, { r: 0, g: 0, b: 255 });
    const drawn = read(c);
    assert.equal(drawn.palette, "00000012ab0cff00010000ff");
    const pixels = expand(drawn.pixels);
    assert.equal(pixels.length, 4096);
    assert.equal(pixels[4 * 64 + 2], "b");
    assert.equal(pixels[63], "c");
    assert.equal(pixels.slice(62 * 64, 62 * 64 + 3), "dda");
    assert.equal(pixels.slice(63 * 64, 63 * 64 + 3), "dda");
    assert.equal(pixels.replace(/[bcd]/g, "").length, 4096 - 6);
    assert.equal(drawn.pixels, "63ac194ab3709a2d62a2d62a");

    // A canvas keeps what it drew; the next render's canvas has none of it, and an empty palette.
    assert.deepEqual(read(c), drawn);
    assert.deepEqual(read(canvas()), { palette: "000000", pixels: "4096a" });

    // At most 16 colours: past them, the nearest is drawn.
    const full = canvas();
    for (let i = 1; i < 16; i++) full.set(i, 0, { r: 16 * i, g: 0, b: 0 });
    full.set(20, 0, { r: 17, g: 1, b: 0 });
    assert.equal(read(full).palette.length, 16 * 6);
    assert.equal(expand(read(full).pixels)[20], "b");
  });

  test(`robodeck's canvas draws overlapping rectangles as a pixel by pixel picture would (${name})`, async () => {
    const { canvas } = await import(helper) as { canvas(): Canvas };
    const colours = [0, 1, 2, 3].map(i => ({ r: 60 * i, g: 255 - 60 * i, b: 7 }));
    const picture = new Array<number>(4096).fill(-1);
    let seed = 11;
    const next = (n: number) => (seed = (seed * 1103515245 + 12345) % 2147483648) % n;
    const c = canvas();

    for (let i = 0; i < 300; i++) {
      const [x, y, w, h, colour] = [next(80) - 8, next(80) - 8, next(30), next(30), next(4)];
      if (i % 3 === 0) c.set(x, y, colours[colour]); else c.rect(x, y, w, h, colours[colour]);
      for (let row = Math.max(0, y); row < Math.min(64, y + (i % 3 === 0 ? 1 : h)); row++)
        for (let column = Math.max(0, x); column < Math.min(64, x + (i % 3 === 0 ? 1 : w)); column++) picture[row * 64 + column] = colour;
    }

    const drawn = JSON.parse(c.show()) as { palette: string; pixels: string };
    const places = colours.map(({ r, g, b }) => drawn.palette.match(/.{6}/g)!.indexOf(
      [r, g, b].map(value => value.toString(16).padStart(2, "0")).join("")));
    const expected = picture.map(colour => "abcdefghijklmnop"[colour < 0 ? 0 : places[colour]]).join("");
    assert.equal(expand(drawn.pixels), expected);
    assert.ok(!/([a-p])\1/.test(drawn.pixels.replace(/\d+/g, "")), "neighbouring runs have other colours");
  });
}

// test/fixtures/robodeck-events.txt, which test/robodeck_inputs_tests.cpp compares with devices/robodeck/inputs.hpp. A
// line is an event's name, then each of its parameters as `<name>:<type>`.
const fixture = new URL("../../../test/fixtures/robodeck-events.txt", import.meta.url);

test("robodeck's events are the firmware's: boot, each D-pad button's gestures and the D-pad's chord with its buttons", async () => {
  const expected = (await readFile(fixture, "utf8")).trimEnd().split("\n");
  const events = deviceEvents("robodeck")!;
  const lines = Object.entries(events).map(([name, parameters]) =>
    [name, ...Object.entries(parameters).map(([parameter, type]) => `${parameter}:${type}`)].join(" "));
  assert.deepEqual(lines, expected);
  assert.equal(lines.length, 26);
  assert.deepEqual(events.boot, {});
  assert.deepEqual(events.up_pressed, {});
  assert.deepEqual(events.right_hold_ended, {});
  assert.deepEqual(events.chord, { buttons: "u8" });
  assert.ok(!("up" in events), "a D-pad button's name is its reading, not an event");
  assert.ok(!("enter_clicked" in events), "the D-pad has no enter");
});
