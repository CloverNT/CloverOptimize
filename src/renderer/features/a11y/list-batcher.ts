import type { HookHandleLike, RendererJsStats } from "../../../shared";

interface PendingListUpdate {
    rafId: number | null;
    timerId: ReturnType<typeof setTimeout> | null;
}

interface DelegatedContainerEntry {
    el: Element;
    unbind: () => void;
}

export interface BfListServiceLike {
    el?: Element | null;
    listEl?: Element | null;
    itemElList?: Element[];
    activeItemEl?: Element | null;
    activeIndex?: number;
    initActiveIndexLast?: boolean;
    closeBfKeyup?: boolean;
    actionsIndexChangeList?: unknown;
    actionsClickList?: unknown;
    unbindEventList?: Array<() => void> | null;
    refreshIgnoreElements: () => void;
    updateItemElList: () => void;
    getTargetItemIndexByEl: (el: Element | null | undefined) => number;
    updateCurActiveData: (idx: number) => void;
    unbindEvent: () => void;
    isGridStepModeEnabled: () => boolean;
    onKeyDownGrid: (ev: Event) => void;
    onKeyDown: (changeList: unknown, clickList: unknown, ev: Event) => void;
    onKeyUp: (ev: Event) => void;
    reverseItemEls?: (items: Element[]) => Element[];
}

function collectSortedListItems(container: Element, reverseIfFlagged: boolean): Element[] {
    const nodes = container.querySelectorAll("[bf-list-item]");
    const n = nodes.length;
    if (n === 0) return [];
    const arr: Element[] = [];
    let sorted = true;
    let prevKey = -Infinity;
    for (let i = 0; i < n; i++) {
        const el = nodes[i];
        arr.push(el);
        const raw = el.getAttribute("bf-list-item");
        const key = raw
            ? +raw
            : 0;
        if (key < prevKey) {
            sorted = false;
        }
        prevKey = key;
    }
    if (!sorted) {
        const pairs: Array<{ el: Element; key: number }> = [];
        for (let i = 0; i < n; i++) {
            const el = arr[i];
            const raw = el.getAttribute("bf-list-item");
            pairs.push({
                el,
                key: raw
                    ? +raw
                    : 0,
            });
        }
        pairs.sort((a, b) => a.key - b.key);
        for (let i = 0; i < n; i++) {
            arr[i] = pairs[i].el;
        }
    }
    if (reverseIfFlagged) {
        arr.reverse();
    }
    return arr;
}

export function fastGetItemElList(svc: BfListServiceLike, root: Element | null | undefined): Element[] {
    if (!root || typeof root.querySelectorAll !== "function") {
        return [];
    }
    const hasGroup = typeof root.querySelector === "function"
        ? root.querySelector("[bf-list-group]")
        : null;
    if (!hasGroup) {
        return collectSortedListItems(root, false);
    }
    const groups = root.querySelectorAll("[bf-list-group]");
    const out: Element[] = [];
    for (let i = 0; i < groups.length; i++) {
        const grp = groups[i];
        const items = collectSortedListItems(grp, false);
        if (grp.getAttribute("bf-list-group-reverse")) {
            const rev = typeof svc.reverseItemEls === "function"
                ? svc.reverseItemEls(items)
                : items.reverse();
            for (let j = 0; j < rev.length; j++) out.push(rev[j]);
        }
        else {
            for (let j = 0; j < items.length; j++) out.push(items[j]);
        }
    }
    return out;
}

export interface ListBatcher {
    scheduleUpdate: (svc: BfListServiceLike) => void;
    cancelUpdate: (svc: BfListServiceLike) => void;
    unbindContainer: (svc: BfListServiceLike) => void;
    handle: HookHandleLike;
}

