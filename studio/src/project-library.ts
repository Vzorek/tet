import { validateProject, type Project } from "./project";

export interface StoredProject {
  id: string;
  project: Project;
  createdAt: number;
  updatedAt: number;
  archived: boolean;
}
export interface ProjectSummary {
  id: string;
  name: string;
  createdAt: number;
  updatedAt: number;
  archived: boolean;
}
const DATABASE = "bricks-game-studio";
const RECORDS = "library";
const META = "library-meta";

function database(): Promise<IDBDatabase> {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(DATABASE, 2);
    let migrationError: unknown;
    let blocked = false;
    request.onupgradeneeded = () => {
      const db = request.result;
      const tx = request.transaction!;
      const records = db.createObjectStore(RECORDS, { keyPath: "id" });
      const meta = db.createObjectStore(META);
      if (!db.objectStoreNames.contains("projects")) {
        db.createObjectStore("projects");
        return;
      }
      const legacy = tx.objectStore("projects").get("current");
      legacy.onsuccess = () => {
        if (legacy.result === undefined) return;
        try {
          const record = makeRecord(validateProject(legacy.result));
          records.add(record);
          meta.put(record.id, "current");
        } catch (error) {
          migrationError = error;
          tx.abort();
        }
      };
    };
    request.onerror = () => reject(migrationError ?? request.error);
    request.onblocked = () => {
      blocked = true;
      reject(new Error("Close other Studio tabs to upgrade project storage"));
    };
    request.onsuccess = () => {
      const db = request.result;
      if (blocked) {
        db.close();
        return;
      }
      db.onversionchange = () => db.close();
      resolve(db);
    };
  });
}
function makeRecord(project: Project): StoredProject {
  const now = Date.now();
  return {
    id: crypto.randomUUID(),
    project,
    createdAt: now,
    updatedAt: now,
    archived: false,
  };
}
function checked(record: StoredProject | undefined): StoredProject {
  if (!record) throw new Error("Project does not exist");
  return { ...record, project: validateProject(record.project) };
}
async function transaction<T>(
  write: boolean,
  run: (
    records: IDBObjectStore,
    meta: IDBObjectStore,
    result: (value: T) => void,
    guard: (fn: () => void) => () => void,
  ) => void,
): Promise<T> {
  const db = await database();
  try {
    return await new Promise<T>((resolve, reject) => {
      const tx = db.transaction(
        [RECORDS, META],
        write ? "readwrite" : "readonly",
      );
      let value: T;
      let failure: unknown;
      const records = tx.objectStore(RECORDS),
        meta = tx.objectStore(META);
      // IDB event callbacks must abort on validation failures, not throw out of
      // the event handler and accidentally commit a partially completed change.
      const guard = (fn: () => void) => () => {
        try {
          fn();
        } catch (error) {
          failure = error;
          tx.abort();
        }
      };
      tx.oncomplete = () => resolve(value);
      tx.onerror = tx.onabort = () =>
        reject(failure ?? tx.error ?? new Error("Project operation aborted"));
      guard(() =>
        run(
          records,
          meta,
          (result) => {
            value = result;
          },
          guard,
        ),
      )();
    });
  } finally {
    db.close();
  }
}

