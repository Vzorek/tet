// Shows a simulated game over the editor: the admin's page with simulated players (tet/docs/simulator.md).
import type { buttonsOf } from "../simulator/game.js";

export interface PlayedGame {
  name: string;
  hex: string;
  names: string;
  buttons: ReturnType<typeof buttonsOf>;
  scenario: unknown;
  players: string;
  lines: number[];
}

/** Returns, once the organizer goes back to the editor, what kept it from being played, or "". */
export function playGame(game: PlayedGame): Promise<string> {
  const frame = document.createElement("iframe");
  frame.id = "played";
  frame.title = game.name;
  frame.src = new URL(
    "simulator/index.html?mode=service",
    new URL(import.meta.env.BASE_URL, location.href),
  ).href;

  return new Promise((resolve) => {
    function hear({ data, origin, source }: MessageEvent) {
      if (origin !== location.origin || source !== frame.contentWindow) return;

      if (data?.type === "tet-simulator-ready")
        frame.contentWindow!.postMessage(
          {
            type: "tet-simulated-game",
            game,
          },
          location.origin,
        );

      if (data?.type === "tet-simulator-again")
        frame.contentWindow!.location.reload();

      if (["tet-simulator-back", "tet-simulator-failed"].includes(data?.type)) {
        removeEventListener("message", hear);
        frame.remove();
        resolve(data.message ?? "");
      }
    }

    addEventListener("message", hear);
    document.body.append(frame);
    frame.focus();
  });
}
