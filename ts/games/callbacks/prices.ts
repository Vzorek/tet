// Library code the callbacks of ../callbacks/game.ts use: the build bundles what a callback imports into its class's
// logic (tet/docs/callback-handlers.md#library-code).
export const PRICES = [5, 8, 13];

/** The price of one `item`. */
export function price(item: number): number {
  return PRICES[item % PRICES.length];
}

/** The tax on `amount`: a tenth, rounded up. */
export function tax(amount: number): number {
  return Math.ceil(amount / 10);
}
