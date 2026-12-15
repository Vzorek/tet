# Errors and limits

The build checks a game before it can run. What it says has a number, `GAME1005`. An *error* stops the build, a *warning* does not, an *information* just tells. A number beginning with `TS` is a mistake in the TypeScript.

Each message points at the code it is about. One of a check on the whole package, such as its size or whether a class loads on a device, points at the declaration of the class it names, else at `definePackage`. Under a message come the other places it concerns: where a helper that went wrong was called, the `when`s that always come first. A proof that failed shows its counterexample, a state on each line, the class's values by name. Studio lists each place under its message, to open it.

One build reports every error of the [step](compiler.md#steps) that found one, and of the steps that do not build on it, up to 50; then it says that it stopped. Each class, field and rule is read on its own, so a mistake in one does not hide one in another. A mistake that others would build on, such as a class or a field, stops the reading of the rules until it is fixed, so that an error is not reported for what follows from it. The same place is reported once. The proofs and the measurements are independent: a game refused for a proof is still measured.

## Messages

Each code has its section here; the command line prints its link under each message, and Studio links it from the message.

### GAME1003

As an error: the build cannot have this here, or cannot see what it is. The message says what to write instead. Most often:

- *"This predicate is not part of any event..."*: a test or an action that nothing uses, exported or not, each with its message. Delete it, or give it to a rule.
- an `if`, `?:`, `&&` or `||` on a test or value of the game: the build decides it once, when it runs the definition, never on the device. Use `all()` for a rule that needs both tests, `guards()` for one that chooses. The build finds it by type, and, where the type does not say (`any`, `unknown`, a type parameter), as the definition runs: there a field, test or action in a condition, compared, turned into a string or given to `Boolean` (`[x].filter(Boolean)`) is refused too. Comparing two classes (`cls === shop`) is allowed: it chooses between declarations.
- a duplicate event, timeline event, request or class name: the message names where the first is.
- *"a game definition must be deterministic: it cannot use ..."*: the definition read the clock, chance, or the computer it runs on, such as `process.env` or its time zone ([running the definition](compiler.md#running-the-definition)).
- *"The game definition does not finish..."*: a loop of the definition went on past 10,000,000 passes of all its loops. The message points at it, and at the calls that led there.

### GAME1004

A [device adapter](screens.md) does not build: an unknown event, a [reading](screens.md#readings) its device type does not have, something a device cannot run, or a missing `defineAdapter`.

### GAME1005

Too big for a device, or something that cards cannot have. See [limits](#limits). A package past 64 KB is reported at `definePackage`, with what takes its bytes ([package size](compiler.md#package-size)). As a warning: the build did not try whether the game fits in a device's memory, as it had no devices' engine; `tet` and Studio have one.

### GAME1011

This needs a full root, but the game says `root: "partial"`. The message names what needs it: among others each use that makes a value of the game a shared value, as a type a change may lower (`Bounded`, `Min`, `Latest`), a merge, `atMost` or `observe.global` of it ([how a value is kept](state.md#how-a-value-is-kept)). Or a rule touches the state of another class: read it through [`near`](rules.md#devices-near-each-other), change it in a [transaction](rules.md#transactions).

### GAME1012

A timeline event is declared `once`, but may be sent twice. Let its rule remember that it was sent, and test that.

### GAME1013

Too long for one radio message. Give the numbers smaller ranges, or send fewer.

### GAME1014

Devices would seem to leave when one message is lost. Make `leaveAfter` at least three times `advertiseEvery`. Or `pairs` names two classes that have nothing to do with each other.

### GAME1015

How many timeline events fit in a session, beside the most the game's schedule writes. As a warning: the root may send more, or the schedule alone may not fit. Then the rest are refused, and the game goes on; a schedule step that does not fit waits. When a counter stops the rules that send a timeline event, the message says how many times they may, against how many fit; when only the organizer's inputs send it, how many presses fit ([how the build counts](compiler.md#what-the-build-tells-of-rules)).

### GAME1017

An invariant is wrong. A game with a partial root has none (`GAME1011`).

### GAME1018

`onLeave` reads or trades with the device that left. It is gone: only its `id` is known. Do it in `onEnter`.

### GAME1019

Your [JavaScript](screens.md#javascript-in-rules) uses something it cannot, or is not wrapped in `run()`. As a warning: the build does not check what it does.

### GAME1020

A `when` that never happens, as those before it always do first. Change their order. Or a rule's condition holds for no value in the declared ranges of what it reads, so the rule never runs. An arm is named only when nothing ever runs it: of two `guards` side by side, a pair of arms that cannot hold together is no mistake. Arms count within the `guards` or `match` they are written in, and a whole `else` that never runs and branches itself is named at the word `else`.

### GAME1022

Tells which classes are hosts of a card.

### GAME1023

Two setup values have one name and different ranges. Rename one, or make them alike. Or one setup value is both a time of the [schedule](rules.md#schedule), in seconds, and a timer's delay, in ms: give each its own.

### GAME1024

A [setup file](setups.md) does not fit the game: a value it does not have, or out of its range, a class that is not there, a value missing. The message says which.

### GAME1025

A [tick](rules.md#classeveryperiod-action) fires more often than once a second. Each firing takes a journal record of its own; the message says how many bytes an hour, and how many hours of them a device's smallest journal (576 KB) holds, against `expectedHours`. A tick that changes a value other devices hear also sends each firing by radio. Make the period longer.

### GAME1026

A class's own events always involve others, so `late: "atItsTimeIfAlone"`, of the pause or of a timeline event, will rarely place it at its time ([late entries](sessions.md#late-entries)). The message names the class and the rule: a tick or a timer that changes a value of the game, a neighborhood field, or starts or sends something, makes almost every stretch count whole; a button that does, every stretch in which it is pressed; a class whose only events are `onEnter` and `onLeave` is named too. Make the rule change only the class's local fields, or use `"atItsTime"`. A neighborhood field that other classes read only in a transaction's [message](rules.md#messages) is named with the advice to make it `local`: a message passes a local field on too.

### GAME1030

Something in the game can never happen (`reachability.ts`):

- a timer's rule in a guest class: on a [card](cards.md) a timer never fires;
- a timeline event that is sent and that no class reacts to, or one that classes react to and nothing sends;
- a request that no class sends;
- an event of a class with [device adapters](screens.md) that none of them fires: only a device's button makes it;
- as an information, an event that the adapter of a device type does not fire, where another's does: on that type it never happens;
- a class that no [setup](setups.md) links a device or card to, in a game with setups: only the organizer can give it to a device by hand, and a card no host provisions never plays it.

### GAME1031

Tells of a field, param or list of a class that nothing reads (no rule, device adapter, invariant, schedule step or other class: only the admin's live view shows it, and on a guest class, the bytes it takes on every card), or a field that starts at a number and that nothing changes, which a param or a literal would say. A `run()` reads and changes all of each part of the state it names. A device class with no device adapter yet is not told what nothing reads, as its screen is still to come.

### GAME1032

Tells of a [transaction](rules.md#transactions) whose response tests a field or list that it also sets: while one trade's part is held, another's test must hold whether it settles or not, so the class takes such trades one at a time.

### GAME1033

A rule's condition always holds, for every value in the declared ranges of what it reads, such as `atLeast(0)` or `atMost` of the field's maximum. Remove it, or make it test what you meant: a write stops at its field's limits by itself.

### GAME1034

A rule stops working after so many times. Its condition needs a counter that only grows (only `add` writes it) to be at most a limit that its own `add` would carry past the counter's maximum, so after that many times the whole rule is refused, not just the add stopped. The message says how many. Drop the condition: the counter stops at its maximum by itself, and the rule goes on working. A capped upgrade is written so: `level.add(10)` on a `level` of `max: 100` takes it to 100 and no further. From 10,000 times on, as an information: few sessions get that far.

### GAME1035

A rule breaks an [invariant](rules.md#invariants), or it never holds. At a rule: it changes a `conserved` total, or who holds an `exactlyOne` field, on one device alone; move it in a transaction. At a transaction: its two halves do not move as much, often because a message entry stops at its max. At the invariant: an `exactlyOne` field that no device, or more than one, holds at the start. These are warnings: invariants are advisory, and the root reports a break while the game plays. Its message says "may break" where the rule does what the build cannot see into, such as JavaScript. As an error: a comparison that holds for no devices, whatever they hold.

### GAME1036

A [lasting timeline event](rules.md#lasting-events), or one the schedule sends prepared, used as it cannot be. Its `lasts` is whole seconds, at least one; its data takes at most 16 bytes, its `length` among them, as each device keeps the data of every one underway, and has no field of its own named `length`. A class reacts to its `.start` and `.end`, not to it bare, and `.start` and `.end` are only of a lasting one. `.active()` and `.inactive()` test single values of its data against a field, an input or a literal, and not in a guest, which applies no timeline events, or in a request's or a transaction's rule, which another device judges by its own timeline. A timeline event the schedule sends `prepared`, lasting or not, has the same 16 bytes of data at most: every device holds it until its time among its events underway ([sessions](sessions.md#the-games-schedule)).

### GAME1090

A `tet-ignore` comment names no code, a code the build does not give, or quiets nothing. Remove it, or correct its code.

### GAME1099

The build failed inside Tet, not because of the game: a bug in Tet. The message gives the build's own words. Please report it, with the game.

## Ignoring a warning

A comment `// tet-ignore GAME1025` quiets that warning or information where it applies: the comment at the end of a line quiets that line, a comment on a line of its own the next line of code. After the codes, the rest of the comment is free, for the reason:

```ts
// tet-ignore GAME1025 the bench test wants it fast
pack.every(250, pack.state.local.charge.subtractClamped(1));
```

It names one or more codes, and quiets only those, on that line: there, or in a place that a message names beside its own, as where a helper was called. An error is never quiet: a game cannot be built with it. What was quieted is still listed after the build's messages, as `ignored`. A `tet-ignore` that quiets nothing in a build without errors is a `GAME1090` warning, so that none outlives its reason.

## Limits

A game:

- 32 classes, the game among them
- 1357 bytes of timeline events in a session: the timeline's 1397, less the first start and the room kept for pauses and a root restart ([the timeline](sessions.md#the-timeline)). One takes 7 and its values; a pause and resume take 12; the organizer's scheduled start or pause up to 13 and a cancel up to 8 come out of the same bytes, and so do the [schedule](rules.md#schedule)'s entries: the build counts for each step a mark of 8, for a step on demand its start or pause of 6 (two for provisioning) or its timeline event, and for a prepared step its entry of 13, or its timeline event and 8 more for a prepared `send`, written twice with a cancel between, as when its time moves once; each further move takes 21 more, which the build does not count; a change of a runtime param counts as an event, and is refused once fewer than 349 bytes would stay for the game's own.
- 24 [lasting timeline events](sessions.md#lasting-events) underway at once, each with at most 16 bytes of data and a length of up to 65,535 s; the root refuses one that would leave fewer than 8 free, as devices that heard an event late may hold more for a while; a device that would hold more than 24 stops with `Package`
- 64 setup values, counted over all classes
- 64 steps of the [schedule](rules.md#schedule)
- 255 [values of the game](state.md#values-of-the-game) and [counts of devices](state.md#other-devices) together, at most 177 of them values of the game. This is a known limitation: all values of the game travel in the first frame of the root's answer.
- 64 KB, once built; every build says how much of it it takes, and by what ([package size](compiler.md#package-size))

A class:

- 32 numbers and device ids, with its setup values and timers
- 8 flags and counters, with the game's values in a game with a partial root
- 256 bytes of state. A number takes one byte up to 255, two up to 65535, else four; a device id six.
- 32 events, each `when` counted as one
- 64 values in all its events: inputs, what they read of neighbors, random numbers
- about 20 KB for its rules, its JavaScript and its device adapter, together with the cards it hosts, and for what its render draws. With the devices' engine, the build loads each class with each of its adapters, and renders it once from its starting state, values a setup gives as 0, on a board that has that device type's render API, as the device binds it: a render that fails or runs out of memory there is a `GAME1005`
- 4 open transactions
- 16 sides in transactions, each an initiator's or a responder's part of one
- 48 bytes of writes that are not amounts in a transaction's response: device ids, Flags, timers, lists and logs
- 4 entries in each of a transaction's two messages, which with its data fit one frame
- 4 bytes of numbers in its `global` state, if [`all`](state.md#other-devices) reads it

An event:

- 32 inputs
- 4 changes of values of the game

A session:

- 4,294,967,295 requests from each device. Past them, under a partial root the device stops with `Requests`; under a full root, which numbers each device's requests itself, the root does
- 4,294,967,295 writes of shared values by each device: an event that changes values of the game, or its own values that `all` reads, is one. Past them the device stops with `Requests`
- 4,294,967,295 writes of shared values by the root: its own events and the rules of all devices' requests count together. Past them the root stops with `Requests`, before it keeps the event that would make one more
- with a partial root, 64 requests of a device that the root has not acknowledged: until it does, an event that sends one more is refused ([`game.request`](rules.md#gamerequestname---))

A number is whole, from 0 to 4294967295; a value of the game's, and one that `all` reads, up to 2147483647. A timer and an advertisement period are at least a second; a tick's period at least 100 ms.

A project in Studio has at most 64 files, 64 folders and 2 MB; the simulator, 32 devices.

## See

- [Rules](rules.md), [State](state.md), [Screens](screens.md): what to write.
- [Troubleshooting](troubleshooting.md): when the game runs and something goes wrong.
