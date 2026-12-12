// Chooses from Studio's menu bar as one does with the mouse: command(page, "File", "Open Example", "Snake").
export async function command(page, ...path) {
  const toggle = page.locator("#menu .studio-menu-toggle");
  if (await toggle.isVisible()) await toggle.click();
  const menu = page.locator(`#menu-${path[0].toLowerCase()}`);
  if ((await menu.getAttribute("aria-expanded")) !== "true") await menu.click();
  let within = menu.locator("xpath=..");
  for (const [index, name] of path.slice(1).entries()) {
    const item = within
      .locator(":scope > ul[role=menu] > li > [role^=menuitem]")
      .filter({ has: page.locator(".studio-menu-label", { hasText: new RegExp(`^(\\S+ )?${name}$`) }) });
    if (index === path.length - 2) await item.click();
    else {
      await item.click();
      await item.locator("xpath=../ul[@role='menu']").waitFor();
      within = item.locator("xpath=..");
    }
  }
}
