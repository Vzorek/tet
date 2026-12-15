# Architecture

How Tet works inside, for those who change it. To make a game, start with the [tutorial](tutorial.md).

```
   game.ts ──compiler──▶ package ──USB──▶ root ──radio──▶ devices
                                           ▲
   admin page ──USB, console───────────────┘
```

A game is written in TypeScript. The [compiler](compiler.md) checks it and turns it into a *package*. The package goes to the root, and from the root by radio to each device one hop away (`Replicator`, [preparing devices](sessions.md#preparing-devices)); devices do not pass it on to each other, only the register spreads further. Each device takes the part of its own class and plays it.

Every device runs the same code and holds its own state. It waits for another only in a transaction or a request.

## A device

`Node` (`include/bricks/tet/node.hpp`) is one device. It holds:

- **`Library`**: the games, setups and sessions it has.
- **`Replicator`**: gets them from the root, one hop away; on the root, gives them out.
- **`Device`**: which game is on, who plays, whether it runs, what time it is. See [sessions](sessions.md).
- **`Airtime`**: the only one who sends by [radio](radio.md).
- **a `Session`**: the game that is being played.
- **the journal**: what must outlive a power cut. See [storage](storage.md).

Every game is played by a `PartialSession`, with either kind of root. It has two halves: `LocalPlay` plays the device's class, and on the root `RootPlay` plays the root's. Rules run as JavaScript, in mQuickJS (`game/js_game.hpp`); numbers, checks of ranges, storage and radio are C++.

## One event, from a button to the root

1. The hardware makes an event: `primary`.
2. The `on` of the device adapter turns it into an event of the game: `useShield`.
3. `SessionGame` runs the rule. It reads the state and what neighbors said, checks the conditions, and changes a copy. If the rule refuses or fails, the copy is dropped.
4. The event is written to the journal, with everything it read: inputs, the neighbors' values, readings. Random numbers follow from the session, the device and the event's number. So replaying it gives the same state again.
5. The copy becomes the state. The next `tick` sees that what `render` reads changed and calls it; its calls set what the board shows.
6. The radio tells the neighbors: the device's `neighborhood` values, as often as the game says. Shared values that changed go to everyone.
7. With a full root, the event goes to the root, again and again until the root says it has it. It may take hours, if the device is far away; another device may carry it.
8. The root writes it to its own journal and replays it on its copy of the device. The admin page shows that copy.

With a full root and `"liveCorrections"`, the root may also send a device a merge or a correction to run on its own state, at any time ([live corrections](full-root.md#live-corrections)).

A request goes to the root, which runs its own rule for it as it arrives: with a full root inside the event's record, with a partial root on its own. A partial root has no copies of devices.

## Who is who

A device's id is its MAC address, six bytes; a card's, six bytes of its UID. Nothing is encrypted or signed: whoever speaks the protocol can play.

## Two devices at once

A transaction is an exchange of messages between neighbors: an *offer*, an *answer* and, if the one who answers writes something or its answer is tested, a *confirmation* or a *decline*. The offer and an accepting answer carry the trade's [messages](rules.md#messages). Each side keeps in reserve what it is to give, until both are done or the time is up. A refused or declined trade leaves no record on either side, but the decline of a part the responder held, which ends its held mark. The two may part in between. A side that cannot tell how the trade ended, a responder that hears neither a confirmation nor a decline or an initiator that hears no answer, does what the game's [`onPart`](rules.md#transactions) assumes: as if it failed, none of its part, or as if it succeeded, all of it, numbers and other writes alike (`Replay::lands`). The other side may have ended the other way, so then things vanish or exist twice in either mode: neither promises more than that the doubting side behaves exactly as the trade's failure or success would have it. One who made an offer and loses its power forgets it, which is as if it failed. See `partial/transactions.hpp`.

A responder that writes holds its part from its accept until the confirmation: it journals an `H` mark, which records the offer and answer it accepted, the physical values its response read and its game time, not the changes it made. A reboot replays the records before it and makes the response's changes again from those, as every record is replayed from what happened (`LocalPlay::remade`). What it holds is a `Part` (`partial/transactions.hpp`): the differences of its numbers, which it reserves (`Changes`), and its other writes in order (`Writes`), which `JsGame` tells as it makes them (`Effects::wrote`) and makes again on the state as it is when the part settles (`JsGame::apply`). The part's ending, an `R` record, keeps both as they were made, the writes with their values: the full root replays `R` but never sees `H`, and making them again at the ending would read a later state than the one the response saw. For the same reason a snapshot taken while a part is held writes its `H` mark again with its `Part`, since the state its response read is behind the snapshot.

A power cut after a snapshot and before the `H` marks written after it loses the promises whose marks are missing. The responder then keeps what it was to give and does not get what it was to receive, whatever `onPart` assumes, while the other side may have settled. This is accepted: a snapshot holds no open transactions, as a restart ends them, with the held mark the one exception, and the moment between the two writes is brief.

The writes that are not amounts are held as writes, not as a reserved bound, so a test that reads what they write is tried on each outcome: `LocalPlay::context` gives every live rule the open parts' combinations (`bayou::Outcomes`), and `JsGame` evaluates a guard and each arm's test on all of them (`JsGame::tested`). Replay has none, and needs none: a rule that held on every outcome held on the state, and a branch that differed refused, so replay takes the same arm.

## Cards

A card holds its own state. A visit reads it, runs its rules on the host, and writes it back, to one of two places on the card in turns, so that one pulled away early keeps its old state. See `guests/card.hpp`.

## Only what a game uses

A game pays only for the features it uses: where a game does not use one, the build leaves it out of the package, or the runtime does not set it up. Each entry says what is skipped, when, and where.

Neighbors and transactions:

- **Advertising.** A class advertises only if a resident class reads its neighborhood values or binds its devices, as often as the most eager of them asks. Otherwise no beacon and no frame on change. `neighborhoodPlan` (`neighborhood.ts`), class flag b3; `carrier_plan` (`roster.hpp`), `StateCarrier::poll`.
- **The neighbor table.** Kept only by a class that hears another (class flag b4); otherwise beacons are not taken in. `neighborhood_plan`, `Neighborhood::listens` (`partial/neighborhood.hpp`), `StateCarrier::receive`.
- **The beacon's fields.** A neighborhood field goes on the beacon only if a resident class reads it by radio: a bound neighbor's value, `max`, `sum` or a `where`. Others are built as local. `markAdvertised` (`device-class.ts`), `advertisedValues`.
- **The responder table.** Reserved only for a class that responds to a transaction (class flag b5); the build counts it against the device type's budget only then. `responds` (`game-compiler.ts`), `transaction_initiators` (`partial/transactions.hpp`), `tableBudgets` (`device-limits.ts`).
- **Messages.** The offer and the answer carry entries only for a transaction that declares them, at their types' widths. A responder holds its part (an `H` mark, an escrow, a confirmation awaited) only if its response writes or its answer is tested; a response that writes nothing ends at its accept. `TransactionSide::responder_holds` (`game/types.hpp`), `partialFrames` (`partial-frames.ts`).
- **Failed trades.** A refused or declined trade journals nothing and is no interaction for late entries; only the render hears of it. `LocalPlay::end`, `LateEntries::classify`.

Values of the game and the root:

- **Shared values.** Only a game that shares (`Game::shares`) gets `shared::Gossip`, the root's `shared::Order` with its conflicts, `shared::Held` and the boot scan of `A` pages, and the write number in each `E` record. `partial_session.hpp`, `root_play.hpp`, `local_records.hpp`.
- **A full root.** Only under `root: "full"`: publications, the relay, `RootViews`, `RecordUplink` in place of the outbox; and the `published` list in the package. `PartialSession::m_full_root`; `publishedValues` (`game-compiler.ts`). See [state](state.md#settings).
- **Live corrections.** Only with `corrections: "liveCorrections"` does the root keep merged events' values and take back, and a device take live corrections. `RootPlay::take_back`; [live corrections](full-root.md#live-corrections).
- **Invariants.** Loaded and checked only if the game declares some. `PartialSession::check_invariants`; [invariants](rules.md#invariants).
- **Classes on the root.** A full root loads a class's code at its first device's admission. `RootViews::class_game`.
- **The schedule.** Followed only if the game has one. `Device::follow_schedule`; [the game's schedule](sessions.md#the-games-schedule).

The journal:

- **Merged ticks.** Firings of ticks merge into one `C` record when none of them reaches beyond the device: no request, transaction, shared write, neighborhood or LVar change, no value an `all` reads, one period. Under either kind of root; not while the journal is full. A power cut loses the open run, up to its merge window; accepted ([storage](storage.md)). `LocalPlay::fire`, `merge`, `outward`, `owns`.
- **Recorded game time.** An event records its game time only if it is timed: it reads elapsed or heard times, schedules, starts a transaction, logs a time. `device-class.ts`, `api.recordTime` (`runtime-game.ts`).
- **LVar parts.** A class keeps words for an LVar only if it contributes to it (or a JS callback may). `ownComponents` (`runtime-game.ts`).
- **Card visits.** A host journals a visit (`V`) only under a full root or with a late setting. `LocalPlay::journal`.
- **Late entries.** A device judges entries heard late only with a late setting other than `"now"`, and a full root reads its journal a second time at boot, for devices with a `U`, only then. `LocalPlay::late`, `RootPlay::late`; [late entries](sessions.md#late-entries).

Code and hardware:

- **Package code.** A device reads the package's index and loads only its own class, its own screen and the guests it hosts. `RangedReader` (`package.hpp`); [storage](storage.md#game).
- **Card hosting.** A device sets up `bayou::Host` only if some guest class names its class as a host; the root never. `PartialSession::load_host`; [cards](cards.md).
- **JS callbacks.** A class without callbacks gets no callback scope or table. `callbackScope` (`runtime-game.ts`).
- **Arithmetic.** A class's code carries the functions of [arithmetic](rules.md#arithmetic) (`__s`, `__div`, `__mod`, `__w`) only if its rules or a message it makes compute with `plus`, `minus`, `times`, `div` or `mod`, or write a computed number; `least`, `most` and `clamp` are `Math.min` and `Math.max`. `arithmeticFunctions` (`runtime-game.ts`).
- **Trade names.** A transaction side's name, which the render of a failed trade gets, is in the code only for an initiator of a class that is not a guest: no other side's failure is rendered. The code's bytes and each function the runtime exports cost every class memory, so a transaction's words share one export (`transactionData`) and its four parts two (`respond`, `settled`). `partialGameSource` (`runtime-game.ts`), `JsGame::install`.
- **Physical state.** The adapter's poll runs only when a rule reads a physical value and the hardware changed since. `polled` (`partial/interactions.hpp`).
- **Adapter reads.** An adapter's tables list only the state, entries, params, events and timers whose names its code writes out, and the device makes an object for each of those only; it keeps the setup's names only of a list whose entries or `setup.key` param it reads. A name the code computes, which the tables cannot list, is refused at build. `readTables` (`adapter-core.ts`), `JsGame::adapter_game`, `JsGame::setup_names`; [screens](screens.md#the-devices-state).

The state carrier's Trickle runs in every session, also for a class with no LVar and nothing to advertise.

## See

- [Sessions](sessions.md): which game is on, and the clock.
- [Radio](radio.md): what is sent.
- [Storage](storage.md): what is kept.
- [Full root](full-root.md): what the root does with events.
- [CONTEXT.md](../CONTEXT.md): what the words mean.
