// Studio opens on GhostBuster; a test that wants the small starter game makes a project of it.
export async function openStarter(page, name = "Discovery trail") {
  await page.locator("#files [role=treeitem]").first().waitFor();
  await page.locator("#show-projects").click();
  await page.locator("#new-project-name").fill(name);
  await page.locator("#new-project-form").getByRole("button").click();
  await page.waitForFunction(name => document.querySelector("#project-name").textContent === name, name);
  await page.locator("#projects-dialog").waitFor({ state: "hidden" });
  await page.waitForFunction(() => !document.querySelector("#build").disabled);
}
