// Code from a project runs here: it can compute and answer, and reach neither the network nor anything this page's
// origin stores or may command (tet/docs/simulator.md#why). The frame has an origin of its own, and the worker in it
// keeps that and the frame's policy.
const policy = "default-src 'none'; script-src 'unsafe-inline' 'unsafe-eval' blob: data:; worker-src blob:";
const page = `<!doctype html><meta http-equiv="Content-Security-Policy" content="${policy}"><script>
let worker;
onmessage = ({ data, source }) => {
  if (source !== parent) return;
  if (worker) return worker.postMessage(data);
  worker = new Worker(URL.createObjectURL(new Blob([data], { type: "text/javascript" })));
  worker.onmessage = ({ data }) => parent.postMessage({ message: data }, "*");
  worker.onerror = ({ message }) => parent.postMessage({ error: message || "the worker stopped" }, "*");
};
parent.postMessage({ ready: true }, "*");
</script>`;

/** Like a Worker, of a classic script's text. */
export class IsolatedWorker {
  onmessage = null;
  onerror = null;

  constructor(script) {
    this.waiting = [script];
    this.frame = document.createElement("iframe");
    this.frame.hidden = true;
    this.frame.sandbox = "allow-scripts";
    this.frame.allow = "cross-origin-isolated"; // The compiler's solver shares memory between its threads.
    this.frame.srcdoc = page;
    this.hear = ({ data, source }) => {
      if (source !== this.frame.contentWindow)
        return;

      if (data.ready) {
        for (const item of this.waiting.splice(0))
          source.postMessage(item, "*");

        this.waiting = null;
      } else if ("error" in data) {
        this.onerror?.({ message: String(data.error) });
      } else {
        this.onmessage?.({ data: data.message });
      }
    };
    addEventListener("message", this.hear);
    document.body.append(this.frame);
  }

  postMessage(data) {
    if (this.waiting)
      this.waiting.push(data);
    else
      this.frame.contentWindow?.postMessage(data, "*");
  }

  terminate() {
    removeEventListener("message", this.hear);
    this.frame.remove();
  }
}
