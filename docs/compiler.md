# Compiler

How a game is checked and built: from `game.ts` to the package that devices play. What its messages mean is in [Errors and limits](errors.md).

Studio and [`tet`](tet.md) run it for you. From this repository:

```sh
npm ci --prefix ts
npm run compile --prefix ts
node ts/dist/analysis/game-build-cli.js --project ts/games/ghostbuster/tsconfig.json --out-dir out
```

`out/package.bin` is the game, `out/names.txt` the names of its values, and `out/setup-<number>.json` each of its setups, when its `tsconfig.json` includes them.

## Steps

It is in `ts/analysis/`; `compileGame` in `game-compiler.ts` does all after the types, in Node and in the browser.

1. **Types.** TypeScript checks the project against `ts/games/authoring.d.ts`, which is the whole game language.
2. **Run.** The program is run once (`definition.ts`), with a library that notes each call, such as `player.on(...)`, instead of doing it (`authoring.ts`). So a game may use loops and functions to declare its rules. Before it runs, `refuseRuntimeConditions` refuses each `if`, `&&`, `!`, comparison and the like on a value typed as a field, test or action: the run would take one way, whatever the game's state. A condition on a value the types do not show (`any`, `unknown`, `object`, a type parameter) is wrapped (`closures.ts`), and the run refuses it if it holds a noted value; so does a noted value's conversion to a number or string, and `Boolean` called with one. It sees nothing of the computer it runs on, and must finish: see [running the definition](#running-the-definition).
3. **Read.** `device-class.ts` reads the notes and makes a `GameModel` (`game-model.ts`) of each class: its fields, and its events with their conditions and actions. Most refusals come from here. It also decides whether the game needs a full root. Each refusal is a thrown `InvalidDefinition`; `Refusals` (`game-model.ts`) catches it around each class, field, rule and transaction part, keeps it, and goes on with the next. The reading stops after the classes or the fields if one was refused, as the rules build on them. Past a refused rule or transaction part it goes on, so that [all errors of a step](errors.md) are reported: timers nothing starts, features the game's root cannot have, invariants. Only what is judged of all the rules together, such as the size of records and arms that never run, waits until none is refused, and a timer counts as started also by a refused rule.
4. **Prove.** The solver Z3 tries to prove things of each event (`scoped-verification.ts`): that a test is always true, that an event is sent at most once.
5. **Measure.** Limits of devices (`device-limits.ts`), of one radio message (`partial-frames.ts`), of the timeline (`timeline-budget.ts`), of the journal for ticks under a second apart (`tick-cost.ts`), of a card (`card-layout.ts`); what can never happen, such as an event no device adapter fires, and fields nothing reads (`reachability.ts`); and each class is loaded into a device's JavaScript engine and rendered once there: in Studio, by `tet`, and by the command above when Studio's simulator is built (or named in `TET_ENGINE`). Without the engine, a warning says that whether the classes fit was not checked.
6. **Write.** Rules become JavaScript for mQuickJS (`runtime-game.ts`), screens are bundled (`adapter-core.ts`), and all goes into a [package](storage.md#game) (`runtime-package.ts`), which starts with the [format version](storage.md#format-version) of this Tet (`format.ts`). The build says what takes its bytes: see [package size](#package-size).
7. **Setups.** Each `createSetup` of the project's [setup files](setups.md), which run with the game in step 2, is checked with its `setParams` and link calls against the package's setup values and classes, and becomes `setup-<number>.json` (`setup-file.ts`).
8. **Invariants.** The game's [invariants](rules.md#invariants) against each rule, each transaction and each setup's start (`invariant-checks.ts`), with Z3 where a rule computes.

NOTE: building a game runs its code on your computer.

## Running the definition

The definition runs in the build's own JavaScript, Node's or Studio's worker (`runDefinition` in `definition.ts`), against parameters that shadow what differs between computers and runs (`deterministicGlobals`), so that a game builds to the same bytes everywhere:

- `Math` has no `random`; `Date` has no current time (`Date.now()`, `new Date()`, `Date()`), reads a date from its parts or a number in UTC whatever the computer's time zone, and refuses a date from a string or `Date.parse`, which read the time zone.
- `process`, `require`, `Buffer`, `navigator`, `location`, `self`, `window`, `global`, `performance`, `crypto`, `Intl` and `fetch` throw on use, and `globalThis` has only the language's own globals.
- A number's, an array's and a string's methods that read the computer's language (`toLocaleString`, `localeCompare`, `toLocaleUpperCase`, `toLocaleLowerCase`) throw while it runs (`localeFree`).

Each is a `GAME1003` at the code that used it. Code made of a string (`Function`, `eval`) still reaches the real globals: the shadows keep honest code reproducible, they are no sandbox.

It must finish: every loop of the project's code counts its passes (`rewriteClosures` in `closures.ts` adds the count), and past 10,000,000 together (`maxLoopPasses`) the build stops it with a `GAME1003` at the loop that went on, and the calls that led to it. Passes are counted rather than time measured so that whether a definition builds does not depend on the computer's speed; a definition that catches the error is stopped all the same. A recursion without end is JavaScript's own stack overflow, reported where it is thrown.

## Messages

Each message points at the game's code. An error inside a helper of the definition, a function that a rule's declaration calls, points at the helper's line, and below it at each call that led there, innermost first, as `Called from here.` (the diagnostic's related information): `game-build-cli.js` prints them indented (`formatDiagnostic` in `project.ts`), `tet` gives them as `related`, and Studio lists each below its error, a click opening it (`renderBuildDiagnostics` in `studio/src/diagnostics.ts`).

## Package size

A device caches a package of at most 64 KiB (`maxPackageSize`). After each build, `game-build-cli.js` prints the package's size against it, then what takes it, largest first: each class's logic, each device adapter by class and device type, the invariants, and the rest, its tables and names (`formatSizes` in `package-size.ts`). `tet` gives the same as `sizes` in its JSON, and Studio shows it under the build's result. Past 64 KiB, the build's `GAME1005` points at `definePackage` and lists the same parts, so that the author sees what to cut.

## Timers that run out refused

The device tries an event that is due until it applies, which clears the timer's hidden `<timer>__due`. So that a rule refused when its timer runs out does not run later ([timers](rules.md#timers)), the build adds events that only clear that field (`spendRefused` in `device-class.ts`, `Operation.spends`), named `<timer>: refused`:

- one after the last arm, where every arm has a condition: the runtime tries the arms in order, so it applies only when none holds;
- one before each arm whose action may not fit, with that arm's condition and a test that the action does not fit (`misfit` in `spent-timers.ts`).

They are journaled as any event, so a replay, a snapshot or a late entry gives the same state. The first tests only that the timer is due, not that the arms fail: a test of a value of the game has no answer in a replay. Where a response of the class may hold back writes that the arms test, it also tests that the held parts leave those values as they are (`undecided`), and waits otherwise. Of an arm that tests a list such a response changes and also something that is not the class's own state, it does not see that.

Each takes one of the 64 handlers a device has for a class's events, requests, reactions and transactions (`deviceLimits.events`), not one of the [32 events](errors.md#limits) an author writes. A timer whose rule cannot be refused has none, nor has a guest, whose timers never fire. The build says nothing of their conditions.

## What the build tells of rules

Beside its errors, the build says what it found out about the game's conditions, each at the rule or arm it is about ([errors](errors.md)):

- **A condition that always holds** (`GAME1033`), for every value in the declared ranges of what it reads, such as `served.atLeast(0)`. Z3 proves it per rule, event arm, request rule and reaction arm (`predicateAlwaysTrue` in `verifySingleWriter`, `scoped-verification.ts`); `applyScopedVerification` reports it for every rule that has a condition. One that holds for any 32-bit number at all is also left out of the package, as before. Most such conditions were written so that a write could not pass its field's limits. Writes stop at their limits by themselves ([what](rules.md#what)), so the condition tests nothing.
- **A condition that never holds** (`GAME1020`): no value in the declared ranges meets it, so the rule never runs. This is one more Z3 query per rule with a condition that does not always hold (`predicateNeverTrue`). It is sound: the declared ranges hold every state the game can reach, and more. A rule whose condition a JS callback decides, or that the model cannot express, gets no answer and no warning. The events of a branched action are the ways through its branches, so an arm is reported only when no way that takes it can hold (`neverTaken` in `unreachable-arms.ts`): two arms of `guards` side by side that exclude each other are each fine alone.
- **An arm that never runs** (`GAME1020`), as the arms before it hold whenever it does (`unreachable-arms.ts`). A quick search over bounds and the constants near them finds most arms that do run. An arm for which it finds no state is reported only once Z3 proves, over every value in the bounds, that none exists (`settleArmWarnings`, which `compileGame` awaits after reading the classes). Z3 also decides which earlier arms the message names. Also here an arm is reported only when every way that takes it never runs, and of arms one in the other only the cause is: the arm inside, by its number in its own `guards` or `match`, or the outer `else`, at that word, when nothing reaches it at all. The search alone was wrong for conditions that relate many fields: a strict chain `a > b > … > h` holds only for spread-out values that it never tried.
- **A rule that stops working** (`GAME1034`), in `rule-lifetime.ts`. A field is a counter that only grows when every write of it, in every rule, merge and transaction rule of its class, is an `add` (an amount is never negative, but a computed one may be), and no JS callback may write it (`monotoneFields`). A rule that adds a fixed step to it and whose condition needs it at most a fixed limit runs at most `(limit − start) / step + 1` times (`lifetimes`); then the whole rule is refused, or the next arm is tried, not just the add stopped. A setup's or a draw's start counts from the field's minimum. Organizer corrections in a pause may lower a counter, so the count is without them. It is reported only when the limit is one that the step would carry past the counter's maximum: such a condition only kept the write within the limits, and now that writes stop there, it ends the rule for nothing. A lower limit is the game's own, such as "the first three arrivals". A counter that only shrinks, under a condition `atLeast`, is not reported: lives or ammunition that run out are usually the point. A rule that stops only after 10,000 firings or more (`quietFirings`) is an information rather than a warning: few sessions get that far, and the many counters guarded up to 99,999 or 999,999 were noise.
- **How often the root may push a timeline event** (`GAME1015`, `timeline-budget.ts`). A type that Z3 does not prove is pushed at most once may still be bounded by counters: when every rule of the root that pushes it is stopped by one (`pushBound`), the bound is the sum of their counts, times the pushes in each. The build warns only when that many do not fit, with both numbers; otherwise their bytes count toward the total it checks. A type with no bound is warned of as unbounded, as before. When only the organizer's inputs push it, the message also says how many fit.

These checks add about one Z3 query per rule with a condition, and some per arm that the search finds never runs.

## JavaScript in games

Screens and `run()` are the game's own code. They are bundled with what they import from the project, and changed to the old JavaScript that mQuickJS knows. In `run()`, `callbacks.ts` refuses what would differ between devices, such as `Math.random` or `Date`.

A `run()` says in its parameters which parts of the state it uses, `({ local, inputs }) => ...`; the build reads only that, and nothing is proved of what is inside.

## In the browser

Studio's worker calls `buildBrowserGame` (`browser-game.ts`) with the project's files, TypeScript's library, and WebAssembly builds of esbuild and Z3. Z3 needs a page with the headers `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`, which the local servers send.

Studio then plays the package on the runtime itself, built as WebAssembly from `simulator/`, with Schwi as the radio.

## The command

`game-build-cli.js --project <tsconfig.json> --out-dir <folder>`, and

- **`--name`**, **`--revision`**: of the package; else the folder's name and 1. `game.build.json` is not read.
- **`--proof-limit <n>`**: how much work Z3 may do; 0 for none.
- **`--adapter <class>:<device type>=<file>`**: a screen from elsewhere.

It prints each class's [state layout](storage.md#state), what takes the package's bytes ([package size](#package-size)), then the flow of its numbers, for information:

```
flow box
  wares: lowered by trade box.enter_truck, trade truck.buy, never raised
  seen: set by enter(truck)
trade box.enter_truck keeps box.wares + box.received + truck.cargo (proven)
```

- **`flow <class>`**: each number of its state that a rule writes, and the rules that raise it, lower it or set it, a transaction's half as `trade <name>`. `never raised` and `never lowered` mark a number that only falls, such as stock nothing refills, or only grows.
- **`trade <name> keeps <fields>`**: the smallest sets of numbers, at least one of each side, whose sum the transaction's two halves leave as it was when it settles. The build finds them by its own arithmetic and Z3 proves each; `not proven` when proofs are off, or the halves do what the build cannot see into. A trade without such a line moves nothing from one side to the other, or loses some of it on the way: declare `conserved` to have it checked.

Then it prints the messages, each with the places it relates to and the link to its code's section of [Errors and limits](errors.md#messages), then one line for each warning that a [`tet-ignore`](errors.md#ignoring-a-warning) comment quieted. `game-diagnostics.ts` lists the codes, links them, and reads those comments.

## The same bytes

A game gives the same package on every computer. `test/fixtures/game-build-hashes.txt` has the hash of each example; a change of the compiler that changes them must change the file.

A change of the package's format, or of the JavaScript's interface with the runtime, bumps the format version, in
`ts/analysis/format.ts` and `include/bricks/tet/format.hpp` together, so that no device runs a game it cannot read
([format version](storage.md#format-version)).

## See

- [Development](development.md): its tests.
- [Storage](storage.md#game): the package.
- [Architecture](architecture.md): what plays it.
