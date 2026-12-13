import assert from "node:assert/strict";
import { test } from "node:test";
import { screenHelpers } from "./screen-copies.js";

// devices/logic/screen.js, the drawing helper of Logic device adapters (docs/screens.md): each render draws on a new
// canvas, which keeps nothing from another, and show() lists the LEDs in wiring order, the 10×10 row by row from the top
// left.
const helpers = await screenHelpers("logic", ["chords/logic-screen.ts", "flag-race/logic-screen.ts"]);

type Canvas = {
  set(x: number, y: number, c: object): void;
  status(i: number, c: object): void;
  play(sound: unknown, id: unknown): void;
  show(): string;
};

// The original and the copies in game folders (screen-copies.ts).
for (const [name, helper] of helpers) {
  test(`The Logic screen helper maps x, y to the 10×10's wiring, and a new canvas is dark (${name})`, async () => {
    const { canvas } = await import(helper) as { canvas(): Canvas };
    const read = (c: Canvas) => JSON.parse(c.show()) as { status: string; display: string };

    assert.deepEqual(read(canvas()), { status: "0".repeat(30), display: "0".repeat(600) });

    const c = canvas();
    c.set(2, 4, { r: 18, g: 171, b: 12 });
    c.set(9, 0, { r: 300, g: -5, b: 1.9 });
    c.set(10, 0, { r: 255, g: 255, b: 255 });
    c.status(4, { r: 0, g: 0, b: 255 });
    c.status(5, { r: 255, g: 0, b: 0 });
    const drawn = read(c);
    assert.equal(drawn.display.length, 600);
    assert.equal(drawn.display.slice(6 * 42, 6 * 43), "12ab0c");
    assert.equal(drawn.display.slice(6 * 9, 6 * 10), "ff0001");
    assert.equal(drawn.display.replace("12ab0c", "").replace("ff0001", ""), "0".repeat(588));
    assert.equal(drawn.status, "0".repeat(24) + "0000ff");
    assert.equal(c.show(), '{"status":"' + drawn.status + '","display":"' + drawn.display + '"}');

    // A canvas keeps what it drew; the next render's canvas has none of it.
    assert.deepEqual(read(c), drawn);
    assert.deepEqual(read(canvas()), { status: "0".repeat(30), display: "0".repeat(600) });
  });

  test(`The Logic canvas adds a cue or tones to show(), only its own (${name})`, async () => {
    const { canvas } = await import(helper) as { canvas(): Canvas };
    const sound = (c: Canvas) => (JSON.parse(c.show()) as { sound?: unknown }).sound;
    const c = canvas();

    assert.equal(sound(c), undefined);
    c.play("points", "won");
    assert.deepEqual(sound(c), { cue: "points", id: "won" });
    assert.match(c.show(), /"sound":\{"cue":"points","id":"won"\}\}$/);
    assert.equal(sound(canvas()), undefined, "a new canvas is silent");

    // Tones are clamped to what the firmware takes: whole Hz 0 or 50 to 10000, ms 0 to 5000, at most 16.
    c.play([[440, 100], [-3, 50], [20, 10.7], [20000, 9000]], 7);
    assert.deepEqual(sound(c), { tones: [[440, 100], [0, 50], [50, 10], [10000, 5000]], id: "7" });
    c.play(Array.from({ length: 20 }, () => [1000, 10]), "many");
    assert.equal((sound(c) as { tones: unknown[] }).tones.length, 16);

    // The id keeps what the firmware reads: no quotes, backslashes or control characters, 64 bytes.
    c.play("beep", "a\"b\\c\nd" + "x".repeat(100));
    assert.deepEqual(sound(c), { cue: "beep", id: "abcd" + "x".repeat(60) });

    // An unknown cue or an empty id is no sound, in place of the earlier one.
    c.play("oops", "1");
    assert.equal(sound(c), undefined);
    c.play("drop", "2");
    c.play("beep", "");
    assert.equal(sound(c), undefined);
  });
}
