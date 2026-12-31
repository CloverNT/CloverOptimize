import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const NAV_DRAG_MM_SYM = Symbol("cloverOptimize.navDragMouseMove");

export function installNavDragOptimize(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const activeCleanups = new Set<() => void>();

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "nav.mountBodyMouseMove",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                hasStrings: [
                    "body",
                    "addEventListener",
                    "mousemove",
                    "handleMouseMove",
                ],
                policy: "all",
            },
            detour() {
                stats.navBodyMouseMoveEliminated++;
            },
        },
        {
            target: {
                label: "nav.unmountBodyMouseMove",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                hasStrings: [
                    "body",
                    "removeEventListener",
                    "mousemove",
                    "handleMouseMove",
                ],
                policy: "all",
            },
            detour() {
                const cleanup = this?.[NAV_DRAG_MM_SYM];
                if (typeof cleanup === "function") {
                    cleanup();
                }
            },
        },
        {
            target: {
                label: "nav.handleItemDragEnd",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                writesProps: ["isDraging", "isDragEndNow"],
                policy: "all",
            },
            detour(orig) {
                const res = orig();
                if (this && typeof document !== "undefined" && document.body) {
                    const prev = this[NAV_DRAG_MM_SYM];
                    if (typeof prev === "function") prev();
                    let onNextMove: () => void = () => {};
                    const cleanup = (): void => {
                        if (this[NAV_DRAG_MM_SYM] === cleanup) {
                            this[NAV_DRAG_MM_SYM] = null;
                        }
                        activeCleanups.delete(cleanup);
                        try {
                            document.body?.removeEventListener("mousemove", onNextMove);
                        }
                        catch {}
                    };
                    onNextMove = (): void => {
                        cleanup();
                        try {
                            this.isDragEndNow = false;
                        }
                        catch {}
                    };
                    this[NAV_DRAG_MM_SYM] = cleanup;
                    activeCleanups.add(cleanup);
                    document.body.addEventListener("mousemove", onNextMove, { once: true, passive: true });
                }
                return res;
            },
        },
    ];

    const handles: HookHandleLike[] = batcher.inlineAll(specs, { watchFutureScripts: true });
    handles.push({
        remove() {
            for (const cleanup of activeCleanups) {
                try {
                    cleanup();
                }
                catch {}
            }
            activeCleanups.clear();
        },
    });
    return handles;
}
