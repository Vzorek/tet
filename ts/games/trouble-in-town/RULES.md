# Trouble in Town: the rules

The rules of Trouble in Town, and nothing about how Tet runs them. How the game maps them is in the
[README](README.md#mapping).

**Source:** the game's description in the thesis on Tet, its sections on Trouble in Town and on the requirements the
example games place on the system. Where the description leaves a detail open, the choice made here is listed under
[Open](#open), each a guess.

## The town

- The playing area is a fictional **town** under a dictatorial rule.
- **Stations** stand scattered around the town. Teams complete **tasks** at them.
- A **board** stands in the town's square.
- **Surveillance stations** are special stations of the government.
- The **organisers** run the game.

## Score

- Each completed task adds to the score of the team that completed it.
- A team's score only increases.
- The board in the square shows every team's score.
- A station adds to the score also when it cannot reach the board or any other station. When they meet again, every
  task counts once: none is lost, none counts twice. The order in which tasks were completed does not change the score.

## Disasters and weather

- The town is beset by recurring **disasters and weather events**.
- They come at intervals known only to the organisers, and only the organisers trigger them.
- Each lasts for a while, then ends.
- They affect how stations behave. For example, an event stops a station's production of resources while it lasts.
- A station knows which conditions are in effect now, also one that was out of reach when they began or ended.
- A station that was out of reach when an event began, and so went on producing during it, discards what it produced
  during the event once it learns of the event.

## The alarm

- The government's suspicion is one **alarm level**, common to the whole town.
- Completing a **noisy** task raises it.
- Disabling a surveillance station lowers it.
- The alarm cannot fall below zero: disabling a surveillance station while the alarm is at zero has no effect.
- Every station shows the alarm, so that the players can judge how much attention their activities have attracted.
- Any station may change the alarm and read it. What a change does depends on the alarm's value then, so two changes
  made out of reach of each other may combine ambiguously, after the players saw and acted on each.

## Open

Guesses where the description is silent; each is a small choice, made so that it is easy to change.

1. **The setup names the teams.** The description does not say how many teams play: from 2 to 16, as the setup
   gives.
2. **A task is worth one point.** The description does not say how much a task adds.
3. **A task is a button.** The stations' tasks are not described; completing one is pressing a button at the station.
   Each station is for one team, whose task its button completes.
4. **Noise is the station's.** Which tasks are noisy is not said. Each station is quiet or noisy, and a task at a noisy
   station raises the alarm by the station's noise, the same for every task there.
5. **Disabling a surveillance station lowers the alarm by one**, and can be done again and again: the description does
   not say whether a disabled station stays disabled.
6. **The alarm has no top and no consequence.** It is only shown, as the description says nothing of what a high alarm
   does. A top is needed to store it: 1000.
7. **Districts.** Which stations an event affects is not said. Each station is in one of two districts, north and
   south, and an event strikes one district. Disasters and weather events are one mechanism; nothing tells them apart.
8. **What an event does: production stops.** The description's one example of an effect is that production stops,
   so that is the only effect: tasks can still be completed during an event.
9. **Production.** What stations produce, and what for, is not said. Each ordinary station produces one unit of
   supplies every ten seconds, which it only shows.
10. **How long an event lasts.** The description does not say. Every event lasts as long, a setting of the game, unless
    the organisers end it sooner. Two events never overlap in one district: while one is on there, no other begins
    there.
11. **Ambiguous alarm changes count in the order they happened.** The description names the ambiguity and does not
    settle it. Changes made out of reach count in the order of the time they were made, and the alarm stops at zero at
    each: a disabling that a station made at zero, before it heard of a noisy task completed earlier elsewhere, counts
    after all.
12. **A surveillance station is only that.** Teams complete no tasks at it and it produces nothing; disabling it is
    its one action, a button as a task is.
