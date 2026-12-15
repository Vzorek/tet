# Sessions

Which game is on, with which setup, whether it is paused, and what time it is. The root decides all of this; every device keeps it and passes it on, so it reaches those who never hear the root.

```
create <setup number>   # on the console of the root; the admin page does it for you
start
pause
pause +900              # scheduled: in 15 minutes of the session clock
cancel 5                # a scheduled start or pause that has not taken effect, by its number in `timeline` (hex)
provision on            # from a pause; `provision off` goes back to it
```

## What there is

- **Game**: a *package*, which the [compiler](compiler.md) makes. It is named by the hash of what is in it.
- **Setup**: the game's values, and the values of devices and cards. It has a number from 1 to 65535 that the organizer chooses (`Setup::number`).
- **Session**: one time a setup is played, on one root. Its number, which only grows, is the root's register counter when it begins (`Register::session`).

Starting again is always a new session. An old session cannot be loaded again.

A setup stored under a number that is already used replaces the old one on the root (`Library::put`). The register names a setup by its number and by the hash of its contents, so devices learn of the new copy (see [the register](#the-register)).

## The register

`RegisterPacket` (`session_control.hpp`): the session's number, the root, the game, the setup's number and the hash of its contents (`Library::content_hash`), the kind of root, the *timeline*, and a counter. Only the root changes it, and each time the counter goes up. The highest wins.

A setup stored on the root anew under the session's number changes the hash in the register (`Device::rehash`). A device whose copy has another hash plays on with it and shows a warning (`Node::warning`, and `warning()` of the hardware when it has one) until it is beside the root again. Then it fetches the root's copy (`Replicator::Required`: a setup is stored only with the hash asked for), and the session loads again from its journal. If the new copy gives it another class, it starts that class over. A device whose copy under the number is of another game does not play it: it waits for the root's copy.

One root per area is assumed, and nothing settles two. A device follows the highest register it hears, whichever root sent it, and takes pieces from any root it hears. A root takes no other root's register or summary: it only numbers its next session above them ([what it keeps](devices.md#what-it-keeps)). So a second root in reach, of another game or a board on the bench left on as a root, takes every device that hears its next command, and the two roots take them back and forth. A device that was the root when it was switched off listens as it boots, and stays an ordinary device if it hears any root ([the root](devices.md#one-of-them-is-the-root)). Keep one root switched on where a game is played.

Devices left switched on from an earlier game are the same risk: a root whose storage was erased numbers from the start again, so the command they hold may be higher than its own, and its players follow it when they hear it, also from the root itself, which takes it and spreads it while it listens as an ordinary device at a restart. Only its next session is numbered above what it heard (`Device::floor`), so switch off or [wipe](console.md) the devices of other games first.

`Device` (`device.hpp`) holds it, writes it to the journal before anything else, and spreads it:

- **A command** goes out at once, flooded as far as its TTL.
- **Then** neighbors tell each other what they have: often when something is new, seldom when all agree, from every 0.1 s up to every 2 s, and not at all while two others in reach just said the same. This is Trickle (`trickle.hpp`). For 10 s after a device learns a new command it sends the whole register. Later it sends a short summary (`RegisterSummary`): the counter, the session and the root, with the clock.
- **A neighbor that is behind** gets the whole register: one who hears a summary behind its own sends it within 0.2 s, unless another sends it first. One who hears a summary ahead of its own sends its own summary every 0.25 s for 3 s, until a neighbor answers with the register.

A new session throws away what was left of the old one.

The root also keeps the devices it admitted (`Register::admitted`) in its journal, each with its owner number, one record each: there is no limit to them but the journal. Another device keeps its own admissions there, and the class the root linked it to in this session. These do not travel.

## The timeline

The list of all starts and pauses, [scheduled](#scheduled-starts-and-pauses) ones and their cancels among them, of the begins and ends of [provisioning](#provisioning), of the marks of the [game's schedule](#the-games-schedule), and of the game's timeline events, in the order the root pushed them, each with the session time it was pushed at (`Timeline`, `TimelineEntry`). It is sent whole, so a device that was away learns all it missed. Game events, provisioning and cancels count in that order; starts and pauses count by when they take effect.

Each entry takes its type and the time since the one before it, as a varint: a start or a pause up to 6 bytes. A scheduled start or pause takes also how much later it takes effect and the number of the schedule's step it is, if any, up to 13 bytes (`Timeline::scheduled_bytes`); a cancel the number of the entry it cancels, up to 8 (`Timeline::cancel_bytes`); a step's mark the step's number, up to 8 (`Timeline::step_bytes`); a game event its argument count and arguments, and one [prepared](#the-games-schedule) for later (`TimelineEntry::prepared_event`) also how much later it takes effect and its step, up to 8 more (`Timeline::prepared_bytes`); the change of a [lasting event's](#lasting-events) end (`TimelineEntry::end`) the number of the entry it changes and the new length, up to 13 (`Timeline::end_bytes`).

It has room for 1397 bytes, the first start among them (up to 10). The game's events, the entries of the [game's schedule](#the-games-schedule), and the organizer's scheduled starts and pauses and cancels, may fill it up to 30 bytes short of that, which stay for one more pause and start of the organizer's and for a root restart's pause, start and pause (`Device::fits`, `Timeline::restart_reserve`, `Timeline::organizer_reserve`): 1357 bytes for all of them. The build takes the most the game's schedule may write out of them, and counts how many of the game's events the rest holds (`GAME1015`, `scheduleBytes`, [limits](errors.md#limits)); each organizer pause and start, scheduled entry and cancel takes from the game's events too. When it is full the root refuses more of the game's events, and the game goes on; and it refuses to schedule or cancel. A change of a runtime param counts as a game's event, and is refused unless a quarter of the timeline, 349 bytes, stays beside it for the game's own events (`Node::param_reserve`). Provisioning begins only if there is room for its end and a start after it.

Each start, pause, cancel, begin and end of provisioning begins a new *phase* (`Timeline::phase`), a scheduled start or pause when it is pushed, not when it takes effect; a step's mark does not. A correction belongs to the phase it was made in.

## Scheduled starts and pauses

The organizer may schedule a start or a pause for a later session time (`start <at>`, `pause +<s>` on the [console](console.md#start-pause), in seconds, `Node::schedule`, `Device::schedule`). It is an entry of the timeline that says when it takes effect (`TimelineEntry::scheduled_start`, `scheduled_pause`), and it spreads as any other. Every device that has it applies it when its own clock reaches that time (`Timeline::running`), also one that never hears the root again: the game stops or starts everywhere at once, to within the clocks' second.

- **Order is by when.** Each start or pause sets the session running or paused from the time it takes effect; the latest in effect counts, and of two at the same time the one pushed later. So entries pushed in any order give the same state and the same game time (`Timeline::elapsed`, `Timeline::in_effect`). A start while running, and a pause while paused, change nothing. A start or pause for now counts on a device as soon as it has it, as today, also on one whose clock is a little behind the root's.
- **Manual commands mix in.** The organizer may still start and pause at any time; a scheduled entry still takes effect at its time. A pause scheduled for 10:30 stops a game that the organizer paused and started again at 10:20; one that comes while paused changes nothing. A scheduled time is of the session clock, so a pause before it does not move it.
- **Cancel.** `cancel <n>` (`Device::cancel`) pushes an entry that cancels the scheduled start or pause numbered `n` (`TimelineEntry::cancel`), before it takes effect. A cancelled entry no longer counts, and stays in the timeline and the journal, which only grow. A device that has the scheduled entry but not yet its cancel applies it: as with a pause it has not heard of, what it does then counts.
- **Room.** A scheduled entry and a cancel leave the room that game events leave ([the timeline](#the-timeline)), so the organizer's pause and start, and a root restart's, always fit.
- **Provisioning.** Neither is pushed in provisioning; provisioning does not begin while a start is scheduled that has not taken effect: cancel it first.
- **A root restart** pauses a running game as before, and the game waits for the organizer's start. Scheduled entries stay: a start scheduled for after the restart takes effect, as on every other device; cancel it to keep the game paused. If a scheduled start took effect between the root's last clock save and its restart, the restart pause is dated at the boot instead of the save.
- **Screens** count down to the next scheduled pause that stops the game: `game.left` ([screens](screens.md#renderevent-api-ctx-dt)), `Device::left`, `Timeline::next_stop`. A pause of the game's schedule counts only if it is prepared: one done on demand is not in the timeline before it comes.
- **Status.** `running` in [`status`](console.md#status) says whether the timeline runs now by the device's clock; `started` is 1 once a start is in the timeline, also one scheduled for later. `timeline` on the root's console lists the entries with their numbers.

The admin page lists them under **Schedule** in Play, schedules a start or a pause some minutes from now, calls one off, and counts down the game's time left in its bar ([admin page](admin.md#schedule)).

## The game's schedule

A game may say what the root does by itself, and when: `definePackage({ schedule })` ([rules](rules.md#schedule)). Each step starts or pauses the game, begins or ends provisioning, or sends one of the game's timeline events, at a time by one of three clocks: game time, that long after the previous step, or since the first start. Times are whole seconds, as the game says them; the package holds them so (`PackageIndex::schedule`, [storage](storage.md)), and `Node` turns them into ms as the session opens, taking times that are setup values from the setup's game-wide values, also seconds, and leaves out a step whose value the setup lacks (`Node::schedule_steps`). Only the root follows it, in each poll (`Device::follow_schedule`, `plan` in `schedule.hpp`); other devices learn of it from the timeline.

- **Steps in order.** A step is done once, and not before the step before it. Its time counts from what is known: by game time, when the timeline, with the steps before as planned, reaches that game time (`Timeline::reach`); by `after`, the previous step's time, the first step's the first start's; by `sinceStart`, the first start's, also of a start scheduled for later. A step by game time has no time while the game is paused with no start ahead; it waits, and so does a step `after` it.
- **Prepared or on demand.** A prepared step, a start or a pause with `prepared: true`, is a scheduled start or pause in the timeline (a `send`, a prepared event, [below](#lasting-events)), carrying the step's number (`TimelineEntry::step`), from the moment its time is known; every device applies it by its own clock, also one that is out of reach then, and its being in effect is the step being done. A step on demand is done by the root when it comes: a start or pause as the organizer's, provisioning, or the timeline event, which reaches the classes as the root class's event sends it (`Session::step`, `RootPlay::step`, `api.step` in the generated logic); a mark after it (`TimelineEntry::step_done`) says it was done, and comes before the timeline event, so a restart of the root never sends it twice. On demand is the default: it costs the timeline only the mark and what the step does, 8 bytes more, where a prepared step costs 13 bytes each time it is written, and 8 for each cancel when its time moves. A device out of reach then misses an on-demand step, as it would the organizer's.
- **Moving.** When a prepared step's time moves, because the organizer paused a game whose step is by game time, the root cancels its entry and writes it anew once the time is known again; one whose time is unknown is cancelled until then. An `after` or `sinceStart` step does not move with pauses: it is of the session clock.
- **What is prepared.** A start, a pause, and a `send` of a timeline event whose data takes at most 16 bytes. A prepared event is pushed with the time it takes effect (`TimelineEntry::prepared_event`, `Device::push` with `Prepared`, `Session::step` with `at`): a device applies it when it comes in the timeline's order, holding it *pending* in its set of events underway (an `L` record of kind `Pending`), begins it when its clock reaches that time, at the game time then (`Begin`), and drops it if its entry is cancelled first (`Dropped`), all with no message (`TimelineEvents::poll`); a device that heard it late places it at that time ([late entries](#late-entries)). A [lasting](#lasting-events) one then lasts from that time and ends by each device's clock. Provisioning and param changes take effect in the order they were pushed, so one written ahead would count from where it is in the timeline, not from when. A device holds a prepared event among its events underway, at most 24, with its data, so a wider one is refused (`GAME1036`), and the root refuses one that would leave fewer than 8 free ([lasting events](#lasting-events)). Nothing after a step that begins provisioning is prepared, as it would take effect in provisioning.
- **The organizer.** Starts and pauses of the organizer mix in, and the schedule goes on. `next` on the root's [console](console.md#next) does the next prepared step now and cancels its entry (`Device::expedite`); the steps after it count from then. `skip <n>` marks a step done without doing it (`Device::skip`); a cancel of a step's prepared entry skips it too. `schedule` lists the steps and their state. The first start is the organizer's, now or scheduled from now (`start +600`, in ten minutes).
- **Room.** Everything a step writes, its cancel, its start or pause, its mark, and the timeline event a `send` step sends, leaves the room that game events leave, as the organizer's scheduled entries do (`Device::do_step`); only a start right after a root restart's pause may take the organizer's room, as the organizer's start does. A step that does not fit waits, unmarked: a `send` step waits unless its event fits at its widest beside its mark (`Session::step_bytes`), so that the root never marks a step done whose event it then refuses. A prepared entry that does not fit is done on demand when it comes.
- **Restart.** A root restart pauses a running game, as always. Steps by game time wait for a start; steps by the session clock come all the same, a scheduled start among them.
- **Provisioning.** A step that begins provisioning pauses a running game first, and waits while a start scheduled by the organizer has not taken effect; a start step waits for provisioning to end.

The admin page shows the steps with their clocks, times and state, and has the next step now (`next`), a start or pause in some minutes (`start +<s>`, `pause +<s>`), a skip per step and a cancel per entry scheduled by hand ([admin page](admin.md#schedule)).

## Lasting events

A timeline event that lasts: a disaster, the weather, a happy hour. It is declared with how long it lasts, `game.timelineEvent("disaster", { district }, { lasts: seconds(30) })` ([rules](rules.md#lasting-events)), and is *underway* from its time, as any timeline event's, until that time plus its length, in game time: a pause stretches it, as it stretches timers. Every device works the end out from the timeline it holds, and ends it by its own clock, also one that hears nothing after the start. Classes react to `disaster.start` and `disaster.end`, and test `disaster.active(where)`; adapters read `game.lasting.disaster.active(where)`.

- **Its length** is in its data: every lasting event has a field `length`, in seconds, up to 65,535, besides its own, whose default is `lasts`, so the organizer's input or the root's rule picks it per event (`lastingData` in `device-class.ts`). The package says which types last, their end's type and where `length` is (`api.lasting(type, end, offset, width)` in the generated logic, `JsGame::lasting`, `lasting_length`). Its data, `length` among it, takes at most 16 bytes (`bayou::Ongoing::max_data`), as each device keeps the data of every one underway.
- **The start** is the event itself: a device applies it as any timeline event, in the timeline's order (`TimelineEvents`), runs the class's reaction to `.start`, and holds the event in its set of events underway (`bayou::Ongoing`, `LocalPlay::m_ongoing`, `Replay::hold`), with its number, type and data. Its `L` record says so (kind `Apply`).
- **The end** is a type of its own, named `"<name> end"`, with the start's data, which no root sends: a device runs the class's reaction to `.end` when its game time reaches the event's end (`Timeline::lasting_end`, `TimelineEvents::due`), at the game time of the end, and drops it from the set. An `L` record of kind `End` says so, with that game time. A device that heard the event after its end starts and ends it in the same poll. So each device runs the start's reaction and the end's once for each event, also over a restart, which replays the records and rebuilds the set from them (the set is in the snapshot, `P`).
- **Two at once** both last, each ending by itself: `active` holds while either does, and each has its end.
- **`.active(where)`**, **`.inactive(where)`**: whether one of the type is underway whose data has the values `where` gives (`JsGame::active`, the predicate source `active` in `runtime-game.ts`). A device reads its own set. The root reads what its timeline says was underway when the record or input was made (`underway_at`), so the root's views and its replay read the same. Not in a guest, which applies no timeline events, nor in a request's or a transaction's rule, which another device judges against its own timeline (`GAME1036`).
- **Changing the end.** The organizer's `end <n>` on the root's [console](console.md#end-n), or the admin page's ([admin page](admin.md#schedule)), pushes an entry that names the event by its number in the timeline and gives its new length, in ms of game time from its start (`TimelineEntry::end`, `Node::end`, `Device::change_end`): now, `<s>` seconds from its start, or `+<s>` later than it would end. The latest change counts. It is refused for an event that does not last, is cancelled, or has ended by the root's clock. A device that hears a change ends the event at its new end; one whose new end has passed, at once, at the game time of the new end. One that ended it already by its clock, before it heard that the end was put off, changes nothing: it ran the end's reaction once, and does not run the start's again. No rule of the game changes an end.
- **Late.** The start's `late` setting ([late entries](#late-entries)) is its end's too. Under `"now"`, a start or a change heard late counts from when it is heard. Under `"atItsTime"` (or `"atItsTimeIfAlone"`, alone), the device places the start at its time, and the end at its time too, the start's length or the latest change pushed before it as the timeline says (`Timeline::lasting_end` with `before`): what it did within the event is judged against it, and what it did after the event's true end is kept; an end it ran later than the change says moves to the change's time. The `U` record names an end as an entry of kind `End` (`LateRecord::Entry`), at the session time its game time is reached (`Timeline::reach`).
- **Prepared.** A step of the [game's schedule](#the-games-schedule) may send a lasting event prepared, as any timeline event (`prepared: true`), so that every device starts it at its time by its own clock, as it ends it, also out of reach of the root the whole time.
- **How many.** A device holds at most 24 events underway or pending (`bayou::Ongoing::max`); one that would hold more stops with `Package`. The root refuses a lasting or prepared event that would leave fewer than 8 free by its own count (`PartialSession`'s `fits`), as a device's clock may end one a little later than the root's, and one that heard late may hold more for a while.
- **A known limit.** A root that has just restarted takes a neighbor's clock also when it is up to 1 s behind its own (`GameClock::tolerance_ms`). If, before that clock has passed the latest time the root's records reached, an event of the root begins a lasting event by a rule that needs none underway, the timeline dates the lasting event before the record that sent it (`Device::push`), and at its next restart the root cannot replay its journal: the game needs a new session. A board that was the root [listens for 5 s first](devices.md#falling-back), so there the root must also have moved its own time on after the boot, by an earlier event for example, before it heard the neighbor. The root on a computer does not listen, so it may also date its restart's pause before its last record (`Device::pause_after_restart`): game time goes back by up to 1 s, a tick of that second may count twice, and if a lasting event ended in it, the next restart may not replay. This is accepted, as each takes such a clock and such an event within the same second.
- **What it costs.** An event that runs its length costs the timeline its own entry, about 8 bytes with its length; each change of its end up to 13. A pair of events, start and end, would cost about 12 bytes and a root timer, and a device out of reach would stay in the event until it heard the end; a start and a scheduled end would cost about 16, and a change a cancel and a new end. On a device: its set, at most 24 × 20 bytes in RAM and in each snapshot.

**Why.** A disaster that ends by itself was a pair of timeline events and a root timer that sent the end; a device out of reach stayed struck until it heard the end, and ending one sooner or later took more rules. A lasting event costs the timeline the least of the three ways in every case, and ends on time on a device that hears nothing more. The length is the event's data, as the organizer picks it when sending it, with `lasts` as the default. `start` and `end` are reactions as any timeline event's, `L` records that replay as they do; the end, a type of its own, is what a class reacts to and what a `U` record places. Any timeline event may be prepared, not only a lasting one: a device holds a prepared event pending in the same set as the events underway, and begins it by the same poll, so the rest is a check of its data's width; the schedule's steps are few, so they do not fill the set. *To revisit*: whether a rule of the root may change an end; whether the end may be put off past where a device ended it already, which would start it again there.

## Pausing

A new session is paused. While paused a device takes no input, no timers or ticks run, and meetings and cards do nothing. The root's own buttons work, and messages go round.

Every game can be paused. A device that has not heard of the pause plays on, and what it does counts, unless the game places a pause heard late at its time ([late entries](#late-entries)). One that has not heard of the start ignores its buttons.

With `corrections: "liveCorrections"` the root drops such an event, judged by when the device made it, except one that only raises a `Flag` or adds to a `Sum` of the game: that counts.

## Late entries

A device out of reach hears of a pause, or of a timeline event, only when it is back. By default what it did meanwhile counts, and the entry takes effect when it arrives: `"now"`. A game may instead have the device play its records again as if it had heard the entry at its time, the session time the root pushed it at (`TimelineEntry::time`):

- the pause: `definePackage({ late: { pause } })` ([rules](rules.md#definepackage-classes-adapters--)); the begin of provisioning is a pause too.
- each timeline event: `game.timelineEvent("storm", { ... }, { late })` ([rules](rules.md#gametimelineeventname---)); a [lasting](#lasting-events) one's end follows its start's.

Each takes one of three values (`Late`, `root_type.hpp`):

- **`"now"`**: the default. What the device did counts; the entry counts from when it arrives.
- **`"atItsTimeIfAlone"`**: placed at its time only if nothing the device did since involved another device or the root; otherwise as `"now"`.
- **`"atItsTime"`**: placed at its time. What the device did alone and no longer may, it never did; what involved others stays.

*Involving others* (`LateEntries::classify`): a request; starting a transaction or ending a part of one; any change of a value of the game, or of the device's own values that [`all`](state.md#other-devices) reads (an `E` with a write, a `W`), as a device sends its own at once whether anyone is in reach or not; a change of a neighborhood field or of the device's part of an LVar; an `onEnter` or `onLeave`; a card's visit. A trade that was refused or declined did not happen and is none: neither side journals it, and a responder's held part that ends declined counts neither. A timeline event the device applied and a correction never count as its own: they stay.

Placing (`LateEntries::rebuild`): the device replays its records since the last placing, from the snapshot before them, in their order. Within a placed pause, its own events and ticks made in it, give or take a second (`LateEntries::margin_ms`), are left out. A placed timeline event goes before the first event or tick made at or after its time, with that game time, and a merged run of ticks (`C`) is split around it. Its own events made after the earliest entry's time are tried again, and dropped where they no longer apply; the rest must apply as before, a transaction's giving part too. If one does not, the device takes the latest entry `"now"` and tries again with the others. Several entries heard together are placed in one pass, by time.

- **When.** The device judges each time it learns of new entries of the timeline (`LocalPlay::late`), not at boot. While a transaction of its own is open it waits until the transaction ends.
- **The record.** It journals what it placed in one `U` record ([storage](storage.md#the-journal)), sets its state to the replay's, and snapshots. A restart replays the records again with the `U` where it is (`LateEntries::Sequence`), as does a full root, which has the same records: both reach the same state (`DeviceView::rebuild`, `RootViews`). To rebuild at boot, a full root first reads its journal once more for the devices that have a `U`; it does so only for a game with some late setting other than `"now"` (`RootPlay::late`; [only what a game uses](architecture.md#only-what-a-game-uses)). A partial root hears no records: placing is the device's alone.
- **What players saw** on screen meanwhile stays seen; only the state changes.
- **Taken now**: an entry older than the device's first record of the session that is still in its journal, as when the journal is reused under a full root; one heard while its journal is full; one heard before a power cut that came before its `U`.
- **Memory.** The records a device replays come into RAM, at most 64 KB (`LocalPlay::late_bytes`); beyond that it takes the entries `"now"`.

The build warns of `"atItsTimeIfAlone"` where a class's own events always involve others (`GAME1026`, `late-alone.ts`): a tick or a timer that does so makes almost every stretch count whole; a button, every stretch in which it is pressed; a class whose only events are `onEnter` and `onLeave` is named too. A neighborhood field that other classes read only in a transaction's message is named with the advice to make it `local`.

## Provisioning

A kind of pause, in which the organizer prepares the game: before it starts, or between its parts. Any game can go into it from a pause (`provision on`, `Device::provision`), and leaving it goes back to the pause (`provision off`). Both are entries of the timeline (`TimelineEntry::provision`, `TimelineEntry::provisioned`), so every device learns of them in order. It does not start from there: `start` is refused until provisioning ends.

- **No rules run**, as in a pause. The time stands too. A device takes no input, and makes no events.
- **The organizer sets values** freely, of a device, or of a card held to a host (`correct`, `Node::correct`). Under either root; under a full root also of devices in a plain pause. The root keeps each in its journal (`X`) and sends it, at most once a second, until it arrives. One that has not arrived when its phase ends is dropped. A device applies only a correction newer than the last it applied (`LocalPlay::correct`). So a full root sends a device's oldest pending correction until the device's record of it (`X`) comes back, then the next. A partial root hears no device's records: it sends all of a device's corrections of the phase folded into one (`Corrections`), with the newest one's number and the values of all, a later correction's value of a field replacing an earlier one's. Folded so, a device's corrections of one phase set at most 16 values under a partial root; one that would set more is refused.
- **A card held to a host** gets its class and first values, also before the first start. The host writes the organizer's values to it at once, and tells the root (`GuestFrame`). Nothing else happens in the visit.
- **Devices show what their render makes of it**: it reads [`game.provisioning`](screens.md#renderevent-api-ctx-dt), and the card on the reader as `game.guest`.

Under `corrections: "liveCorrections"` it is the same: a correction made in provisioning belongs to provisioning's phase, as under the default mode, and one made outside it is live ([corrections](full-root.md#corrections)).

## The clock

The root's clock goes with the register and its summaries, and devices follow it, to about a second. `GameClock` (`game_clock.hpp`). *Game time* is how long the session has been running, without its pauses.

A device takes the clock from the first register or summary it hears after each command. Then it follows the clock of the neighbor nearest the root: each summary says how many devices its clock came through, and a device follows only one nearer than itself. A clock that came through the air is late by the time its message took, so the latest sample of the last 30 s is the best. The device moves its clock toward that one by at most 100 ms a second (`Device::slew`), so that game time neither jumps nor steps back. A clock more than a second behind waits for the root's next command. A device whose own clock ran more than a second further than the root's keeps it, unsure, and passes it on as the latest it knows of, as the root may have restarted and resumed too early. After a minute it slews back, and is sure again within a second of the root's. The root's clock is never moved so.

Every device saves the time each 10 seconds. One that lost its power goes on from there, until it hears better.

A root that lost its power while the game ran pauses it (`Device::pause_after_restart`), as of the last time it saved, up to 10 seconds before the power went, and the game stays paused until the organizer starts it again ([troubleshooting](troubleshooting.md#the-game-paused-by-itself)). Should the timeline have no room even for that pause, the root stops input and stops with `StorageFull`, as with a full journal, until a new session. It asks its neighbors for the time. If nobody answers, it goes on 10 seconds after the latest time it knows, and moves ahead if it hears a later clock within a minute of its boot. Later, no other clock moves the root's.

A session can last 49 days: the clock counts milliseconds in 32 bits. A clock further ahead than that is wrong.

## Preparing devices

A device gets the setup and the game only from the root, one hop away (`Replicator`, `replicator.hpp`). Devices do not pass games or setups to each other. To set up a device, or to fix one, bring it near the root.

During play only the register spreads. It names the setup's number and the game, so a device that has both can play from one register.

A game of 64 KB takes about a minute and a half from the root to a device.

## Classes

A device picks its class itself (`Node::own_class`):

1. the class the organizer stored on it, if the game has it;
2. else the class of its row in the setup;
3. else the one its `class` command set.

Without any it is `unassigned` and waits.

The organizer may store a class on a device at any time, also while the game runs or is paused (`link` on the console, `Node::link`): any class with a screen for the device's type, other than a guest's or the game's (`linkable` in `setup_validation.hpp`, which `classes` on the console lists). Where the setup has a manual row for that class, the device takes its values (`Setup::linked_row`), unless a row of its own MAC, name or marker names that class. The root keeps it in its notes of the setup (`Notes`, `notes_id`), with each device's place and nickname. The device hears it from the root when it is in its reach, keeps it (`Node::on_link`, `Node::set_stored_class`), and starts its new class over: what it had of the old class is gone (see [changing a class](#changing-a-class)).

## Joining

1. The device has the setup and the game, and picks its class.
2. It checks that it can play it: that the class has a screen for its type, and that the values it needs are there.
3. It plays. Meanwhile it sends a join (`JoinFrame`) until the root answers: the first within 4 seconds, at random, so that devices that hear of a session together do not join together; then after 2 seconds, 4, 8 and so on up to every 60 seconds, each up to half as long again, at random.

A device without a class sends the same join, saying that it has none, so that the root lists it as waiting: the first within 4 seconds of its waiting, at random, then after 10 seconds, 20, 40 and every 60, each up to 4 seconds later, at random (`Node::Joiner`). It goes on so until the organizer gives it a class.
4. The root admits it (`Device::admit`) and answers (`LinkFrame::What::Joined`) with its class and, under a full root, its *owner number*: the place of its admission plus 2. The root gathers its answers for half a second and sends them together, up to 130 in one message. A device that the root admits again, with another class or another row of the setup, gets a new number.
5. The device keeps the answer with its register (`Register::admitted`). After a reboot it plays at once with the same class and row, without asking again. After a class change it asks again, and takes only an answer with a higher owner number than the one it had.

**A known limit.** Under a full root, a device that keeps its class while the number of its setup row changes is admitted as if it were new: it was linked by hand to the class it already had and then restarted, or the session's setup was stored anew with a row inserted before its own. The root's view of that device then stays empty for the rest of the session, as the root takes none of its records, while the device itself plays on. A new session, which starts every device over, gives the root a view that follows it again.

## Changing a class

A class change reaches a device as a link (`LinkFrame::What::Link`, `Unlink`), from the root, one hop away.

- **The root tells again.** Every 6 seconds (`Node::tell_again`), while its library holds the session's setup and game, it tells each device heard in the last 2 minutes whose latest admission is not the class in its notes, and each device whose join says it has a stored class (`JoinFrame::stored`) that its notes do not hold. A class stored under another setup is taken away so: the next setup's row counts. An answer to a join does not replace a link or an unlink on its way, and a link or an unlink replaces the device's answer on its way (`LinkSender::send`). A device told again the class it waits to join with asks again within 4 seconds.
- **The device starts over.** If the class it plays changes, its journal begins a new session holding the same register, without its own admissions, and the class it was told (`Device::begin_again`). Then the firmware stores the class for later sessions (`Node::on_link`). After a power cut between the two, the journal's class counts (`Device::relinked`). Its writes to shared values and the root's last answer about them go on into the new journal session: they are the game's, whatever the class. So do its requests to a partial root, which numbers them by device: those not acknowledged, or else the newest. The device numbers its requests on from them, so the root takes none of the new ones for a repeat. The newest, sent again, is a repeat, which the root acknowledges. If the class it plays stays the same, its journal only keeps the class it was told (`Device::relink`), and it joins again.
- **It joins as new.** Its join says that it started over (`JoinFrame::fresh`). The root admits it again, with a new owner number, also for the class it had before (A, then B, then A again; or none, then A again). A join that does not say so, of a device admitted with that class and row already, only gets the answer again.
- **Records name their owner number.** Its records go out with the owner number of its latest admission (`UplinkFrame::epoch`), and nothing goes out before it has one. The root files a record only under its view of that number, keeps the number in each `D` record, and acknowledges with it (`AckFrame::Acked::epoch`). A device whose records name an older number than its latest admission's is answered again (`Node::answer_stale`), once every 6 seconds.

A device that started over and loses the root's answer joins again, and is admitted once more: each lost answer costs one admission.


Why a device does not play is under `problem` in its [`status`](console.md#status):

- **`waiting for ...`**: the setup or the game has not arrived yet.
- **`joining`**: it waits for the root's answer.
- **`waiting for the root`**: nobody has answered for a minute or more, and it asks every 60 to 90 seconds. It goes on asking. Linked again to the same class by the root, it asks again within 4 seconds.
- **`unassigned`**: it waits for a class.
- **anything else**: its class cannot be played here, or an error stopped it.

## See

- [Radio](radio.md): the packets.
- [Storage](storage.md): what stays after a power cut.
- [Console](console.md): the commands.
