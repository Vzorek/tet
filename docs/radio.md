# Radio

Every message that devices send each other. They use ESP-NOW, on one channel, without encryption. A message is at most 1447 bytes, and all are sent to everyone in reach; *flooded* ones are passed on by whoever hears them.

Numbers are little endian. The tables say what is in a message; the bytes are in `radio/frames.hpp`, `partial/frames.hpp`, `shared/gossip.hpp`, `session_control.hpp` and `linking.hpp`.

## Who sends when

A device sends at most four messages a second (`airtime.hpp`), where a long one counts as one for each 250 bytes, and those it passes on do not count. What matters most goes first:

1. the root's commands
2. the root's acknowledgements
3. the register
4. values of the game
5. events and requests for the root, and joins
6. transactions
7. neighborhood values, and what is carried for others
8. corrections
9. games

Games get at least one message in four.

## How far

A flooded message travels so many hops as its number, the *TTL*, says: with 1 only the neighbors hear it and nobody passes it on, with 2 their neighbors too. Messages to neighbors only go with 1. While a game is on the TTL of the others starts at 10. Otherwise it is 3. It grows by 2, up to 16, when messages do not arrive, and falls by 1 each minute when they do (`radio/flood_ttl.hpp`). `ttl=` in `status` shows it.

## Games and sessions

| Message | Contains | Sent |
| --- | --- | --- |
| `'A'` offer | version, id, device type, whether it is a root, name, the objects it serves (only a root has any) | to neighbors, every 2 s |
| `'W'` want | what it wants, which pieces are missing | to the root, as a neighbor |
| `'K'` piece | of what, its size, the number, the bytes | by the root, to neighbors, when asked |
| `'R'` register | see [sessions](sessions.md#the-register) | flooded by the root, then to neighbors |
| `0xc3` join | session, id, class, setup row, whether a class is stored on it, whether it started over, device type, name | flooded |
| `0xcb` link | session, id, what: a class, none, blink, or joined with its class and owner number | joined: flooded by the root; the rest to neighbors |
| `0xcc` card | session, the card's id, class and label, the last correction written to it | flooded by its host |

Only the root gives out games and setups, to devices that hear it straight (`replicator.hpp`). Devices pass none on. A setup is fetched again when its hash is not the register's.

## Play

| Message | Contains | Sent |
| --- | --- | --- |
| `0xc0` state | session, sender, its class, the game's values, the sender's neighborhood values | to neighbors, as often as the game says and when a value changes |
| `0xc1` events | session, id, owner number, number of the first, then each with its length | flooded to the root |
| `0xc2` acknowledgement | session, then for up to 90 devices the id, owner number and last event that the root has | flooded by the root |
| `0xc5` offer | session, sender, its class, kind of transaction, to whom, its number, when it ends, data | to neighbors |
| `0xc6` answer | session, sender, and for each offer: yes, no or finished | to neighbors |

## With a full root

| Message | Contains | Sent |
| --- | --- | --- |
| `0xbc` published | session, then each owner's global values with its class | to neighbors |
| `0xc7` correction | session, device or card, number, phase (none for a live one), the event of a merge, then values or the merge's time and recorded values | flooded by the root, in its phase; a live one at any time |
| `0xc8` writes | session, then each change of a value of the game or of a device's own values that `all` reads | flooded once, then to neighbors who lack it |
| `0xc9` answer | one page of it: session, its number, page and count of pages, a hash of the whole answer, the values of the game on the first page, and which changes of each device are in them, with the device's values that `all` reads, on as many pages as they need | flooded by the root, then to neighbors |
| `0xca` digest | session, the last answer it has, the last change of each device, as many as one frame holds, the rest in later digests | to neighbors |

## Getting to the root

A device numbers its events and sends those the root has not acknowledged: at once, after 1 second, after 2, 4, and then every 8 (`radio/uplink.hpp`). It never gives up. In a running game with shared values they give way to those: they wait up to a minute, and are sent again after 5 seconds, then up to every 5 minutes.

With a full root, a device that does not hear the root also keeps other devices' events for up to ten minutes, and passes them on when it hears the root again (`bayou/relay.hpp`). It keeps them by each device's id and owner number, and drops them once the root's acknowledgement for that number covers them.

## Neighbors

A message heard straight from its sender has a strength, in dBm. A device's neighbors are those it heard lately; one is `touch` or `near` by how strong it is heard (`partial/neighborhood.hpp`). The numbers come from the game: see [distance](rules.md#distance).

## See

- [Architecture](architecture.md): what the messages are for.
- [Full root](full-root.md): values of the game.
- [Console](console.md): `peers` and `status` show what is heard.
