import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

export interface VlistThumbState {
    currentLeArg: number;
    leHandledByGpu: boolean;
}

export interface VlistThumbController {
    area: HTMLElement;
    inst: any;
    cleanup: () => void;
}

export function attachVlistGpuThumb(
    area: HTMLElement | null | undefined,
    state: VlistThumbState,
    stats: RendererJsStats | null | undefined,
    attachedInsts?: WeakSet<object>,
    activeCtrls?: Set<VlistThumbController>,
): VlistThumbController | null {
    if (!area || typeof area.querySelector !== "function") return null;
    const inst = (area as unknown as { __vueParentComponent?: any }).__vueParentComponent;
    if (!inst || inst.isUnmounted || !inst.effect || typeof inst.effect.fn !== "function") {
        return null;
    }
    if (attachedInsts && attachedInsts.has(inst)) return null;

    let thumb: HTMLElement | null = null;
    try {
        thumb = area.querySelector(":scope > .v-scrollbar-track > .v-scrollbar-thumb");
    }
    catch {
        thumb = area.querySelector(".v-scrollbar-thumb");
    }
    if (!thumb) {
        thumb = area.querySelector(".v-scrollbar-thumb");
    }
    if (!thumb || !thumb.style) return null;

    let gDep: any = null;
    let plainRefCount = 0;
    let eeDep: any = null;
    let cur = inst.effect.deps;
    let steps = 0;
    while (cur && steps < 32) {
        const d = cur.dep;
        if (d) {
            if (!d.computed && !d.map && typeof d.trigger === "function") {
                gDep = d;
                plainRefCount++;
            }
            else if (!eeDep && d.computed && typeof d.computed._value === "number") {
                eeDep = d;
            }
        }
        cur = cur.nextDep;
        steps++;
    }
    if (plainRefCount !== 1 || !gDep || !eeDep) {
        return null;
    }

    const parsedInitBottom = Number.parseFloat(thumb.style.bottom);
    let cachedTrackH = area.clientHeight || 0;
    let lastY = 0;
    if (Number.isFinite(parsedInitBottom) && parsedInitBottom > 0) {
        lastY = Math.round(parsedInitBottom * 2) / 2;
    }
    else if (cachedTrackH > 0 && Number.isFinite(state.currentLeArg) && state.currentLeArg > 0) {
        const eeInit = Number(eeDep.computed._value) || 0;
        const maxInit = Math.max(0, cachedTrackH - eeInit);
        lastY = Math.round(Math.min(state.currentLeArg, maxInit) * 2) / 2;
    }

    let ro: ResizeObserver | null = null;
    if (typeof ResizeObserver === "function") {
        try {
            ro = new ResizeObserver(() => {
                const h = area.clientHeight;
                if (h > 0) cachedTrackH = h;
            });
            ro.observe(area);
        }
        catch {
            ro = null;
        }
    }

    const hadOwnTrigger = Object.hasOwn(gDep, "trigger");
    const origTrigger: () => unknown = gDep.trigger;
    const origEffectFn: (...args: any[]) => unknown = inst.effect.fn;
    let cleaned = false;
    let pendingTransform: string | null = null;
    let transformFlushQueued = false;

    const scheduleMicrotask
        = typeof queueMicrotask === "function"
            ? queueMicrotask
            : (cb: () => void) => {
                    void Promise.resolve().then(cb);
                };

    const flushThumbTransform = (): void => {
        transformFlushQueued = false;
        const tf = pendingTransform;
        pendingTransform = null;
        if (cleaned || tf === null || thumb.isConnected === false) return;
        thumb.style.transform = tf;
    };

    const wrappedEffectFn = function (this: unknown): unknown {
        const ret = origEffectFn.apply(this, arguments as unknown as any[]);
        if (!cleaned && thumb.isConnected !== false) {
            pendingTransform = null;
            thumb.style.transform = `translateY(${-lastY}px)`;
        }
        return ret;
    };

    const ctrl: VlistThumbController = {
        area,
        inst,
        cleanup() {
            if (cleaned) return;
            cleaned = true;
            pendingTransform = null;
            activeCtrls?.delete(ctrl);
            attachedInsts?.delete(inst);
            if (ro) {
                try {
                    ro.disconnect();
                }
                catch {}
                ro = null;
            }
            try {
                if (hadOwnTrigger) {
                    gDep.trigger = origTrigger;
                }
                else {
                    delete gDep.trigger;
                }
            }
            catch {}
            try {
                if (inst.effect && inst.effect.fn === wrappedEffectFn) {
                    inst.effect.fn = origEffectFn;
                }
            }
            catch {}
            try {
                thumb.removeAttribute("data-co-gpu-thumb");
                thumb.style.transform = "";
            }
            catch {}
        },
    };

    gDep.trigger = function (this: unknown) {
        if (cleaned || area.isConnected === false || inst.isUnmounted) {
            ctrl.cleanup();
            return origTrigger.call(this);
        }
        const rawArg = state.currentLeArg;
        if (!Number.isFinite(rawArg)) {
            return origTrigger.call(this);
        }
        if (cachedTrackH <= 0) {
            cachedTrackH = area.clientHeight || 0;
        }
        if (cachedTrackH <= 0) {
            return origTrigger.call(this);
        }
        state.leHandledByGpu = true;
        const eeVal = Number(eeDep.computed._value) || 0;
        const maxOffset = Math.max(0, cachedTrackH - eeVal);
        let y = rawArg;
        if (y < 0) y = 0;
        else if (y > maxOffset) y = maxOffset;
        y = Math.round(y * 2) / 2;
        if (y !== lastY) {
            lastY = y;
            pendingTransform = `translateY(${-y}px)`;
            if (!transformFlushQueued) {
                transformFlushQueued = true;
                scheduleMicrotask(flushThumbTransform);
            }
        }
        if (stats) {
            stats.vlistThumbGpuUpdates++;
        }
    };

    inst.effect.fn = wrappedEffectFn;
    try {
        thumb.setAttribute("data-co-gpu-thumb", "1");
        thumb.style.transform = `translateY(${-lastY}px)`;
    }
    catch {
        ctrl.cleanup();
        return null;
    }

    attachedInsts?.add(inst);
    activeCtrls?.add(ctrl);
    if (stats) {
        stats.vlistThumbAttached++;
    }
    return ctrl;
}

