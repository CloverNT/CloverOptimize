import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";
import { createFocusDelegator, removeFocusRing } from "./focus-delegator";
import { createListBatcher, fastGetItemElList } from "./list-batcher";

const hasOwn = Object.prototype.hasOwnProperty;

function isStaticValue(val: unknown): boolean {
    if (val === null || val === undefined || typeof val !== "object") {
        return typeof val !== "function";
    }
    const obj = val as Record<string, unknown>;
    if (obj.__v_isReactive || obj.__v_isRef || obj.__v_isReadonly) {
        return false;
    }
    for (const k in obj) {
        if (!hasOwn.call(obj, k)) continue;
        const v = obj[k];
        if (typeof v === "function") {
            return false;
        }
        if (v && typeof v === "object") {
            const sub = v as Record<string, unknown>;
            if (sub.__v_isReactive || sub.__v_isRef || sub.__v_isReadonly) {
                return false;
            }
        }
    }
    return true;
}

export function installBarrierFreeOptimize(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const handles: HookHandleLike[] = [];
    const focusDelegator = createFocusDelegator(stats);
    const listBatcher = createListBatcher(stats);
    handles.push(focusDelegator.handle, listBatcher.handle);

    const patchHandle = batcher.patch(
        {
            label: "bf.handleGetterWatch.watchCall",
            script: SCRIPT_GLOB.BARRIER_FREE,
            arity: 2,
            callsMethods: ["setUnwatch"],
            hasObjectShapes: [
                ["deep", "immediate"],
            ],
            policy: "all",
        },
        [
            {
                kind: "detourCall",
                occurrence: 0,
                detour(origWatch, source, cb, opts) {
                    if (opts && opts.deep === true) {
                        stats.bfDeepWatchDowngrades++;
                        return origWatch(source, cb, { ...opts, deep: 2 });
                    }
                    return origWatch(source, cb, opts);
                },
            },
        ],
        { watchFutureScripts: true },
    );
    if (patchHandle) {
        handles.push(patchHandle);
    }

    const inlineSpecs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "bf.handleReactiveWatch",
                script: SCRIPT_GLOB.BARRIER_FREE,
                arity: 2,
                readsProps: ["value", "special"],
                callsMethods: ["forEach", "setUnwatch"],
                hasChildren: [
                    {
                        arity: 0,
                        callsMethods: ["handleChange"],
                    },
                ],
                policy: "all",
            },
            detour(orig, el, payload) {
                if (!payload || !isStaticValue(payload.value)) {
                    return orig(el, payload);
                }
                stats.bfReactiveStaticSkips++;
                const val = payload.value;
                const special = payload.special;
                if (special && special.length > 0) {
                    for (let i = 0; i < special.length; i++) {
                        const item = special[i];
                        try {
                            item.callback.call(this, el, { value: val });
                        }
                        catch {}
                    }
                }
                const cloned = val && typeof val === "object"
                    ? { ...val }
                    : val;
                this.handleChange(el, { value: cloned });
            },
        },
        {
            target: {
                label: "bf.bindFocusStyle",
                script: SCRIPT_GLOB.BARRIER_FREE,
                arity: 1,
                readsProps: ["focusMap"],
                callsMethods: ["has", "set"],
                policy: "all",
            },
            detour(_orig, el) {
                if (!el || typeof el !== "object") {
                    return;
                }
                focusDelegator.tracked.add(el);
                stats.bfFocusDelegated++;
            },
        },
        {
            target: {
                label: "bf.unbindFocusStyle",
                script: SCRIPT_GLOB.BARRIER_FREE,
                arity: 1,
                readsProps: ["focusMap"],
                callsMethods: ["get", "delete"],
                policy: "all",
            },
            detour(_orig, el) {
                if (!el || typeof el !== "object") {
                    return;
                }
                focusDelegator.tracked.delete(el);
                removeFocusRing(el);
                if (this?.focusMap && this.focusMap.has(el)) {
                    try {
                        this.focusMap.get(el)?.();
                    }
                    catch {}
                    this.focusMap.delete(el);
                }
            },
        },
        {
            target: {
                label: "bf.updateList",
                script: SCRIPT_GLOB.BARRIER_FREE,
                arity: 0,
                callsMethods: [
                    "refreshIgnoreElements",
                    "updateItemElList",
                    "getTargetItemIndexByEl",
                    "updateCurActiveData",
                    "unbindEvent",
                    "initListItem",
                ],
                policy: "all",
            },
            detour(orig) {
                if (!this || !this.el) {
                    return orig();
                }
                listBatcher.scheduleUpdate(this);
            },
        },
        {
            target: {
                label: "bf.unbindEvent",
                script: SCRIPT_GLOB.BARRIER_FREE,
                arity: 0,
                readsProps: ["unbindEventList"],
                writesProps: ["unbindEventList"],
                callsMethods: ["forEach"],
                policy: "all",
            },
            detour(orig) {
                if (this) {
                    listBatcher.unbindContainer(this);
                }
                const res = orig();
                if (this && (!this.el || this.el.isConnected === false)) {
                    this.itemElList = [];
                    this.activeItemEl = null;
                }
                return res;
            },
        },
        {
            target: {
                label: "bf.setLabel",
                script: SCRIPT_GLOB.BARRIER_FREE,
                arity: 2,
                readsProps: ["setLabelMap", "handleSetLabel"],
                callsMethods: ["has", "set", "get", "bind"],
                policy: "all",
            },
            detour(orig, el, payload) {
                if (
                    el
                    && typeof el.getAttribute === "function"
                    && payload
                    && typeof payload === "object"
                    && !payload.useInnerText
                ) {
                    const val = payload.value;
                    if (
                        val
                        && typeof val === "object"
                        && typeof val.label === "string"
                        && !val.labelledby
                        && val.label.length > 0
                    ) {
                        stats.bfSetLabelFast++;
                        if (!el.getAttribute("aria-labelledby") && el.getAttribute("aria-label") !== val.label) {
                            el.setAttribute("aria-label", val.label);
                        }
                        return;
                    }
                }
                if (!this || !this.setLabelMap) {
                    return orig(el, payload);
                }
                let fn = this.setLabelMap.get(el);
                if (!fn) {
                    fn = this.handleSetLabel;
                    this.setLabelMap.set(el, fn);
                }
                if (typeof fn === "function") {
                    stats.bfSetLabelFast++;
                    fn.call(this, el, payload);
                }
            },
        },
        {
            target: {
                label: "bf.attemptFocus",
                script: SCRIPT_GLOB.BARRIER_FREE,
                arity: 1,
                isAsync: true,
                writesProps: ["ignoreFocusChanges"],
                callsMethods: ["isFocusable", "focus"],
                policy: "all",
            },
            async detour(_orig, targetEl) {
                if (!this || !targetEl || typeof this.isFocusable !== "function" || !this.isFocusable(targetEl)) {
                    return false;
                }
                const tag = targetEl.tagName;
                const isTextInput = tag === "INPUT" || tag === "TEXTAREA" || Boolean(targetEl.isContentEditable);
                if (
                    !focusDelegator.isKeyboardMode()
                    && !isTextInput
                    && typeof requestAnimationFrame === "function"
                    && (typeof document === "undefined" || !document.hidden)
                ) {
                    await focusDelegator.deferDialogFocus();
                    if (targetEl.isConnected === false || this.unbindEventList === null || !this.isFocusable(targetEl)) {
                        return false;
                    }
                }
                this.ignoreFocusChanges = true;
                try {
                    targetEl.focus({ preventScroll: true });
                }
                catch {
                    try {
                        targetEl.focus();
                    }
                    catch {}
                }
                await new Promise<void>(resolve => setTimeout(resolve, 0));
                this.ignoreFocusChanges = false;
                return typeof document !== "undefined"
                    ? document.activeElement === targetEl
                    : false;
            },
        },
        {
            target: {
                label: "bf.getItemElList.el",
                script: SCRIPT_GLOB.BARRIER_FREE,
                arity: 0,
                hasStrings: ["[bf-list-group]", "[bf-list-item]", "bf-list-group-reverse"],
                readsProps: ["el"],
                callsMethods: ["querySelectorAll", "sort"],
                policy: "all",
            },
            detour(orig) {
                if (!this || !this.el) return orig();
                stats.bfGetItemElListFast++;
                return fastGetItemElList(this, this.el);
            },
        },
        {
            target: {
                label: "bf.getItemElList.listEl",
                script: SCRIPT_GLOB.BARRIER_FREE,
                arity: 0,
                hasStrings: ["[bf-list-group]", "[bf-list-item]", "bf-list-group-reverse"],
                readsProps: ["listEl"],
                callsMethods: ["querySelectorAll", "sort"],
                policy: "all",
            },
            detour(orig) {
                if (!this || !this.listEl) return orig();
                stats.bfGetItemElListFast++;
                return fastGetItemElList(this, this.listEl);
            },
        },
    ];

    handles.push(...batcher.inlineAll(inlineSpecs, { watchFutureScripts: true }));
    return handles;
}
