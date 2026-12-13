import assert from "node:assert/strict";
import { test } from "node:test";
import { screenHelpers } from "./screen-copies.js";

// devices/logic/screen.js, the drawing helper of Logic device adapters (docs/screens.md): what it draws stays, and
// show() lists the LEDs in wiring order, the 10×10 row by row from the top left.
const helpers = await screenHelpers("logic", ["chords/logic-screen.ts", "flag-race/logic-screen.ts"]);

// The original and the copies in game folders (screen-copies.ts).
for (const [name, helper] of helpers) {
  test(`The Logic screen helper maps x, y to the 10×10's wiring and keeps what it drew (${name})`, async () => {
    const { display, status, show } = await import(helper) as {
      display: { set(x: number, y: number, c: object): void; clear(): void };
      status: { set(i: number, c: object): void; clear(): void };
      show(): string;
    };
    const read = () => JSON.parse(show()) as { status: string; display: string };

    assert.deepEqual(read(), { status: "0".repeat(30), display: "0".repeat(600) });

    display.set(2, 4, { r: 18, g: 171, b: 12 });
    display.set(9, 0, { r: 300, g: -5, b: 1.9 });
    display.set(10, 0, { r: 255, g: 255, b: 255 });
    status.set(4, { r: 0, g: 0, b: 255 });
    status.set(5, { r: 255, g: 0, b: 0 });
    const drawn = read();
    assert.equal(drawn.display.length, 600);
    assert.equal(drawn.display.slice(6 * 42, 6 * 43), "12ab0c");
    assert.equal(drawn.display.slice(6 * 9, 6 * 10), "ff0001");
    assert.equal(drawn.display.replace("12ab0c", "").replace("ff0001", ""), "0".repeat(588));
    assert.equal(drawn.status, "0".repeat(24) + "0000ff");

    // Stays across renders until cleared.
    assert.deepEqual(read(), drawn);
    display.clear();
    status.clear();
    assert.deepEqual(read(), { status: "0".repeat(30), display: "0".repeat(600) });
  });

  test(`The Logic buzzer adds a cue or tones to show(), which stay until changed (${name})`, async () => {
    const { buzzer, show } = await import(helper) as {
      buzzer: { play(sound: unknown, id: unknown): void; clear(): void };
      show(): string;
    };
    const sound = () => (JSON.parse(show()) as { sound?: unknown }).sound;

    assert.equal(sound(), undefined);
    buzzer.play("points", "won");
    assert.deepEqual(sound(), { cue: "points", id: "won" });
    assert.deepEqual(sound(), { cue: "points", id: "won" });

    // Tones are clamped to what the firmware takes: whole Hz 0 or 50 to 10000, ms 0 to 5000, at most 16.
    buzzer.play([[440, 100], [-3, 50], [20, 10.7], [20000, 9000]], 7);
    assert.deepEqual(sound(), { tones: [[440, 100], [0, 50], [50, 10], [10000, 5000]], id: "7" });
    buzzer.play(Array.from({ length: 20 }, () => [1000, 10]), "many");
    assert.equal((sound() as { tones: unknown[] }).tones.length, 16);

    // The id keeps what the firmware reads: no quotes, backslashes or control characters, 64 bytes.
    buzzer.play("beep", "a\"b\\c\nd" + "x".repeat(100));
    assert.deepEqual(sound(), { cue: "beep", id: "abcd" + "x".repeat(60) });

    // An unknown cue or an empty id is no sound; clear takes the sound away.
    buzzer.play("oops", "1");
    assert.equal(sound(), undefined);
    buzzer.play("beep", "");
    assert.equal(sound(), undefined);
    buzzer.play("drop", "2");
    buzzer.clear();
    assert.equal(sound(), undefined);
  });
}