export function installVlistScrollOptimize(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const handles: HookHandleLike[] = [];
    let oeRafId: number | null = null;
    let oePendingOrig: (() => unknown) | null = null;
    let oeSuppressSelfWatch = false;

    const attachedThumbInsts = new WeakSet<object>();
    const activeThumbCtrls = new Set<VlistThumbController>();
    const thumbState: VlistThumbState = { currentLeArg: Number.NaN, leHandledByGpu: false };
    let lastThumbScanAt = 0;

    function scanAndAttachVlistThumbs(force: boolean): void {
        if (typeof document === "undefined" || typeof document.querySelectorAll !== "function") {
            return;
        }
        const now = typeof performance !== "undefined"
            ? performance.now()
            : Date.now();
        if (!force && activeThumbCtrls.size > 0 && now - lastThumbScanAt < 500) {
            return;
        }
        lastThumbScanAt = now;
        for (const ctrl of [...activeThumbCtrls]) {
            if (ctrl.area.isConnected === false || ctrl.inst?.isUnmounted) {
                ctrl.cleanup();
            }
        }
        const areas = document.querySelectorAll<HTMLElement>(".v-list-area");
        for (let i = 0; i < areas.length; i++) {
            attachVlistGpuThumb(areas[i], thumbState, stats, attachedThumbInsts, activeThumbCtrls);
        }
    }

    handles.push({
        remove() {
            if (oeRafId !== null && typeof cancelAnimationFrame === "function") {
                cancelAnimationFrame(oeRafId);
            }
            oeRafId = null;
            oePendingOrig = null;
            oeSuppressSelfWatch = false;
            for (const ctrl of [...activeThumbCtrls]) {
                try {
                    ctrl.cleanup();
                }
                catch {}
            }
            activeThumbCtrls.clear();
        },
    });

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "vlist.Ke",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: ["-list > [id='"],
                callsMethods: ["querySelector"],
                policy: "all",
            },
            detour(orig, id) {
                if (typeof id === "string" && id.length > 0) {
                    const el = document.getElementById(id);
                    if (!el) {
                        stats.vlistKeFast++;
                        return null;
                    }
                    const parent = el.parentElement;
                    const cls = parent?.className;
                    if (typeof cls === "string" && cls.includes("-list")) {
                        stats.vlistKeFast++;
                        return el;
                    }
                }
                return orig(id);
            },
        },
        {
            target: {
                label: "vlist.oe",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                isAsync: true,
                writesProps: ["bottom"],
                callsMethods: ["getBoundingClientRect", "abs", "requestAnimationFrame"],
                policy: "all",
            },
            detour(orig) {
                if (oeSuppressSelfWatch) {
                    stats.vlistOeCoalesced++;
                    return Promise.resolve();
                }
                if (typeof requestAnimationFrame !== "function") {
                    return orig();
                }
                if (oeRafId !== null) {
                    oePendingOrig = orig;
                    stats.vlistOeCoalesced++;
                    return Promise.resolve();
                }
                oePendingOrig = orig;
                oeRafId = requestAnimationFrame(() => {
                    oeRafId = null;
                    const fn = oePendingOrig;
                    oePendingOrig = null;
                    if (!fn) return;
                    oeSuppressSelfWatch = true;
                    try {
                        void Promise.resolve(fn()).catch(() => {});
                    }
                    finally {
                        void Promise.resolve()
                            .then(() => Promise.resolve())
                            .then(() => {
                                oeSuppressSelfWatch = false;
                            });
                    }
                });
                return Promise.resolve();
            },
        },
        {
            target: {
                label: "vlist.updateIdxScrollTopNextTick",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                isArrow: true,
                hasStrings: ["updateIdxByScrollTop"],
                readsProps: ["value", "scrollTop"],
                policy: "all",
            },
            detour() {
                stats.vlistUpdateIdxScrollSkipped++;
            },
        },
        {
            target: {
                label: "vlist.setThumbBottom",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                isArrow: true,
                readsProps: ["max", "min", "value"],
                writesProps: ["value"],
                callsMethods: ["max", "min"],
                hasNumbers: [0],
                policy: "all",
            },
            detour(orig, a0) {
                const prevArg = thumbState.currentLeArg;
                const prevHandled = thumbState.leHandledByGpu;
                thumbState.currentLeArg = a0;
                thumbState.leHandledByGpu = false;
                try {
                    const res = orig(a0);
                    if (!thumbState.leHandledByGpu) {
                        scanAndAttachVlistThumbs(false);
                    }
                    return res;
                }
                finally {
                    thumbState.currentLeArg = prevArg;
                    thumbState.leHandledByGpu = prevHandled;
                }
            },
        },
    ];

    handles.push(...batcher.inlineAll(specs, { watchFutureScripts: true }));
    return handles;
}