/** Each save names its target explicitly; changing selection cannot redirect an old save. */
export function createProjectLibrary() {
  return {
    /** Explicit recovery only: preserve unreadable originals before selecting a replacement. */
    async recover(project: Project): Promise<StoredProject> {
      const copy = validateProject(structuredClone(project));
      const db = await new Promise<IDBDatabase>((resolve, reject) => {
        const request = indexedDB.open(DATABASE);
        let blocked = false;
        request.onupgradeneeded = () =>
          request.result.createObjectStore("projects");
        request.onblocked = () => {
          blocked = true;
          reject(
            new Error("Close other Studio tabs to recover project storage"),
          );
        };
        request.onerror = () => reject(request.error);
        request.onsuccess = () => {
          if (blocked) {
            request.result.close();
            return;
          }
          request.result.onversionchange = () => request.result.close();
          resolve(request.result);
        };
      });
      if (db.version >= 2) {
        db.close();
        return createProjectLibrary().create(copy);
      }
      try {
        await new Promise<void>((resolve, reject) => {
          const tx = db.transaction("projects", "readwrite");
          const store = tx.objectStore("projects");
          const original = store.get("current");
          let failure: unknown;
          original.onsuccess = () => {
            try {
              if (original.result !== undefined)
                store.add(original.result, "recovery/" + crypto.randomUUID());
              store.put(copy, "current");
            } catch (error) {
              failure = error;
              tx.abort();
            }
          };
          tx.oncomplete = () => resolve();
          tx.onerror = tx.onabort = () =>
            reject(
              failure ?? tx.error ?? new Error("Project recovery aborted"),
            );
        });
      } finally {
        db.close();
      }
      const recovered = await createProjectLibrary().current();
      if (!recovered)
        throw new Error("Recovered project could not be selected");
      return recovered;
    },
    current(): Promise<StoredProject | undefined> {
      return transaction(false, (records, meta, done, guard) => {
        const selection = meta.get("current");
        selection.onsuccess = guard(() => {
          if (!selection.result) {
            done(undefined);
            return;
          }
          const request = records.get(selection.result);
          request.onsuccess = guard(() => {
            const record = checked(request.result);
            done(record.archived ? undefined : record);
          });
        });
      });
    },
    list(options: { archived?: boolean } = {}): Promise<ProjectSummary[]> {
      return transaction(false, (records, _meta, done, guard) => {
        const request = records.getAll();
        request.onsuccess = guard(() =>
          done(
            (request.result as StoredProject[])
              .filter(
                (record) => record.archived === (options.archived ?? false),
              )
              .map(({ id, project, createdAt, updatedAt, archived }) => ({
                id,
                name: project.name,
                createdAt,
                updatedAt,
                archived,
              }))
              .sort(
                (a, b) =>
                  b.updatedAt - a.updatedAt || a.name.localeCompare(b.name),
              ),
          ),
        );
      });
    },
    create(project: Project): Promise<StoredProject> {
      const record = makeRecord(validateProject(structuredClone(project)));
      return transaction(true, (records, meta, done, guard) => {
        records.add(record);
        meta.put(record.id, "current");
        done(record);
      });
    },
    read(id: string): Promise<StoredProject> {
      return transaction(false, (records, _meta, done, guard) => {
        const request = records.get(id);
        request.onsuccess = guard(() => done(checked(request.result)));
      });
    },
    open(id: string): Promise<StoredProject> {
      return transaction(true, (records, meta, done, guard) => {
        const request = records.get(id);
        request.onsuccess = guard(() => {
          const record = checked(request.result);
          if (record.archived)
            throw new Error("Restore the archived project before opening it");
          meta.put(id, "current");
          done(record);
        });
      });
    },
    save(id: string, project: Project): Promise<void> {
      const copy = validateProject(structuredClone(project));
      return transaction(true, (records, _meta, done, guard) => {
        const request = records.get(id);
        request.onsuccess = guard(() => {
          const record = checked(request.result);
          if (record.archived)
            throw new Error("Cannot save an archived project");
          records.put({ ...record, project: copy, updatedAt: Date.now() });
          done();
        });
      });
    },
    duplicate(id: string, name?: string): Promise<StoredProject> {
      return transaction(true, (records, meta, done, guard) => {
        const request = records.get(id);
        request.onsuccess = guard(() => {
          const original = checked(request.result);
          const project = validateProject({
            ...original.project,
            name: name ?? `${original.project.name.slice(0, 95)} copy`,
          });
          const record = makeRecord(project);
          records.add(record);
          meta.put(record.id, "current");
          done(record);
        });
      });
    },
    archive(id: string): Promise<void> {
      return setArchived(id, true);
    },
    restore(id: string): Promise<void> {
      return setArchived(id, false);
    },
  };
}
function setArchived(id: string, archived: boolean): Promise<void> {
  return transaction(true, (records, meta, done, guard) => {
    const request = records.get(id);
    request.onsuccess = guard(() => {
      const record = checked(request.result);
      records.put({ ...record, archived, updatedAt: Date.now() });
      if (archived) {
        const selection = meta.get("current");
        selection.onsuccess = guard(() => {
          if (selection.result === id) meta.delete("current");
        });
      }
      done();
    });
  });
}
export type ProjectLibrary = ReturnType<typeof createProjectLibrary>;
