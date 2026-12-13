// Types of setups.js, for Studio: its bundles (docs/setups.md#bundles), and a build's revision (docs/app.md#build-and-run).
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
export declare function withRevision(text: string, revision: number): string;
