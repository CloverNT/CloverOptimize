import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const MINI_PROFILE_TIMER_SYM = Symbol("cloverOptimize.miniProfileIdleTimer");

export function installWindowLeaksFix(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
    miniProfileIdleCloseSec: number,
): HookHandleLike[] {
    const idleCloseMs = Math.max(10_000, Math.min(600_000, Math.round((miniProfileIdleCloseSec || 60) * 1000)));
    const activeProfileTimers = new Set<ReturnType<typeof setTimeout>>();

    function cancelMiniProfileClose(svc: any): void {
        if (!svc) return;
        const tid = svc[MINI_PROFILE_TIMER_SYM] as ReturnType<typeof setTimeout> | null | undefined;
        if (tid !== undefined && tid !== null) {
            clearTimeout(tid);
            activeProfileTimers.delete(tid);
            svc[MINI_PROFILE_TIMER_SYM] = null;
        }
    }

    function scheduleMiniProfileClose(svc: any): void {
        if (!svc) return;
        cancelMiniProfileClose(svc);
        const tid = setTimeout(() => {
            activeProfileTimers.delete(tid);
            if (svc[MINI_PROFILE_TIMER_SYM] === tid) {
                svc[MINI_PROFILE_TIMER_SYM] = null;
            }
            try {
                if (svc.isWindowShow || svc.isMouseInAvatar || svc.isMouseInPanel) {
                    return;
                }
                const win = svc.window;
                if (win && !win.closed && typeof win.close === "function") {
                    win.close();
                    stats.miniProfileWinClosed++;
                }
            }
            catch {}
        }, idleCloseMs);
        svc[MINI_PROFILE_TIMER_SYM] = tid;
        activeProfileTimers.add(tid);
    }

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "auxWin.applyCssFix",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: ["link[rel=\"stylesheet\"], style"],
                writesProps: ["_appHeadCssObserver"],
                callsMethods: ["querySelectorAll", "observe"],
                policy: "all",
            },
            detour(orig, auxWin) {
                if (!auxWin?.document?.head || typeof document === "undefined") {
                    return orig(auxWin);
                }
                const styleMap = new WeakMap<Node, Node>();
                const cloneIntoAux = (node: Node): void => {
                    try {
                        const cloned = auxWin.document.head.appendChild(node.cloneNode(true));
                        styleMap.set(node, cloned);
                    }
                    catch {}
                };
                const existing = document.head.querySelectorAll("link[rel=\"stylesheet\"], style");
                for (let i = 0; i < existing.length; i++) {
                    cloneIntoAux(existing[i]);
                }
                const observer = new MutationObserver((mutations) => {
                    for (let i = 0; i < mutations.length; i++) {
                        const m = mutations[i];
                        if (m.type !== "childList") continue;
                        const added = m.addedNodes;
                        for (let j = 0; j < added.length; j++) {
                            const node = added[j];
                            if (
                                (node instanceof HTMLLinkElement && node.rel === "stylesheet")
                                || node instanceof HTMLStyleElement
                            ) {
                                cloneIntoAux(node);
                            }
                            else if (node.nodeType === 3 && node.parentNode) {
                                const target = styleMap.get(node.parentNode);
                                if (target) {
                                    target.textContent = node.textContent;
                                }
                            }
                        }
                        const removed = m.removedNodes;
                        for (let j = 0; j < removed.length; j++) {
                            const removedNode = removed[j];
                            const cloned = styleMap.get(removedNode);
                            if (cloned) {
                                if (cloned.parentNode) {
                                    cloned.parentNode.removeChild(cloned);
                                }
                                styleMap.delete(removedNode);
                            }
                        }
                    }
                });
                observer.observe(document.head, { childList: true, subtree: true });
                auxWin._appHeadCssObserver = observer;
                stats.auxCssObserverFixed++;
            },
        },
        {
            target: {
                label: "profileWin.showWindow",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                isAsync: true,
                hasStrings: ["[ProfileWindowService]", "profileWindowService showWindow"],
                callsMethods: ["preloadWindow", "updateStandaloneMiniProfileOptions"],
                policy: "all",
            },
            async detour(orig, opts) {
                cancelMiniProfileClose(this);
                return orig(opts);
            },
        },
        {
            target: {
                label: "profileWin.hideWindowDirectly",
                script: SCRIPT_GLOB.APP,
                hasStrings: ["[ProfileWindowService]", "profileWindowService hideWindow"],
                callsMethods: ["setOpacity", "hide", "updateIsWindowShow"],
                policy: "all",
            },
            detour(orig, a0, a1) {
                const res = orig(a0, a1);
                scheduleMiniProfileClose(this);
                return res;
            },
        },
    ];

    const handles: HookHandleLike[] = batcher.inlineAll(specs, { watchFutureScripts: true });
    handles.push({
        remove() {
            for (const tid of activeProfileTimers) {
                clearTimeout(tid);
            }
            activeProfileTimers.clear();
        },
    });
    return handles;
}
