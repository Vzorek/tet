export interface Streams {
  readable: ReadableStream<Uint8Array>;
  writable: WritableStream<Uint8Array>;
  close(): Promise<unknown>;
}
export interface RootLink {
  execute(form: string, signal?: AbortSignal): Promise<{ status: number; body: any }>;
  close(): Promise<void>;
}
export function openSerial(port: unknown): Promise<Streams>;
export function rootOver(create: (options: object) => Promise<any>, open: () => Promise<Streams>, log?: (line: string) => void, same?: () => boolean): Promise<RootLink>;
