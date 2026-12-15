// Playwright as the browser tests get it from scripts/browser-tests.mjs: the same, but a browser leaves a screenshot of each page
// still open in TET_BROWSER_SHOTS as it closes, which each test does last, whether it passed or failed. PLAYWRIGHT_MODULE names this
// file, and TET_PLAYWRIGHT the module it wraps.
import { join } from "node:path";
import { mkdir } from "node:fs/promises";

const real = await import(process.env.TET_PLAYWRIGHT);
let shots = 0;

async function shoot(browser) {
  await mkdir(process.env.TET_BROWSER_SHOTS, { recursive: true });

  for (const page of browser.contexts().flatMap(context => context.pages())) {
    const path = join(process.env.TET_BROWSER_SHOTS, `page-${process.pid}-${++shots}.png`);
    // One that hangs, or that shows nothing yet, has none.
    await page.screenshot({ path, timeout: 5000 }).catch(() => {});
  }
}

const shooting = kind => ({
  async launch(options) {
    const browser = await kind.launch(options), close = browser.close.bind(browser);

    browser.close = async (...args) => {
      await shoot(browser).catch(() => {});
      return close(...args);
    };
    return browser;
  },
});

export const chromium = shooting(real.chromium), firefox = shooting(real.firefox);
