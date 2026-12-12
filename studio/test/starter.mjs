// Studio opens on GhostBuster; a test that wants the small starter game makes a project of it.
import { command } from "./menu.mjs";
export async function openStarter(page, name = "Discovery trail") {
  await page.locator("#files [role=treeitem]").first().waitFor();
  await command(page, "File", "New project…");
  await page.locator("#new-project-name").fill(name);
  await page.locator("#new-project-form").getByRole("button").click();
  await page.waitForFunction(name => document.querySelector("#project-name").textContent === name, name);
  await page.locator("#projects-dialog").waitFor({ state: "hidden" });
  await page.waitForFunction(() => !document.querySelector("#build").disabled);
}
