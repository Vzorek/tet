To set up Tet or make a game with it, follow [SETUP.md](SETUP.md) instead. This page is for those who
change Tet itself.

# How this repo keeps its knowledge

Three places, each with its own job:

| Where | What |
| --- | --- |
| [`docs/`](docs/README.md) | Reference: what it does and how it is used |
| The maintainers' decision log, outside this repo | Decisions and their reasons |
| Commit messages | What changed, and why |

## Docs

Each feature is described on one page of `docs/`, the single source of truth for its behaviour (for
example, `docs/radio.md`). [docs/README.md](docs/README.md) lists them. `ts/test/docs.test.ts` checks
that links, and names of pages in code, lead somewhere.

Write them like a manual page: what it does and how it is used, in the present tense, naming the
code it lives in. No reasons, quotes, dates or history.

Before changing a feature, read its doc. Where doc and code disagree, find out which is right and
fix the other in the same change. Add a doc and its index entry when introducing a feature. Keep
READMEs as entry points and usage examples, linking to the docs.

## Decisions

When the person you work for decides something:

1. Write down what you understood: the decision and its reason, in one to three sentences of your
   own.
2. Show them that text and ask if it is right. Correct it until they approve it.
3. Store the approved text, instead of their words, in the maintainers' decision log. It is private and not part of this
   repo; if you cannot reach it, put the approved text in the commit message or the pull request instead.

What they have not approved is not a decision. Mark a missing reason as unknown.

This repo is public: it quotes nobody and says nothing of who decided.

## Commits

The commit message goes on saying why. Write it as prose:

- what changed, as behaviour a user would notice;
- why: the problem, the decision, the trade-off;
- the evidence: tests run, benchmark or measurement results, and anything
  known still broken or untested;
- the version, when it changes.

Commit each doc with the code it describes.

Tet was once part of the bricks monorepo. A commit hash or message that names something this repo
lacks is about bricks or about the decision log; changes to bricks' components are committed in bricks.

## Done

A change is done when the code, its tests, its doc and its commit message all tell the same story.
