# Sessions

Which game is on, with which setup, whether it is paused, and what time it is. The root decides all of this; every device keeps it and passes it on, so it reaches those who never hear the root.

```
create <setup number>   # on the console of the root; the admin page does it for you
start
pause
```

## What there is

- **Game**: a *package*, which the [compiler](compiler.md) makes. It is named by the hash of what is in it.
- **Setup**: the game's values, and the values of devices and cards. It has a number from 1 to 65535 that the organizer chooses (`Setup::number`).
- **Session**: one time a setup is played, on one root. Its number, which only grows, is the root's register counter when it begins (`Register::session`).

Starting again is always a new session. An old session cannot be loaded again.

A setup stored under a number that is already used replaces the old one on the root (`Library::put`). A device that has a setup under that number keeps it and does not learn of the new one. To give it the new one, wipe it, or use a new number. This is a known limitation: the organizer must keep the numbers apart.

## The register

`RegisterPacket` (`session_control.hpp`): the session's number, the root, the game, the setup's number, the kind of root, the *timeline*, and a counter. Only the root changes it, and each time the counter goes up. The highest wins.

`Device` (`device.hpp`) holds it, writes it to the journal before anything else, and spreads it:

- **A command** goes out at once, through everybody.
- **Then** neighbors tell each other what they have: often when something is new, seldom when all agree, and at once to one who is behind. This is Trickle (`trickle.hpp`).

A new session throws away what was left of the old one.

The root also keeps the devices it admitted (`Register::admitted`) in its journal, each with its owner number. Another device keeps its own admissions there. These do not travel.

## The timeline

The list of all starts and pauses, and of the game's timeline events, in order, with their times. It is sent whole, so a device that was away learns all it missed.

It has room for 1407 bytes. When it is full the root refuses more of the game's events, and the game goes on; some room is kept for the organizer's pauses.

## Pausing

A new session is paused. While paused a device takes no input, no timers or ticks run, and meetings and cards do nothing. The root's own buttons work, and messages go round.

Every game can be paused. A device that has not heard of the pause plays on, and what it does counts. One that has not heard of the start ignores its buttons.

With `corrections: "liveCorrections"` the root drops such an event, judged by when the device made it, except one that only raises a `Flag` or adds to a `Sum` of the game: that counts.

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

The organizer may store a class on a device at any time, also while the game runs or is paused (`link` on the console, `Node::link`). The root keeps it in its notes of the setup (`Notes`, `notes_id`), with each device's place and nickname. The device hears it from the root when it is in its reach, keeps it (`Node::on_link`, `Node::set_stored_class`), and starts its new class over: what it had of the old class is gone (`Device::begin_again`).

## Joining

1. The device has the setup and the game, and picks its class.
2. It checks that it can play it: that the class has a screen for its type, and that the values it needs are there.
3. It plays. Meanwhile it sends a join (`JoinFrame`), every 2 seconds, and after a minute every 60 to 90, until the root answers.
4. The root admits it (`Device::admit`) and answers (`LinkFrame::What::Joined`) with its class and, under a full root, its *owner number*: the place of its admission plus 2. A device that the root admits again, with another class, gets a new number.
5. The device keeps the answer with its register (`Register::admitted`). After a reboot it plays at once with the same class, without asking again. After a class change it asks again.

In a game under Bayou histories (`corrections: "liveCorrections"`), a device plays only once it has its owner number.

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
