// Studio's menu bar, as a desktop editor has it (docs/tutorial.md#studio): File, Edit, Build, View, Help.
// Below a narrow width it folds into one ☰ button. Keyboard: F10 or Alt+<first letter> opens it, arrows
// move, Enter or Space chooses, Escape steps back; a click outside closes it.

export interface MenuItem {
  label: string;
  /** The element's id, for those who look for it. */
  id?: string;
  /** Shown before the label. */
  icon?: string;
  /** What pointing at it says. */
  title?: string;
  /** Shown at the right, and pressed anywhere in Studio unless `editorKeys`. */
  shortcut?: string;
  /** The shortcut is the editor's own: shown only. */
  editorKeys?: boolean;
  data?: Record<string, string>;
  run?: () => void;
  enabled?: () => boolean;
  visible?: () => boolean;
  /** Makes it a check box. */
  checked?: () => boolean;
  /** A link, opened beside Studio. */
  href?: string;
  /** Its own menu: fixed, or made each time the menu above it opens. */
  submenu?: MenuEntry[] | (() => Promise<MenuEntry[]>);
}
export type MenuEntry = MenuItem | "separator";
export interface Menu {
  label: string;
  items: MenuEntry[];
}

const mac = /Mac|iP(hone|ad)/.test(navigator.platform);
/** "Ctrl+Shift+S" as this computer writes it. */
function shown(shortcut: string) {
  return mac ? shortcut.replace("Ctrl+", "⌘").replace("Shift+", "⇧") : shortcut;
}
function matches(shortcut: string, e: KeyboardEvent) {
  const parts = shortcut.split("+");
  const key = parts.pop()!.toLowerCase();
  return (
    e.key.toLowerCase() === key &&
    parts.includes("Ctrl") === (e.ctrlKey || e.metaKey) &&
    parts.includes("Shift") === e.shiftKey &&
    parts.includes("Alt") === e.altKey
  );
}

interface Built {
  item: MenuItem;
  element: HTMLButtonElement | HTMLAnchorElement;
}

