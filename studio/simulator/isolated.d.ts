/** Like a Worker, of a classic script's text, that reaches neither the network nor this page's origin. */
export class IsolatedWorker {
  onmessage: ((event: any) => void) | null;
  onerror: ((event: any) => void) | null;
  constructor(script: string);
  postMessage(data: unknown): void;
  terminate(): void;
}
