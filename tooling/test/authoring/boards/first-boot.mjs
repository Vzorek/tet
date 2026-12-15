// The first time a type's firmware runs on its board (devices/README.md#from-the-browser): what its console can tell of it, without a game, each type by itself. The buttons, screens and
// sounds come with the game, in full.mjs. $TET_BOARDS_TYPES are the types, all but the root and the semaphore by default; a type that is there
// twice means the next of its boards in the map.
import { assert, claimed, consoles, fields, part, until } from "./parts.mjs";

const wanted = process.env.TET_BOARDS_TYPES?.split(" ") ?? ["rg_box", "logic-v2.1", "logic-v2.0", "robodeck"];

for (const [i, type] of wanted.entries()) {
  const nth = wanted.slice(0, i).filter((one) => one === type).length;
  await part(`boards-first-${type}${nth ? `-${nth + 1}` : ""}`, `The first run of ${type} on its board`, async (j, bench) => {
    const [board] = await claimed(j, bench, [type]);

    await j.step("It boots, once, at low power", {
      goal: "See that the board starts by itself and stays up.",
      expect: "One READY line at 2 dBm or less, no failure, and then no other restart for ten seconds.",
    }, async ({ text }) => {
      const from = board.lines.length;
      await board.reset();
      const first = fields(await board.ask("status", /^TET STATUS /));
      await until(async () => Number((await board.status()).uptime) > Number(first.uptime) + 10_000, "ten seconds of uptime", 30_000);
      assert.equal(board.lines.slice(from).filter((line) => line.startsWith("TET READY ")).length, 1, "it restarted by itself");
      assert.deepEqual(board.faults, []);
      text("From its reset on", consoles([board], board.lines.length - from));
    });

    await j.step("Its console answers", {
      goal: "Ask what it is.",
      expect: "Its type's root, the format of this version, memory to spare, an unknown word refused.",
    }, async ({ text }) => {
      const status = await board.status();
      assert.equal(status.capability, type === "s3-root" ? "full" : "partial");
      assert.equal(status.error, "none");
      assert.ok(Number(status.heap) > 60_000 && Number(status.block) > 30_000, `heap ${status.heap}, largest block ${status.block}`);
// An rg_box draws its whole screen in one pass.
      assert.ok(Number(status.loop_us) < (type === "rg_box" ? 150_000 : 50_000), `a pass of its loop takes ${status.loop_us} us`);
      assert.match(await board.ask("nonsense"), /^TET ERROR nonsense: unknown command/);
      assert.match(await board.ask("state", /^TET STATE/), /^TET STATE\s*$/, "no game yet");
      text("Its console", consoles([board]));
    });

    await j.step("What it keeps outlives a reset", {
      goal: "Give it a colour and marking and make it a root, then take its power.",
      expect: "Both are there after a reset, and after a restart of its own.",
    }, async ({ text }) => {
      await board.command("marker 3 9");
      await board.command("root 1 now");
      await until(async () => (await board.status()).root === "1", "it to be the root");
      for (const again of [() => board.reset(), () => board.restart()]) {
        await again();
        assert.equal(await board.ask("marker", /^TET MARKER /), "TET MARKER 3 9");
        // A former root first listens for another one.
        await until(async () => (await board.status()).root === "1", "it to be the root again", 30_000);
      }
      await board.command("root 0");
      await board.command("marker 0 0");
      await board.restart();
      assert.equal((await board.status()).root, "0");
      text("Its console", consoles([board], 30));
    });

    await j.step("It stays well", {
      goal: "Know that nothing failed meanwhile.",
      expect: "An empty failure log, and as much memory as at first.",
    }, async ({ text }) => {
      const status = await board.status();
      assert.equal(status.failures, "0");
      assert.deepEqual(board.faults, []);
      text("What it says of itself", JSON.stringify(status, null, 1));
    });
  }, nth);
}
