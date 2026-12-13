// The app's side of agents in the app (docs/tet.md#agents-in-the-app): the page asks `tet studio` for what an agent wants, one request
// at a time, and answers it. Only a page that `tet studio` opened, with its token, asks.
const headers = (token: string) => ({ Authorization: "Bearer " + token, "Content-Type": "application/json" });

/**
 * Takes each request of an agent from `tet studio`, and answers it with what `answer` gives or throws, for as long as the page is open and
 * the one that takes them.
 */
export function connectAgent(token: string, answer: (method: string, args: Record<string, unknown>) => Promise<unknown>) {
  // Of several pages, `tet studio` gives the requests to one, the first that asked, while it stays: it knows each by this. The tab keeps
  // it, so that the same page, reloaded, is known as itself and gets back the request it had not answered.
  const page = pageId();
  async function loop() {
    for (;;) {
      try {
        const reply = await fetch("/api/tet/agent/next", { method: "POST", headers: headers(token), body: JSON.stringify({ page }) });
        if (!reply.ok) throw new Error("tet studio answered " + reply.status);
        const request = await reply.json();
        if (!request?.id) continue;
        let body;
        try {
          body = { id: request.id, result: (await answer(String(request.method), request.args ?? {})) ?? null };
        } catch (e) {
          body = { id: request.id, error: e instanceof Error ? e.message : String(e) };
        }
        await fetch("/api/tet/agent/answer", { method: "POST", headers: headers(token), body: JSON.stringify(body) });
      } catch {
        // tet studio stopped or restarts: ask again later.
        await new Promise((done) => setTimeout(done, 2000));
      }
    }
  }
  void loop();
}

/** This tab's page id, kept in `sessionStorage` across reloads; a new one where nothing can be kept. */
function pageId() {
  const key = "tet-agent-page";
  try {
    const kept = sessionStorage.getItem(key);
    if (kept) return kept;
    const made = crypto.randomUUID();
    sessionStorage.setItem(key, made);
    return made;
  } catch {
    return crypto.randomUUID();
  }
}
