/** A Worker, or an IsolatedWorker. */
interface AnyWorker {
  onmessage: ((event: MessageEvent) => any) | null;
  onerror: ((event: ErrorEvent) => any) | null;
  postMessage(data: unknown): void;
  terminate(): void;
}

export class WorkerClient {
  private seq = 0;
  private stopped?: Error;
  private calls = new Map<
    number,
    {
      resolve: (value: any) => void;
      reject: (reason: Error) => void;
      timer: ReturnType<typeof setTimeout>;
    }
  >();
  constructor(
    private worker: AnyWorker,
    private timeout = 120000,
  ) {
    worker.onmessage = ({ data }) => {
      const call = this.calls.get(data.id);
      if (!call) return;
      this.calls.delete(data.id);
      clearTimeout(call.timer);
      data.error
        ? call.reject(new Error(data.error))
        : call.resolve(data.result);
    };
    worker.onerror = (e) => this.dispose(new Error(e.message));
  }
  call<T = any>(method: string, args: unknown[] = []): Promise<T> {
    if (this.stopped) return Promise.reject(this.stopped);
    return new Promise((resolve, reject) => {
      const id = ++this.seq;
      const timer = setTimeout(
        () => this.dispose(new Error("Worker timed out; rebuild to restart.")),
        this.timeout,
      );
      this.calls.set(id, { resolve, reject, timer });
      try {
        this.worker.postMessage({ id, method, args });
      } catch (error) {
        this.dispose(error instanceof Error ? error : new Error(String(error)));
      }
    });
  }
  dispose(reason = new Error("Worker stopped")) {
    this.stopped = reason;
    this.worker.terminate();
    for (const c of this.calls.values()) {
      clearTimeout(c.timer);
      c.reject(reason);
    }
    this.calls.clear();
  }
}
