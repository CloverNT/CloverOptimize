import type { HookHandleLike, RendererJsStats } from "../../../shared";

const FOCUS_CLASS = "focused-by-keyboard";

interface PendingFocusDefer {
    rafId: number | null;
    timerId: ReturnType<typeof setTimeout> | null;
    resolve: () => void;
}

export function addFocusRing(el: Element | null | undefined): void {
    if (!el || !el.classList) return;
    el.classList.add(FOCUS_CLASS);
    const activeDesc = el.getAttribute("aria-activedescendant");
    if (activeDesc) {
        document.getElementById(activeDesc)?.classList.add(FOCUS_CLASS);
    }
}

export function removeFocusRing(el: Element | null | undefined): void {
    if (!el || !el.classList) return;
    el.classList.remove(FOCUS_CLASS);
    const activeDesc = el.getAttribute("aria-activedescendant");
    if (activeDesc) {
        document.getElementById(activeDesc)?.classList.remove(FOCUS_CLASS);
    }
}

export interface FocusDelegator {
    readonly tracked: WeakSet<Element>;
    isKeyboardMode: () => boolean;
    deferDialogFocus: () => Promise<void>;
    dispose: () => void;
    handle: HookHandleLike;
}

export function createFocusDelegator(stats: RendererJsStats): FocusDelegator {
    const tracked = new WeakSet<Element>();
    const activeDefers = new Set<PendingFocusDefer>();
    let keyboardFocusMode = false;

    const onDocKeyDown = (ev: KeyboardEvent): void => {
        const k = ev.key;
        if (
            k === "Tab"
            || k === "ArrowUp"
            || k === "ArrowDown"
            || k === "ArrowLeft"
            || k === "ArrowRight"
            || k === "Home"
            || k === "End"
            || k === "PageUp"
            || k === "PageDown"
        ) {
            keyboardFocusMode = true;
        }
    };

    const onDocPointerDown = (): void => {
        keyboardFocusMode = false;
    };

    const onDocFocusIn = (ev: FocusEvent): void => {
        const el = ev.target;
        if (el instanceof Element && tracked.has(el)) {
            if (keyboardFocusMode) {
                addFocusRing(el);
            }
            else {
                removeFocusRing(el);
            }
        }
    };

    const onDocFocusOut = (ev: FocusEvent): void => {
        const el = ev.target;
        if (el instanceof Element && tracked.has(el)) {
            removeFocusRing(el);
        }
    };

    if (typeof document !== "undefined") {
        document.addEventListener("keydown", onDocKeyDown, true);
        document.addEventListener("pointerdown", onDocPointerDown, true);
        document.addEventListener("focusin", onDocFocusIn, true);
        document.addEventListener("focusout", onDocFocusOut, true);
    }

    const deferDialogFocus = (): Promise<void> => {
        stats.bfFocusDeferred++;
        return new Promise<void>((resolve) => {
            const entry: PendingFocusDefer = { rafId: null, timerId: null, resolve };
            activeDefers.add(entry);
            entry.rafId = requestAnimationFrame(() => {
                entry.rafId = null;
                entry.timerId = setTimeout(() => {
                    entry.timerId = null;
                    activeDefers.delete(entry);
                    resolve();
                }, 0);
            });
        });
    };

    const dispose = (): void => {
        if (typeof document !== "undefined") {
            document.removeEventListener("keydown", onDocKeyDown, true);
            document.removeEventListener("pointerdown", onDocPointerDown, true);
            document.removeEventListener("focusin", onDocFocusIn, true);
            document.removeEventListener("focusout", onDocFocusOut, true);
        }
        for (const entry of activeDefers) {
            if (entry.rafId !== null && typeof cancelAnimationFrame === "function") {
                cancelAnimationFrame(entry.rafId);
            }
            if (entry.timerId !== null) {
                clearTimeout(entry.timerId);
            }
            try {
                entry.resolve();
            }
            catch {}
        }
        activeDefers.clear();
    };

    return {
        tracked,
        isKeyboardMode: () => keyboardFocusMode,
        deferDialogFocus,
        dispose,
        handle: { remove: dispose },
    };
}
