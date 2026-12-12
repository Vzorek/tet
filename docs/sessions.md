# Sessions

Which game is on, with which setup, whether it is paused, and what time it is. The root decides all of this; every device keeps it and passes it on, so it reaches those who never hear the root.

```
create <setup number>   # on the console of the root; the admin page does it for you
start
pause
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

A setup stored on the root anew under the session's number changes the hash in the register (`Device::rehash`). A device whose copy has another hash plays on with it and shows a warning (`Node::warning`, and `warning()` of the hardware when it has one) until it is beside the root again. Then it fetches the root's copy (`Replicator::Required`: a setup is stored only with the hash asked for), and the session loads again from its journal. If the new copy gives it another class, it starts that class over. A device whose copy under the number is of another game does not play it: it waits for the root's copy. One root per area is assumed: a device takes pieces from any root it hears.

`Device` (`device.hpp`) holds it, writes it to the journal before anything else, and spreads it:

- **A command** goes out at once, through everybody.
- **Then** neighbors tell each other what they have: often when something is new, seldom when all agree, and at once to one who is behind. This is Trickle (`trickle.hpp`).

A new session throws away what was left of the old one.

The root also keeps the devices it admitted (`Register::admitted`) in its journal, each with its owner number, one record each: there is no limit to them but the journal. Another device keeps its own admissions there, and the class the root linked it to in this session. These do not travel.

## The timeline

The list of all starts and pauses, of the begins and ends of [provisioning](#provisioning), and of the game's timeline events, in order, with their times (`Timeline`, `TimelineEntry`). It is sent whole, so a device that was away learns all it missed.

It has room for 1399 bytes. When it is full the root refuses more of the game's events, and the game goes on; some room is kept for the organizer's pauses. Provisioning begins only if there is room for its end and a start after it.

Each start, pause, begin and end of provisioning begins a new *phase* (`Timeline::phase`). A correction belongs to the phase it was made in.

## Pausing

A new session is paused. While paused a device takes no input, no timers or ticks run, and meetings and cards do nothing. The root's own buttons work, and messages go round.

Every game can be paused. A device that has not heard of the pause plays on, and what it does counts. One that has not heard of the start ignores its buttons.

With `corrections: "liveCorrections"` the root drops such an event, judged by when the device made it, except one that only raises a `Flag` or adds to a `Sum` of the game: that counts.

## Provisioning

A kind of pause, in which the organizer prepares the game: before it starts, or between its parts. Any game can go into it from a pause (`provision on`, `Device::provision`), and leaving it goes back to the pause (`provision off`). Both are entries of the timeline (`TimelineEntry::provision`, `TimelineEntry::provisioned`), so every device learns of them in order. It does not start from there: `start` is refused until provisioning ends.

- **No rules run**, as in a pause. The time stands too. A device takes no input, and makes no events.
- **The organizer sets values** freely, of a device, or of a card held to a host (`correct`, `Node::correct`). Under either root; under a full root also of devices in a plain pause. The root keeps each in its journal (`X`) and sends it until it arrives. One that has not arrived when its phase ends is dropped.
- **A card held to a host** gets its class and first values, also before the first start. The host writes the organizer's values to it at once, and tells the root (`GuestFrame`). Nothing else happens in the visit.
- **Devices show another screen**: the device adapter's [`provisioning`](screens.md#provisioningnow-reason), else the word *Provisioning* and the card on the reader.

Under `corrections: "liveCorrections"` there is the screen only: the root sets no values.

## The clock

The root's clock goes with the register, and devices follow it, to about a second. `GameClock` (`game_clock.hpp`). *Game time* is how long the session has been running, without its pauses.

Every device saves the time each 10 seconds. One that lost its power goes on from there, until it hears better.

A root that lost its power pauses the game and asks its neighbors for the time. If nobody answers, it goes on 10 seconds after the latest time it knows, and moves ahead once it hears a later clock.

A session can last 49 days.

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

The organizer may store a class on a device at any time, also while the game runs or is paused (`link` on the console, `Node::link`). The root keeps it in its notes of the setup (`Notes`, `notes_id`), with each device's place and nickname. The device hears it from the root when it is in its reach, keeps it (`Node::on_link`, `Node::set_stored_class`), and starts its new class over: what it had of the old class is gone (see [changing a class](#changing-a-class)).

## Joining

1. The device has the setup and the game, and picks its class.
2. It checks that it can play it: that the class has a screen for its type, and that the values it needs are there.
3. It plays. Meanwhile it sends a join (`JoinFrame`), every 2 seconds, and after a minute every 60 to 90, until the root answers.
4. The root admits it (`Device::admit`) and answers (`LinkFrame::What::Joined`) with its class and, under a full root, its *owner number*: the place of its admission plus 2. A device that the root admits again, with another class, gets a new number.
5. The device keeps the answer with its register (`Register::admitted`). After a reboot it plays at once with the same class, without asking again. After a class change it asks again, and takes only an answer with a higher owner number than the one it had.

## Changing a class

A class change reaches a device as a link (`LinkFrame::What::Link`, `Unlink`), from the root, one hop away.

- **The root tells again.** Every 6 seconds (`Node::tell_again`) it tells each device heard in the last 2 minutes whose latest admission is not the class in its notes, and each device whose join says it has a stored class (`JoinFrame::stored`) that its notes do not hold. A class stored under another setup is taken away so: the next setup's row counts. An answer to a join does not replace a link or an unlink on its way (`LinkSender::send`).
- **The device starts over.** If the class it plays changes, its journal begins a new session holding the same register, without its own admissions, and the class it was told (`Device::begin_again`). Then the firmware stores the class for later sessions (`Node::on_link`). After a power cut between the two, the journal's class counts (`Device::relinked`). Its writes to shared values and the root's last answer about them go on into the new journal session: they are the game's, whatever the class. If the class it plays stays the same, its journal only keeps the class it was told (`Device::relink`), and it joins again.
- **It joins as new.** Its join says that it started over (`JoinFrame::fresh`). The root admits it again, with a new owner number, also for the class it had before (A, then B, then A again; or none, then A again). A join that does not say so, of a device admitted with that class already, only gets the answer again.
- **Records name their owner number.** Its records go out with the owner number of its latest admission (`UplinkFrame::epoch`), and nothing goes out before it has one. The root files a record only under its view of that number, keeps the number in each `D` record, and acknowledges with it (`AckFrame::Acked::epoch`). A device whose records name an older number than its latest admission's is answered again (`Node::answer_stale`), once every 6 seconds.

A device that started over and loses the root's answer joins again, and is admitted once more: each lost answer costs one admission.


Why a device does not play is under `problem` in its [`status`](console.md#status):

- **`waiting for ...`**: the setup or the game has not arrived yet.
- **`joining`**: it waits for the root's answer.
- **`waiting for the root`**: nobody has answered for a minute. It goes on asking.
- **`unassigned`**: it waits for a class.
- **anything else**: its class cannot be played here, or an error stopped it.

## See

- [Radio](radio.md): the packets.
- [Storage](storage.md): what stays after a power cut.
- [Console](console.md): the commands.
