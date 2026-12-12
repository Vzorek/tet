# Full root

What the root does in a game with a full root: it collects what every device did, orders it, and tells the organizer what does not fit. For what this means in a game, see [State](state.md).

Most of it is in `include/bricks/tet/partial/` (`RootPlay`, `RootViews`) and `shared/` (`Order`, `Held`, `Gossip`).

## Copies of devices

Each device sends the root the records of its [journal](storage.md#the-journal) that say what it did. The root writes each to its own journal (`D`), acknowledges it, and replays it on its copy of that device (`partial/device_view.hpp`). The copy is what the admin page shows, and from it the root publishes the device's `global` values.

The root does not judge an event. A device's own state has one writer, the device, so there is nothing to put right.

Each copy is of one admission: the device's class and its *owner number*, the place of its admission plus 2 ([sessions](sessions.md#changing-a-class)). A device whose class changes is admitted again and starts over, and the root makes a new copy. Records name the owner number they were made under (`UplinkFrame::epoch`), and so does each `D` record. The root files a record only in the copy of that number, live and when it boots, so records of an old class never reach the new copy, and the root needs no record of its own to say where a class begins.

A record that does not replay marks the device *broken*: the root stores what it sends but follows it no more. The admin page says it lost track of it.

## Shared values

Many devices change a [value of the game](state.md#values-of-the-game), and all see one result:

1. A device's event makes a *write*: which value, how it changes, when. The device counts it on top of what it knows and shows it.
2. The write is flooded. Others count it too.
3. The root puts it in its place, by when it happened, and works out the values (`shared/order.hpp`). It keeps the whole session, and the values at each minute, so that a write that comes hours late goes in its right place.
4. The root's *answer* gives the values, and how many writes of each device are in them. An answer that does not fit its frame is not sent, and the root tries again a second later (`Gossip::own_answer`); one that never fits, at about 100 devices with values of devices, is not sent at all, and nothing warns yet.
5. Each device takes the answer, and counts on top only the writes it does not contain.

A device that misses answers shows the last one and the writes it has heard of. The next answer or a neighbor sets it right.

NOTE: order is as good as the devices' clocks: within a second or so.

An event happens after every write its device has heard, so that the root puts it after them too: at most a second after the device's own clock says.

## Values of devices

A class that [`all`](state.md#other-devices) reads has its devices write the numbers in its `global` state as shared values are written: all of them as the device joins, then each change, beside its event's changes of values of the game. The root keeps each device's values at each moment, as it keeps values of the game. Its answer gives each device's last values beside its counter.

A device works out a count from the root's answer and the writes it holds on top. The root works it out at the moment a test is at.

The build lays these values out, and the runtime checks the table as the game's code registers it (`JsGame`, `field(…, 4)` and `field(…, 5)`): a class's fields together, each from 0 to at most 2^31 − 1, in at most 4 bytes of the answer, and every count reading fields of its own class. A package that breaks this does not load.

The table of writes and tests is reserved when the session starts: 390,000 entries (`shared::Order`), 16 bytes each. One write a device every 30 seconds, with one test each, fills half of it in 8 hours at 100 devices. A full table counts what comes, last, and tests nothing any more: once full, also a smaller write that would still fit counts last, and no test is added, so the values counted while full are never computed again without them. The `warning` of `status` on the [console](console.md) says so.

## Conflicts

An event may have tests of these values, or of counts of devices, and its `merge`. When a late write changes what they were, the root tests each event again, at its place in the order.

If one no longer holds, that is a [conflict](state.md#conflicts). Depending on the `application`, the root puts the merge in its place, or asks. A merge changes values of the game only; the device's own state stays as it was, and so do the own values that the event wrote for `all`: the root still counts them (`Order::happen`).

The admin page shows them; so does `conflicts` on the [console](console.md). What the organizer decides is a record too, so a root that loses its power keeps it.

## Invariants

At most once a second the root checks the game's [invariants](rules.md#invariants) on its copies. One that fails twice in a row is a warning. It stops nothing.

## Corrections

While the game is paused, after its first start, `correct` on the console sets values of a device. The root floods the correction each second until the device's record of it (`X`) comes back. What has not arrived when the game goes on is dropped.

This is the only way to change a device's own state but by the game's rules.

## Publishing

`global` values go from the root from neighbor to neighbor, and again to those who missed them (`radio/publication_traffic.hpp`). A device sees the latest it heard.

## Always

A game with `corrections: "liveCorrections"` works otherwise; it is played by `FullSession` and the code in `bayou/`.

Each device has a history of its events, apart from the others', under its *owner number*: the root has 1. When a device joins, the root admits it and answers with its number, the place of its admission plus 2 (`LinkFrame::What::Joined`); the device plays once it has it, and keeps it across reboots. A device whose class changes is admitted again and gets a new number, under which its new history starts. Published values name each owner's class (`PublicationTraffic`). The root gets all, decides the order in each, and runs each event again. If its condition no longer holds, its `merge` runs in its place, and the device takes back what it had shown.

There are no transactions, invariants, views on the admin page, or corrections.

## See

- [State](state.md): groups, conditions and merges in a game.
- [Radio](radio.md#with-a-full-root): the messages.
- [Storage](storage.md): the records.
