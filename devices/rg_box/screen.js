/** Encode a native rg_box v1 screen. See screen.d.ts and tet/docs/rg-box.md. */
export function screen(view) {
  return JSON.stringify({ rg_box: 1, title: view.title, body: view.body, buttons: view.buttons, card: view.card, sound: view.sound, status: view.status, popup: view.popup });
}