export function createListBatcher(stats: RendererJsStats): ListBatcher {
    const delegatedContainers = new WeakMap<object, DelegatedContainerEntry>();
    const pendingListUpdates = new WeakMap<object, PendingListUpdate>();
    const activePendingSet = new Set<PendingListUpdate>();

    function cancelUpdate(svc: BfListServiceLike): void {
        const p = pendingListUpdates.get(svc);
        if (!p) return;
        pendingListUpdates.delete(svc);
        activePendingSet.delete(p);
        if (p.rafId !== null && typeof cancelAnimationFrame === "function") {
            cancelAnimationFrame(p.rafId);
        }
        if (p.timerId !== null) {
            clearTimeout(p.timerId);
        }
    }

    function ensureContainerDelegation(svc: BfListServiceLike): () => void {
        const el = svc.el!;
        const prev = delegatedContainers.get(svc);
        if (prev && prev.el === el) {
            return prev.unbind;
        }
        if (prev) {
            try {
                prev.unbind();
            }
            catch {}
        }

        const findOwnedItemIndex = (target: EventTarget | null): number => {
            let node = target instanceof Element
                ? target
                : null;
            while (node && node !== el) {
                const idx = svc.getTargetItemIndexByEl(node);
                if (idx !== -1) {
                    return idx;
                }
                node = node.parentElement;
            }
            return -1;
        };

        const onKeyDown = (ev: Event): void => {
            if (svc.closeBfKeyup) return;
            if (findOwnedItemIndex(ev.target) === -1) return;
            if (svc.isGridStepModeEnabled()) {
                svc.onKeyDownGrid(ev);
            }
            else {
                svc.onKeyDown(svc.actionsIndexChangeList, svc.actionsClickList, ev);
            }
        };

        const onKeyUp = (ev: Event): void => {
            if (svc.closeBfKeyup) return;
            if (findOwnedItemIndex(ev.target) === -1) return;
            svc.onKeyUp(ev);
        };

        const onFocusIn = (ev: Event): void => {
            const target = ev.target;
            if (!(target instanceof Element) || target === el || document.activeElement !== target) return;
            const idx = svc.getTargetItemIndexByEl(target);
            if (idx !== -1 && idx !== svc.activeIndex) {
                svc.updateCurActiveData(idx);
            }
        };

        const bfOpts = { isBfListener: true } as unknown as AddEventListenerOptions;
        const bfCaptureOpts = { capture: true, isBfListener: true } as unknown as AddEventListenerOptions;

        el.addEventListener("keydown", onKeyDown, bfOpts);
        el.addEventListener("keyup", onKeyUp, bfOpts);
        el.addEventListener("focusin", onFocusIn, bfCaptureOpts);

        const unbind = (): void => {
            el.removeEventListener("keydown", onKeyDown, bfOpts);
            el.removeEventListener("keyup", onKeyUp, bfOpts);
            el.removeEventListener("focusin", onFocusIn, bfCaptureOpts);
            if (delegatedContainers.get(svc)?.unbind === unbind) {
                delegatedContainers.delete(svc);
            }
        };

        delegatedContainers.set(svc, { el, unbind });
        stats.bfItemBindNew++;
        return unbind;
    }

    function runListUpdateNow(svc: BfListServiceLike): void {
        if (!svc || !svc.el || svc.el.isConnected === false) {
            if (svc) {
                svc.itemElList = [];
                svc.activeItemEl = null;
            }
            return;
        }
        if (svc.el.querySelector("[bf-list-item-ignore]") !== null) {
            svc.refreshIgnoreElements();
        }
        svc.updateItemElList();
        let targetItemIndex = svc.getTargetItemIndexByEl(svc.activeItemEl);
        if (svc.initActiveIndexLast && svc.itemElList && svc.itemElList.length > 0) {
            targetItemIndex = svc.itemElList.length - 1;
        }
        svc.updateCurActiveData(targetItemIndex);

        const items = svc.itemElList;
        if (!items || items.length === 0) {
            const prev = delegatedContainers.get(svc);
            if (prev) {
                try {
                    prev.unbind();
                }
                catch {}
            }
            svc.unbindEventList = [];
            return;
        }

        if (!delegatedContainers.has(svc) && svc.unbindEventList && svc.unbindEventList.length > 0) {
            svc.unbindEvent();
        }
        const unbind = ensureContainerDelegation(svc);
        svc.unbindEventList = [unbind];

        const activeTabIndex
            = svc.el.getAttribute("bf-list-tabindex") || svc.el.getAttribute("tabindex") || "0";
        for (let i = 0; i < items.length; i++) {
            const itemEl = items[i];
            if (!itemEl) continue;
            const desiredTab = i === svc.activeIndex
                ? activeTabIndex
                : "-1";
            if (itemEl.getAttribute("tabindex") !== desiredTab) {
                itemEl.setAttribute("tabindex", desiredTab);
            }
        }
        stats.bfItemBindReuses += items.length;
    }

    function scheduleUpdate(svc: BfListServiceLike): void {
        if (svc.el?.isConnected === false) {
            cancelUpdate(svc);
            svc.itemElList = [];
            svc.activeItemEl = null;
            return;
        }
        if (pendingListUpdates.has(svc)) {
            stats.bfListCoalesced++;
            return;
        }
        const entry: PendingListUpdate = { rafId: null, timerId: null };
        const flush = (): void => {
            if (pendingListUpdates.get(svc) === entry) {
                pendingListUpdates.delete(svc);
            }
            activePendingSet.delete(entry);
            runListUpdateNow(svc);
        };
        pendingListUpdates.set(svc, entry);
        activePendingSet.add(entry);
        if (typeof requestAnimationFrame === "function" && (typeof document === "undefined" || !document.hidden)) {
            entry.rafId = requestAnimationFrame(flush);
        }
        else {
            entry.timerId = setTimeout(flush, 32);
        }
    }

    function unbindContainer(svc: BfListServiceLike): void {
        cancelUpdate(svc);
        const prev = delegatedContainers.get(svc);
        if (prev) {
            delegatedContainers.delete(svc);
            try {
                prev.unbind();
            }
            catch {}
        }
    }

    const handle: HookHandleLike = {
        remove() {
            for (const p of activePendingSet) {
                if (p.rafId !== null && typeof cancelAnimationFrame === "function") {
                    cancelAnimationFrame(p.rafId);
                }
                if (p.timerId !== null) {
                    clearTimeout(p.timerId);
                }
            }
            activePendingSet.clear();
        },
    };

    return {
        scheduleUpdate,
        cancelUpdate,
        unbindContainer,
        handle,
    };
}
