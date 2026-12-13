// Types of the bundles of setups.js, for Studio (docs/setups.md#bundles).
export interface BundleSetup {
  number: number;
  name: string;
  game: string;
  values?: string;
  devices?: string;
  cards?: string;
  prepared?: { name?: string; values?: string; devices?: string; cards?: string };
  icons?: string;
}
export declare const bundleFormat: "tet-bundle";
export declare const bundleVersion: number;
export declare function writeBundle(bundle: { game: Uint8Array; setups?: BundleSetup[] }): string;
export declare function isBundle(bytes: Uint8Array): boolean;
export declare function readBundle(source: string): { version: number; game: Uint8Array; setups: BundleSetup[] };
