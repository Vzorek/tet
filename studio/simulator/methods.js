// What a simulated game answers, by name: in the simulator's worker (worker.js) and in an agent session's engine in Node
// (tooling/src/session-engine.mjs). See docs/app.md and docs/tet.md#agents-in-the-app.

/** The methods on the game that `current()` gives, each answering as the simulator's page asks it (simulator.js). */
export function simulatedMethods(current) {
  return {
    /// Lets time pass, unless it stands.
    play(seconds) {
      const game = current();

      if (!game.frozen)
        game.play(seconds);

      return game.view();
    },
    /// What the next game of the project takes up again (docs/app.md).
    keep: () => current().keep(),
    /// A second, while time stands.
    step() {
      current().play(1);
      return current().view();
    },
    execute: command => current().execute(command),
    ask: form => current().ask(form),
    takeOver(i, taken) { current().takeOver(i, taken); return current().view(); },
    move(i, x, y) {
      const game = current(), { width = 80, height = 60 } = game.scenario.field ?? {};
      game.move(i, x * width, y * height);
      return game.view();
    },
    hold(i, button, on) { current().hold(i, button, on); },
    press(i, button) { return current().press(i, button); },
    /// Player `i`, taken over, holds card `card` to `station`, by default the one they touch, for `input`, or takes it away again.
    present(i, card, station, input) {
      const game = current(), presented = game.present(i, game.frame.cards[card].name, station, input);
      return { ...game.view(), presented };
    },
    withdraw(card) { current().withdraw(card); return current().view(); },
    power(i, on) { current().power(i, on); return current().view(); },
    log: (since, limit, trace) => current().log(since, limit, trace),
  };
}
