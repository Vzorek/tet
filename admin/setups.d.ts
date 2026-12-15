// Types of setups.js, for Studio: its bundles (docs/setups.md#bundles), a build's names, and a build's revision (docs/app.md#build-and-run).
export interface BundleSetup {
  number: number;
  name: string;
  game: string;
  values?: string;
  devices?: string;
  cards?: string;
  prepared?: { name?: string; values?: string; devices?: string; cards?: string };
  ready?: boolean;
  icons?: string;
  maps?: { name: string; type?: string; picture?: string }[];
  places?: { device: string; map: string; x: number; y: number }[];
}
export declare const bundleFormat: "tet-bundle";
export declare const bundleVersion: number;
export declare const bundleLimit: number;
export declare function bundleTooLarge(): Error & { code: string };
export declare function base64(bytes: Uint8Array): string;
export declare function bytesOf(value: string): Uint8Array;
export declare function readyFirst<T extends object>(setups: T[]): (T & { ready?: boolean })[];
export declare function writeBundle(bundle: { game: Uint8Array; setups?: BundleSetup[]; names?: string }): string;
/** A build's names table as the admin page takes it, '' without one (docs/admin.md#names). */
export declare function namesTable(game: Uint8Array, names: string): Promise<string>;
export declare function isBundle(bytes: Uint8Array): boolean;
export declare function readBundle(source: string): { version: number; game: Uint8Array; setups: BundleSetup[]; names: string };
export declare function withRevision(text: string, revision: number): string;
