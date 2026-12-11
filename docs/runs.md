# Runs

Which game is on, who plays, whether it is paused, and what time it is. The root decides all of this; every device keeps it and passes it on, so it reaches those who never hear the root.

```
create <setup>   # on the console of the root; the admin page does it for you
start
pause
```

## What there is

- **Game**: a *package*, which the [compiler](compiler.md) makes.
- **Setup**: the game's values, and which device plays what.
- **Session**: one game with one setup, on one root.
- **Run**: one time it is played. Each has a number, which only grows.

Games, setups and sessions never change. A changed one is another one, named by the hash of what is in it.

## The register

`RegisterPacket` (`run_control.hpp`): the session, the run, the root, the *timeline*, and a counter. Only the root changes it, and each time the counter goes up. The highest wins.

The *members*, who plays what, travel in a packet of their own, with room for 180.

`Device` (`device.hpp`) holds both, writes them to the journal before anything else, and spreads them:

- **A command** goes out at once, through everybody.
- **Then** neighbors tell each other what they have: often when something is new, seldom when all agree, and at once to one who is behind. This is Trickle (`trickle.hpp`).

A new run throws away what was left of the old one.

## The timeline

The list of all starts and pauses, and of the game's timeline events, in order, with their times. It is sent whole, so a device that was away learns all it missed.

It has room for 1402 bytes. When it is full the root refuses more of the game's events, and the game goes on; some room is kept for the organizer's pauses.

## Pausing

A new run is paused. While paused a device takes no input, no timers or ticks run, and meetings and cards do nothing. The root's own buttons work, and messages go round.

A device that has not heard of the pause plays on, and what it does counts. One that has not heard of the start ignores its buttons.

## The clock

The root's clock goes with the register, and devices follow it, to about a second. `GameClock` (`game_clock.hpp`). *Game time* is how long the run has been running, without its pauses.

Every device saves the time each 10 seconds. One that lost its power goes on from there, until it hears better.

A root that lost its power pauses the game and asks its neighbors for the time. If nobody answers, it moves on from the latest time it knows: under a full root by 10 seconds, otherwise by 7 days.

The root's clock can count 49 days. A new run does not set it back.

## Joining

1. The device gets the session, its setup and the game from its neighbors.
2. It picks its class: the one the organizer gave it, else that of its row in the setup, else the one its `class` command set. Without any it is `unassigned` and waits.
3. It checks that it can play it: that the class has a screen for its type, and that the values it needs are there.
4. It sends a join, every 2 seconds, and after a minute every 60 to 90, until it finds itself among the members.

Why a device does not play is under `problem` in its [`status`](console.md#status):

- **`waiting for ...`**: the game has not arrived yet.
- **`joining`**: it asks to be let in.
- **`waiting for the root`**: nobody has answered for a minute. It goes on asking.
- **`unassigned`**: it waits for a class.
- **anything else**: its class cannot be played here, or an error stopped it.

## The organizer's links

Which class a device got by hand, and its place and nickname, are kept in the setup. So each change makes a new revision of the setup; a change of class of a device that has joined also makes a new run, and is refused once the game has begun.

## Giving out games

`Replicator` (`replicator.hpp`). Each device tells its neighbors what it has; one that lacks something it needs asks for it in pieces, and whoever has them sends them. A root also takes every game that it hears of and lacks.

A game of 64 KB takes about a minute and a half from one device to the next.

## See

- [Radio](radio.md): the packets.
- [Storage](storage.md): what stays after a power cut.
- [Console](console.md): the commands.
