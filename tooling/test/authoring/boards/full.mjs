// A game from the app with a board as its full root (devices/README.md#from-the-browser): chosen as the root, the devices linked by the setup
// and by hand, played, paused, corrected, through resets of the root and of a player, the schedule, and the results. What the page shows is compared with what
// every board says on its own console.
import { assert, buttons, claimed, consoles, cut, fields, hands, healthy, looks, Organizer, part, person, project, until } from "./parts.mjs";

/** The setup: one device by its MAC, one by its colour and marking, the box by its name, and those linked by hand. `team` tells which link it got. */
const setup = (byMac) => `import { createSetup } from "./authoring.js";
import * as rules from "./game.js";

const setup = createSetup(rules, { number: 1, name: "Woodcutters" });

const cutter = setup.materialize(rules.cutter);
cutter.linkByMac("${byMac}", { team: 1 });
cutter.linkByMarker({ colour: 1, marking: 17 }, { team: 2 });
cutter.linkByName("North", { team: 3 });
cutter.linkManually({ min: 0 }, { team: 4 });

export default setup;
`;

/** The page has no names for the values of a game that ▶ put on a real root, only numbers: the pile is the first that all share. */
const pileOnPage = "value 0";

await part("boards-full", "A game from the app, with a board as the root", async (j, bench) => {
  const boards = await claimed(j, bench, ["s3-root", "semaphore", "semaphore"], ["semaphore", "rg_box", "logic-v2.1", "logic-v2.0", "robodeck"]);
  const [root, byMac, byMarker, ...others] = boards, players = boards.slice(1);
  const box = others.find((board) => board.type === "rg_box"), byHand = others.filter((board) => board !== box);
  const teams = new Map([[byMac, 1], [byMarker, 2], ...byHand.map((board) => [board, 4]), ...(box ? [[box, 3]] : [])]);
  let page, real, made = 0, pile = 0;

  /**
   * The page and every console say the same: the pile, which the root keeps, and how many cuts everyone made. An RG box draws its
   * screen and prints nothing of it: there the cuts alone.
   */
  const same = async (text, pile, total) => {
    await until(async () => (await real.shown(pileOnPage)) === pile, `the page to show a pile of ${pile}`);
    const kept = await root.ask("share", /^TET SHARED 0 /);
    assert.equal(kept, `TET SHARED 0 ${pile}`, "the root's own pile");
    const said = [`${root.name}: ${kept}`];
    for (const board of players) {
      const state = await until(async () => { const now = await board.state(); return Number(now.total) === total && now; }, `${board.name} to say that all made ${total} cuts`);
      const drawn = () => board.lines.findLast((line) => line.startsWith("TET OUTPUT ") && line.includes("pile="));
      if (board.type !== "rg_box") await until(() => fields(drawn() ?? "").pile === String(pile), `${board.name} to show a pile of ${pile}: ${drawn()}`, 20_000);
      said.push(`${board.name}: ${JSON.stringify(state)}${board.type === "rg_box" ? "" : ", it shows " + drawn().split(" ").slice(3).join(" ")}`);
    }
    text(`The page shows a pile of ${pile}; each console`, said.join("\n"));
  };
  const joins = (board) => until(async () => { const { started, problem } = await board.status(); return started === "1" && !problem; }, `${board.name} to join`, 120_000);
  /** A cut on `board`, taken by its game, once it has rested. */
  const cuts = async (board) => { await until(() => board.press(cut[board.type]), `${board.name} to cut`, 20_000); ++made; };

  await j.step("The game is written and built", {
    goal: "My game, with a setup that knows two of my devices: one by its MAC, one by its painted colour and number.",
    expect: "The build says it is fine, and the game plays its scenario on simulated devices.",
  }, async ({ text }) => {
    await byMarker.command("marker 1 17");
    if (box) await box.command("identifier North");
    const built = await project(j, setup(byMac.mac));
    text("tet build", built.stdout + built.stderr);
    const tested = j.tet("test", "my-game");
    text("tet test", tested.stdout + tested.stderr);
    assert.equal(tested.status, 0, tested.stdout + tested.stderr);
  });

  await j.step("The board at the USB becomes the root", {
    goal: "Play on the real devices, with the board at my USB as the root.",
    expect: "Prepare shows the board and what it is; after one question it is the root.",
  }, async ({ shot, text }) => {
    j.studio = await j.serve("studio", "my-game", "--port", root.pty);
    text("tet studio", j.studio.output());
    page = await j.page();
    page.setDefaultTimeout(60_000);
    await page.goto(j.studio.url);
    await page.getByRole("button", { name: "Target" }).click();
    await page.locator("#target-menu").getByText("Real devices").click();
    real = new Organizer(page, page.frameLocator("#real-devices"));
    await page.getByRole("radiogroup", { name: "Mode" }).getByRole("radio", { name: "Prepare" }).click();
    await real.frame.locator("body[data-ready]").waitFor();
    // Now and then the page opens without its panel, as the app tells it to show Prepare while it loads (`setMode` in studio/src/app.ts): opened by hand then.
    await real.panel();
    await real.frame.locator("#root-device strong", { hasText: root.mac }).waitFor();
    await shot(page, "Prepare, with the board at the USB");
    await real.frame.locator("#root-use").getByRole("radio", { name: "Use as root", exact: true }).click();
    const asked = real.ask("root");
    await asked.waitFor();
    await shot(page, "What it asks");
    await asked.getByRole("button", { name: "Make it the root" }).click();
    await real.frame.locator("#root-use [aria-checked=true]").filter({ hasText: "Use as root" }).waitFor();
    assert.equal((await root.status()).root, "1", "its console says that it is the root");
    await shot(page, "It is the root");
    text("The root's console", consoles([root]));
  });

  await j.step("The game plays on the boards", {
    goal: "Start my game on the real devices.",
    expect: "One press builds it, puts it on the root and starts it; the devices that the setup knows join by themselves.",
  }, async ({ shot, text }) => {
    await page.locator("#play").click();
    await real.running();
    for (const board of players.filter((board) => !byHand.includes(board)))
      await joins(board);
    await shot(page, "The game runs, and these devices joined by themselves");
    text("Each console", consoles(boards));
  });

  if (byHand.length)
    await j.step("The devices that nobody told what they are", {
      goal: "Give the other devices their class.",
      expect: "They wait in the list; a class is chosen for each, and they join.",
    }, async ({ shot, text }) => {
      for (const board of byHand) {
        const choice = real.frame.locator(`[data-at="class ${board.mac}"]`);
        await choice.waitFor();
        await shot(page, `${board.name} waits for a class`);
        // The page offers no class to a type with a dot in its name, so none to a Logic (`plain_word` in admin/src/root.cpp): linked on the root's console.
        if (board.type.includes(".")) await root.command(`link cutter ${board.mac}`);
        else await choice.selectOption({ label: "cutter" });
        await joins(board);
      }
      await shot(page, "Everyone plays");
      text("Each console", consoles(byHand));
    });

  await j.step("Everyone cuts wood", {
    goal: "Play: each device makes one cut.",
    expect: "The pile on the page counts every cut and each device knows the same pile. A cut gives as much wood as the number of the team: 1 for the device linked by its MAC, 2 by colour and marking, 3 by name, 4 by hand.",
  }, async ({ shot, text }) => {
    await real.panel();
    for (const board of players) await cuts(board);
    pile = made;
    await same(text, pile, made);
    for (const board of players) {
      const state = await board.state();
      assert.equal(Number(state.wood), teams.get(board), `${board.name} got the link of its team: ${JSON.stringify(state)}`);
    }
    await shot(page, "The pile after one cut each");
    await real.box(byMac.mac);
    await shot(page, "The box of the first device");
  });

  await j.step("A storm, ended by the organizer", {
    goal: "Send the storm from the root, see that nobody cuts in it, and end it before its time.",
    expect: "The page lists the storm with the time left; every device stops, and cuts again once it is ended.",
  }, async ({ shot, text }) => {
    assert.ok(await root.press("tap"), "the root sends a storm");
    for (const board of players) await until(async () => Number((await board.state()).storms) === 1, `${board.name} to hear the storm`);
    // The page has no name for the event, only its number.
    const row = real.frame.locator("#schedule-list .row").filter({ has: real.frame.getByRole("button", { name: "End it now" }) });
    await row.waitFor();
    await shot(page, "The storm is on");
    for (const board of players) assert.ok(!(await board.press(cut[board.type])), `${board.name} cut in the storm`);
    await row.getByRole("button", { name: "End it now" }).click();
    text("What the page asks", await real.agree("", "End it"));
    for (const board of players) await until(async () => Number((await board.state()).calms) === 1, `${board.name} to see the storm end`, 15_000);
    await cuts(byMac);
    await same(text, ++pile, made);
  });

  await j.step("A pause", {
    goal: "Stop everyone for a moment.",
    expect: "The page says paused, each device refuses a cut, and play goes on where it was.",
  }, async ({ shot, text }) => {
    await real.tool("play").click();
    text("What it asks", await real.agree("ause", "Pause"));
    await real.paused();
    for (const board of players) await until(async () => (await board.status()).running === "0", `${board.name} to pause`);
    assert.ok(!(await byMac.press(cut[byMac.type])), "a cut in the pause");
    await shot(page, "Paused");
    await real.tool("play").click();
    text("What it asks to go on", await real.agree("esume", "Resume"));
    await real.running();
    for (const board of players) await until(async () => (await board.status()).running === "1", `${board.name} to go on`);
  });

  await j.step("The organizer corrects the game", {
    goal: "Make each cut worth 5, and put the pile right.",
    expect: "Both are fields on the right; the devices play by them at once, and the page offers to undo.",
  }, async ({ shot, text }) => {
    await real.panel();
    await real.set("each", 5);
    // Nothing a device prints tells the new value: it cuts until one counts 5, the cuts before it being worth 1 still.
    for (let before = pile; ; before = pile) {
      await cuts(byMarker);
      pile = await until(async () => { const now = Number((await root.ask("share", /^TET SHARED 0 /)).split(" ").at(-1)); return now > before && now; }, "the root to count it");
      if (pile === before + 5) break;
      assert.equal(pile, before + 1);
    }
    await same(text, pile, made);
    await real.set(pileOnPage, 100);
    await shot(page, "The pile corrected, with Undo");
    await same(text, (pile = 100), made);
  });

  await j.step("The root loses its power", {
    goal: "The root restarts in the middle of the game.",
    expect: "The page says that the game is paused; after a press of Start it goes on with the same pile.",
  }, async ({ shot, text }) => {
    const before = await root.status();
    await root.reset();
    await real.paused();
    await shot(page, "The root is back, and the game is paused");
    const now = await until(async () => { const status = await root.status(); return status.root === "1" && status.session === before.session && status; }, "the root to have its game again", 60_000);
    text("The root before and after", `${JSON.stringify(before)}\n\n${JSON.stringify(now)}`);
    await real.tool("play").click();
    text("What it asks to go on", await real.agree("esume", "Resume"));
    await real.running();
    for (const board of players) await until(async () => (await board.status()).running === "1", `${board.name} to go on`);
    await cuts(byMac);
    await same(text, (pile += 5), made);
  });

  await j.step("A player loses its power", {
    goal: "A device is switched off and on in the middle of the game.",
    expect: "It goes on where it was.",
  }, async ({ shot, text }) => {
    const before = await byMarker.state();
    await byMarker.reset();
    await until(async () => (await byMarker.status()).running === "1", `${byMarker.name} to go on`);
    const after = await until(async () => { const now = await byMarker.state(); return Number(now.total) === made && now; }, "its state");
    assert.equal(after.cuts, before.cuts);
    text("Its state before and after", `${JSON.stringify(before)}\n${JSON.stringify(after)}`);
    await cuts(byMarker);
    await same(text, (pile += 5), made);
    await shot(page, "It plays on");
  });

  await j.step("The next step of the schedule, now", {
    goal: "Ring the bell that the game has planned for an hour from now, and skip the pause after it.",
    expect: "The schedule says what is done and what comes; the bell rings on every device.",
  }, async ({ shot, text }) => {
    await real.panel();
    const rung = async (board) => Number((await board.state()).rings);
    for (const board of players) await until(async () => (await rung(board)) === 1, `${board.name} to hear the bell at 30 s`, 60_000);
    await shot(page, "The schedule: the first bell rang, the next waits");
    await real.frame.locator("#schedule-next").click();
    text("What it asks", await real.agree("", "Now"));
    for (const board of players) await until(async () => (await rung(board)) === 4, `${board.name} to hear the second bell`);
    const last = real.frame.locator("#schedule-list .step").last();
    await last.getByRole("button", { name: "Skip this step" }).click();
    await real.agree("kip", "Skip");
    await real.frame.locator("#schedule-list .step.skipped").waitFor();
    await shot(page, "The second bell rang, the pause is skipped");
  });

  if (hands)
    await j.step("By hand", {
      goal: "Press every button of every device, and look at what each shows.",
      expect: "Each press does what the game says; each device shows its cuts, all blue in a storm.",
    }, async ({ text }) => {
      const said = [];
      for (const board of players) {
        for (const [button, event, does] of buttons[board.type]) {
          const before = await board.state();
          const simulate = () => until(() => board.press(event), button, 20_000);
          said.push(await person(`${board.name} (${board.bench.text}): press ${button} once.`, async () => {
            const now = await board.state();
            return does === "cut" ? Number(now.cuts) > Number(before.cuts) : Number(now.knocks) > Number(before.knocks) && Number(now.button) === does;
          }, simulate));
        }
        said.push(`LOOK at ${board.name}: ${looks[board.type]}`);
        console.log(">>> " + said.at(-1));
      }
      if (box) said.push(await person(`${box.name}: hold a card to its reader for two seconds.`, async () => Number((await box.state()).cards) === 1, async () => {}, hands === "simulated" ? 1 : 60_000));
      // However often each was pressed.
      const now = await until(async () => {
        const states = await Promise.all(players.map((board) => board.state())), sum = states.reduce((all, state) => all + Number(state.cuts), 0);
        return states.every((state) => Number(state.total) === sum) && sum;
      }, "everyone to know of every cut");
      pile += (now - made) * 5;
      made = now;
      await same(text, pile, made);
      text("What a person was asked", said.join("\n"));
    });

  await j.step("The end, and the results", {
    goal: "End the game and read what everyone did.",
    expect: "Paused, the box of each device shows its counts, the same as on the device.",
  }, async ({ shot, text }) => {
    await real.tool("play").click();
    await real.agree("ause", "Pause");
    await real.paused();
    await page.emulateMedia({ colorScheme: "dark" });
    for (const board of players.slice(1)) await real.box(board.mac);
    // Its values have numbers for names there: each that a console tells is among those of one box.
    const read = async () => {
      const shown = await real.states();
      return (await Promise.all(players.map(async (board) => {
        const { total, ...own } = await board.state(), state = Object.values(own).map(Number); // the box has its part of the total only
        return shown.some((box) => {
          const left = Object.values(box).map(Number);
          return state.every((value) => left.includes(value) && left.splice(left.indexOf(value), 1));
        });
      }))).every(Boolean);
    };
    await until(read, "the page's boxes to say what the consoles do");
    await same(text, pile, made);
    await shot(page, "The results");
    text("The boxes", (await real.states()).map((state) => JSON.stringify(state)).join("\n"));
    const phone = await j.page({ viewport: { width: 390, height: 844 } });
    await phone.goto(new URL("/admin/", j.studio.url).href);
    await phone.locator("body[data-ready]").waitFor();
    await phone.locator("#bar.paused").waitFor();
    await shot(phone, "The same on a phone");
  });

  await healthy(j, bench);
});