/** `words`: a label in the language shown, from its English one, as each refresh puts it. */
export function mountMenuBar(nav: HTMLElement, menus: Menu[], words: (label: string) => string = (label) => label) {
  const toggle = document.createElement("button");
  toggle.className = "studio-menu-toggle";
  toggle.textContent = "☰";
  toggle.setAttribute("aria-label", "Menu");
  toggle.setAttribute("aria-haspopup", "menu");
  toggle.setAttribute("aria-expanded", "false");
  const bar = document.createElement("ul");
  bar.className = "studio-menubar";
  bar.id = "studio-menubar";
  bar.setAttribute("role", "menubar");
  bar.setAttribute("aria-label", "Studio");
  toggle.setAttribute("aria-controls", bar.id);
  nav.replaceChildren(toggle, bar);

  const narrow = matchMedia("(max-width: 720px)");
  const built: Built[] = [];
  const dynamic = new Map<HTMLElement, () => Promise<MenuEntry[]>>();
  /** Made submenus with nothing in them, whose item is then off. */
  const empty = new Set<HTMLElement>();
  /** Where the keyboard was before the menu took it. */
  let returnTo: HTMLElement | null = null;

  function entries(list: MenuEntry[], into: HTMLUListElement) {
    for (let i = built.length - 1; i >= 0; i--)
      if (into.contains(built[i].element)) built.splice(i, 1);
    into.replaceChildren();
    for (const entry of list) {
      const li = document.createElement("li");
      if (entry === "separator") {
        li.setAttribute("role", "separator");
        into.append(li);
        continue;
      }
      li.setAttribute("role", "none");
      const element = entry.href
        ? Object.assign(document.createElement("a"), {
            href: entry.href,
            target: "_blank",
            rel: "noopener",
          })
        : document.createElement("button");
      element.setAttribute(
        "role",
        entry.checked ? "menuitemcheckbox" : "menuitem",
      );
      element.tabIndex = -1;
      if (entry.id) element.id = entry.id;
      if (entry.title) element.title = entry.title;
      for (const [key, value] of Object.entries(entry.data ?? {}))
        element.dataset[key] = value;
      const check = document.createElement("span");
      check.className = "studio-menu-check";
      check.setAttribute("aria-hidden", "true");
      const label = document.createElement("span");
      label.className = "studio-menu-label";
      label.textContent = (entry.icon ? entry.icon + " " : "") + entry.label;
      element.append(check, label);
      if (entry.shortcut) {
        const keys = document.createElement("kbd");
        keys.textContent = shown(entry.shortcut);
        element.append(keys);
        element.setAttribute("aria-keyshortcuts", entry.shortcut.replace("Ctrl", "Control"));
      }
      li.append(element);
      if (entry.submenu) {
        element.setAttribute("aria-haspopup", "menu");
        element.setAttribute("aria-expanded", "false");
        const arrow = document.createElement("span");
        arrow.className = "studio-menu-arrow";
        arrow.setAttribute("aria-hidden", "true");
        arrow.textContent = "▸";
        element.append(arrow);
        const sub = submenu(li, entry.label);
        if (Array.isArray(entry.submenu)) entries(entry.submenu, sub);
        else dynamic.set(element, entry.submenu);
      }
      built.push({ item: entry, element });
      into.append(li);
    }
  }
  function submenu(li: HTMLLIElement, label: string) {
    const ul = document.createElement("ul");
    ul.setAttribute("role", "menu");
    ul.setAttribute("aria-label", label);
    ul.hidden = true;
    li.append(ul);
    return ul;
  }
  const tops = menus.map((menu, index) => {
    const li = document.createElement("li");
    li.setAttribute("role", "none");
    const top = document.createElement("button");
    top.className = "studio-menubar-item";
    top.id = "menu-" + menu.label.toLowerCase();
    top.textContent = menu.label;
    top.setAttribute("role", "menuitem");
    top.setAttribute("aria-haspopup", "menu");
    top.setAttribute("aria-expanded", "false");
    // Its letter is the English label's, whatever the language shown.
    top.setAttribute("aria-keyshortcuts", "Alt+" + menu.label[0]);
    top.dataset.key = menu.label[0].toLowerCase();
    top.dataset.label = menu.label;
    top.tabIndex = index ? -1 : 0;
    li.append(top);
    entries(menu.items, submenu(li, menu.label));
    bar.append(li);
    return top;
  });

  const menuOf = (trigger: HTMLElement) =>
    trigger.parentElement!.querySelector<HTMLUListElement>(":scope > ul")!;
  const itemsOf = (menu: HTMLElement) =>
    [
      ...menu.querySelectorAll<HTMLElement>(
        ":scope > li > [role^=menuitem]",
      ),
    ].filter(
      (e) =>
        !(e as HTMLButtonElement).disabled && !e.parentElement!.hidden,
    );
  const triggerOf = (item: HTMLElement) =>
    item.closest("ul")!.parentElement!.querySelector<HTMLElement>(
      ":scope > [role^=menuitem]",
    );
  const isOpen = (trigger: HTMLElement) =>
    trigger.getAttribute("aria-expanded") === "true";
  const anyOpen = () => tops.some(isOpen);
  const vertical = () => narrow.matches;

  function refresh() {
    for (const top of tops) top.textContent = words(top.dataset.label!);
    for (const { item, element } of built) {
      const label = element.querySelector(":scope > .studio-menu-label")!;
      const text = (item.icon ? item.icon + " " : "") + words(item.label);
      if (label.textContent !== text) label.textContent = text;
      element.parentElement!.hidden = item.visible ? !item.visible() : false;
      if (element instanceof HTMLButtonElement)
        element.disabled =
          (item.enabled ? !item.enabled() : false) || empty.has(element);
      if (item.checked)
        element.setAttribute("aria-checked", String(item.checked()));
    }
    // A separator only between shown items.
    for (const menu of bar.querySelectorAll<HTMLUListElement>("ul[role=menu]")) {
      let before = false;
      let pending: HTMLElement | undefined;
      for (const li of menu.children as HTMLCollectionOf<HTMLElement>) {
        if (li.getAttribute("role") === "separator") {
          li.hidden = true;
          if (before) pending = li;
        } else if (!li.hidden) {
          if (pending) pending.hidden = false;
          pending = undefined;
          before = true;
        }
      }
    }
  }

  function close(trigger: HTMLElement) {
    for (const inner of menuOf(trigger).querySelectorAll<HTMLElement>(
      "[aria-expanded=true]",
    ))
      close(inner);
    trigger.setAttribute("aria-expanded", "false");
    menuOf(trigger).hidden = true;
  }
  function closeAll(restore = false) {
    for (const top of tops) close(top);
    if (nav.classList.contains("open")) {
      nav.classList.remove("open");
      toggle.setAttribute("aria-expanded", "false");
    }
    if (restore && returnTo?.isConnected) returnTo.focus();
    returnTo = null;
  }
  function remember() {
    const active = document.activeElement as HTMLElement | null;
    if (!returnTo && active && !nav.contains(active)) returnTo = active;
  }
  async function open(trigger: HTMLElement, focus: "first" | "last" | "none" = "none") {
    remember();
    const parent = trigger.closest("ul")!;
    for (const sibling of parent.querySelectorAll<HTMLElement>(
      ":scope > li > [aria-expanded=true]",
    ))
      if (sibling !== trigger) close(sibling);
    refresh();
    const menu = menuOf(trigger);
    trigger.setAttribute("aria-expanded", "true");
    menu.hidden = false;
    const items = itemsOf(menu);
    if (focus === "first") items[0]?.focus();
    if (focus === "last") items.at(-1)?.focus();
    if (!trigger.classList.contains("studio-menubar-item")) return;
    for (const top of tops) top.tabIndex = top === trigger ? 0 : -1;
    // Submenus made from what is stored now (Open recent), while the menu shows.
    for (const [element, make] of dynamic) {
      if (!menu.contains(element)) continue;
      const list = await make().catch(() => []);
      entries(list, menuOf(element));
      if (list.length) empty.delete(element);
      else empty.add(element);
    }
    refresh();
  }
  function choose(element: HTMLElement) {
    const found = built.find((b) => b.element === element);
    if (!found || (element as HTMLButtonElement).disabled) return;
    if (found.item.submenu) {
      void open(element, "first");
      return;
    }
    closeAll(true);
    found.item.run?.();
  }
  function move(list: HTMLElement[], from: HTMLElement, by: number) {
    const at = list.indexOf(from);
    return list[(at + by + list.length) % list.length];
  }
  function nextTop(from: HTMLElement, by: number) {
    const top = move(tops.filter((t) => !t.disabled), from, by);
    const wasOpen = anyOpen(),
      back = returnTo;
    closeAll();
    returnTo = back;
    if (vertical()) openPanel();
    top.focus();
    for (const t of tops) t.tabIndex = t === top ? 0 : -1;
    if (wasOpen && !vertical()) void open(top, "first");
  }
  function openPanel() {
    remember();
    nav.classList.add("open");
    toggle.setAttribute("aria-expanded", "true");
  }

  toggle.onclick = () => {
    if (nav.classList.contains("open")) closeAll(true);
    else {
      openPanel();
      tops[0].focus();
    }
  };
  bar.addEventListener("click", (e) => {
    const element = (e.target as HTMLElement).closest<HTMLElement>(
      "[role^=menuitem]",
    );
    if (!element) return;
    if (element.classList.contains("studio-menubar-item")) {
      if (isOpen(element)) {
        close(element);
        if (!vertical()) returnTo = null;
      } else void open(element);
      return;
    }
    if (element instanceof HTMLAnchorElement) {
      closeAll();
      return;
    }
    e.preventDefault();
    choose(element);
  });
  bar.addEventListener("pointerover", (e) => {
    if (vertical() || (e as PointerEvent).pointerType === "touch") return;
    const element = (e.target as HTMLElement).closest<HTMLElement>(
      "[role^=menuitem]",
    );
    if (!element || (element as HTMLButtonElement).disabled) return;
    if (element.classList.contains("studio-menubar-item")) {
      if (anyOpen() && !isOpen(element)) {
        void open(element);
        element.focus();
      }
      return;
    }
    const parent = element.closest("ul")!;
    for (const sibling of parent.querySelectorAll<HTMLElement>(
      ":scope > li > [aria-expanded=true]",
    ))
      if (sibling !== element) close(sibling);
    element.focus();
    if (element.getAttribute("aria-haspopup") && !isOpen(element))
      void open(element);
  });
  bar.addEventListener("keydown", (e) => {
    const element = e.target as HTMLElement;
    if (!element.matches("[role^=menuitem]")) return;
    const top = element.classList.contains("studio-menubar-item");
    const trigger = top ? null : triggerOf(element);
    const inTopMenu = !!trigger?.classList.contains("studio-menubar-item");
    const siblings = top
      ? tops.filter((t) => !t.disabled)
      : itemsOf(element.closest("ul")!);
    const [along, back, into, out] = vertical()
      ? ["ArrowDown", "ArrowUp", "ArrowRight", "ArrowLeft"]
      : top
        ? ["ArrowRight", "ArrowLeft", "ArrowDown", "ArrowUp"]
        : ["ArrowDown", "ArrowUp", "ArrowRight", "ArrowLeft"];
    let handled = true;
    switch (e.key) {
      case along:
        if (top && !vertical()) nextTop(element, 1);
        else move(siblings, element, 1)?.focus();
        break;
      case back:
        if (top && !vertical()) nextTop(element, -1);
        else move(siblings, element, -1)?.focus();
        break;
      case into:
        if (element.getAttribute("aria-haspopup") === "menu")
          void open(element, "first");
        else if (!vertical() && inTopMenu)
          nextTop(triggerOf(element)!, 1);
        else handled = false;
        break;
      case out:
        if (top && !vertical()) void open(element, "last");
        else if (trigger && (!inTopMenu || vertical())) {
          close(trigger);
          trigger.focus();
        } else if (inTopMenu) nextTop(trigger!, -1);
        else handled = false;
        break;
      case "Home":
        siblings[0]?.focus();
        break;
      case "End":
        siblings.at(-1)?.focus();
        break;
      case "Enter":
      case " ":
        if (element instanceof HTMLAnchorElement) {
          element.click();
          closeAll(true);
        } else if (top) void open(element, "first");
        else choose(element);
        break;
      case "Escape":
        if (trigger) {
          close(trigger);
          trigger.focus();
        } else if (top && isOpen(element)) close(element);
        else if (vertical()) {
          closeAll();
          toggle.focus();
        } else closeAll(true);
        break;
      case "Tab":
        closeAll();
        handled = false;
        break;
      default:
        handled = false;
    }
    if (handled) {
      e.preventDefault();
      e.stopPropagation();
    }
  });
  toggle.addEventListener("keydown", (e) => {
    if (e.key === "ArrowDown" || e.key === "Enter" || e.key === " ") {
      e.preventDefault();
      openPanel();
      tops[0].focus();
    }
  });
  document.addEventListener(
    "pointerdown",
    (e) => {
      if (!nav.contains(e.target as Node)) closeAll();
    },
    true,
  );
  narrow.addEventListener("change", () => closeAll());
  // Studio's shortcuts, before the editor's own, as F5 and Ctrl+B mean something else to the page.
  window.addEventListener(
    "keydown",
    (e) => {
      if (document.querySelector("dialog[open]")) return;
      const mnemonic =
        e.altKey && !e.ctrlKey && !e.metaKey && !e.shiftKey
          ? tops.find((t) => t.dataset.key === e.key.toLowerCase())
          : undefined;
      if ((mnemonic || (e.key === "F10" && !e.shiftKey)) && nav.offsetParent) {
        e.preventDefault();
        e.stopPropagation();
        remember();
        if (vertical()) openPanel();
        const top = mnemonic ?? tops[0];
        top.focus();
        for (const t of tops) t.tabIndex = t === top ? 0 : -1;
        if (mnemonic) void open(top, "first");
        return;
      }
      for (const { item } of built) {
        if (!item.shortcut || item.editorKeys || !matches(item.shortcut, e))
          continue;
        e.preventDefault();
        e.stopPropagation();
        if ((item.visible?.() ?? true) && (item.enabled?.() ?? true)) {
          closeAll();
          item.run?.();
        }
        return;
      }
    },
    true,
  );
  refresh();
  return { refresh };
}
