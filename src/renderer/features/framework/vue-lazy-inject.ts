import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { BatchedHookHandle, HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { LAZY_INJECT_SYM, SCRIPT_GLOB } from "../../../shared";

export interface VueRuntimeBox {
    computed: ((...args: any[]) => any) | null;
}

const LAZY_COMP_SYM = Symbol("cloverOptimize.lazyComputedMap");
const LAZY_METH_SYM = Symbol("cloverOptimize.lazyMethodMap");
const hasOwn = Object.prototype.hasOwnProperty;
const sharedVueValDesc: PropertyDescriptor = {
    value: undefined,
    writable: true,
    configurable: true,
    enumerable: true,
};

interface OptimizedOptionsPlan {
    earlyDescs: PropertyDescriptorMap | null;
    hasMergedComp: boolean;
    lazyCount: number;
    methodCount: number;
    earlyCompCount: number;
}

function defineVueOwnVal(obj: object, key: PropertyKey, val: unknown): void {
    try {
        sharedVueValDesc.value = val;
        Object.defineProperty(obj, key, sharedVueValDesc);
    }
    catch {}
    finally {
        sharedVueValDesc.value = undefined;
    }
}

function collectInjectKeys(injectOpt: unknown): Set<string> | null {
    if (!injectOpt || typeof injectOpt !== "object") return null;
    const set = new Set<string>();
    if (Array.isArray(injectOpt)) {
        for (let i = 0; i < injectOpt.length; i++) {
            if (typeof injectOpt[i] === "string") set.add(injectOpt[i]);
        }
    }
    else {
        for (const k in injectOpt) {
            if (hasOwn.call(injectOpt, k)) set.add(k);
        }
    }
    return set.size > 0
        ? set
        : null;
}

export function installVueLazyInjectOptimize(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
    vueRuntime: VueRuntimeBox,
): HookHandleLike[] {
    const processedOpts = new WeakSet<object>();
    const planByOpts = new WeakMap<object, OptimizedOptionsPlan>();
    const appliedCtxs = new WeakSet<object>();
    const appliedCompCtxs = new WeakSet<object>();

    function buildEarlyDescriptors(
        lazyEntries: Array<[string, (...args: any[]) => any]>,
        methodEntries: Array<[string, (...args: any[]) => any]>,
    ): PropertyDescriptorMap {
        const descs = Object.create(null) as PropertyDescriptorMap;

        for (let i = 0; i < lazyEntries.length; i++) {
            const key = lazyEntries[i][0];
            const rawGet = lazyEntries[i][1];
            descs[key] = {
                enumerable: true,
                configurable: true,
                get(this: any) {
                    const inst = this?._;
                    const ctxObj = inst?.ctx || this;
                    const proxy = inst?.proxy || this;
                    const svc = rawGet.call(proxy);
                    if (svc !== undefined && ctxObj && typeof ctxObj === "object") {
                        defineVueOwnVal(ctxObj, key, svc);
                    }
                    return svc;
                },
                set(this: any, val: unknown) {
                    const inst = this?._;
                    const ctxObj = inst?.ctx || this;
                    if (ctxObj && typeof ctxObj === "object") {
                        defineVueOwnVal(ctxObj, key, val);
                    }
                },
            };
        }

        for (let i = 0; i < methodEntries.length; i++) {
            const key = methodEntries[i][0];
            const rawFn = methodEntries[i][1];
            descs[key] = {
                enumerable: true,
                configurable: true,
                get(this: any) {
                    const fastMap = this?.[LAZY_METH_SYM] as Record<string, unknown> | undefined;
                    if (fastMap !== undefined) {
                        const cached = fastMap[key];
                        if (cached !== undefined) {
                            return cached;
                        }
                    }
                    const inst = this?._;
                    const ctxObj = inst?.ctx || this;
                    const proxy = inst?.proxy || this;
                    let map = ctxObj?.[LAZY_METH_SYM] as Record<string, unknown> | undefined;
                    if (map !== undefined) {
                        const cached = map[key];
                        if (cached !== undefined) {
                            return cached;
                        }
                    }
                    const bound = rawFn.bind(proxy);
                    if (ctxObj && typeof ctxObj === "object") {
                        if (!map) {
                            map = Object.create(null) as Record<string, unknown>;
                            try {
                                ctxObj[LAZY_METH_SYM] = map;
                            }
                            catch {}
                        }
                        map[key] = bound;
                    }
                    return bound;
                },
                set(this: any, val: unknown) {
                    const inst = this?._;
                    const ctxObj = inst?.ctx || this;
                    if (ctxObj && typeof ctxObj === "object") {
                        let map = ctxObj[LAZY_METH_SYM] as Record<string, unknown> | undefined;
                        if (!map) {
                            map = Object.create(null) as Record<string, unknown>;
                            try {
                                ctxObj[LAZY_METH_SYM] = map;
                            }
                            catch {}
                        }
                        map[key] = val;
                    }
                },
            };
        }

        return descs;
    }

    function buildComputedDescriptors(
        computedEntries: Array<[string, ((...args: any[]) => any) | null, ((...args: any[]) => any) | null]>,
    ): PropertyDescriptorMap {
        const descs = Object.create(null) as PropertyDescriptorMap;

        for (let i = 0; i < computedEntries.length; i++) {
            const key = computedEntries[i][0];
            const rawGet = computedEntries[i][1];
            const rawSet = computedEntries[i][2];

            descs[key] = {
                enumerable: true,
                configurable: true,
                get(this: any) {
                    const fastMap = this?.[LAZY_COMP_SYM] as Record<string, { value: unknown }> | undefined;
                    if (fastMap !== undefined) {
                        const cached = fastMap[key];
                        if (cached !== undefined) {
                            return cached.value;
                        }
                    }
                    const inst = this?._;
                    const ctxObj = inst?.ctx || this;
                    const proxy = inst?.proxy || this;
                    let map = ctxObj?.[LAZY_COMP_SYM] as Record<string, { value: unknown }> | undefined;
                    let c = map?.[key];
                    if (c === undefined) {
                        const createComputed = vueRuntime.computed;
                        if (!createComputed) {
                            return rawGet
                                ? rawGet.call(proxy, proxy)
                                : undefined;
                        }
                        const getter = rawGet
                            ? (prev: unknown) => rawGet.call(proxy, proxy, prev)
                            : () => undefined;
                        c = rawSet
                            ? createComputed({
                                    get: getter,
                                    set: (v: unknown) => rawSet.call(proxy, v),
                                })
                            : createComputed(getter);
                        if (ctxObj && typeof ctxObj === "object") {
                            if (!map) {
                                map = Object.create(null) as Record<string, { value: unknown }>;
                                try {
                                    ctxObj[LAZY_COMP_SYM] = map;
                                }
                                catch {}
                            }
                            map[key] = c!;
                        }
                        stats.vueComputedMaterialized++;
                    }
                    return c!.value;
                },
                set(this: any, val: unknown) {
                    if (!rawSet) return;
                    const proxy = this?._?.proxy || this;
                    rawSet.call(proxy, val);
                },
            };
        }

        return descs;
    }

    function buildOptimizedOptions(compOpts: any, inst: any): any {
        if (!compOpts || typeof compOpts !== "object") {
            return compOpts;
        }
        if (processedOpts.has(compOpts)) {
            return compOpts;
        }

        const computed = compOpts.computed;
        const methods = compOpts.methods;
        const injectKeys = collectInjectKeys(compOpts.inject);

        const lazyEntries: Array<[string, (...args: any[]) => any]> = [];
        const computedEntries: Array<[string, ((...args: any[]) => any) | null, ((...args: any[]) => any) | null]> = [];
        const computedKeySet = new Set<string>();
        const remainingComputed: Record<string, unknown> = {};
        let remainingComputedCount = 0;

        if (computed && typeof computed === "object") {
            for (const key in computed) {
                if (!hasOwn.call(computed, key)) continue;
                const def = computed[key];
                const getter = typeof def === "function"
                    ? def
                    : def?.get;
                const setter = typeof def === "object" && def
                    ? def.set
                    : undefined;
                if (
                    key !== "_"
                    && !setter
                    && typeof getter === "function"
                    && (getter as Record<symbol, unknown>)[LAZY_INJECT_SYM] === true
                    && (!injectKeys || !injectKeys.has(key))
                ) {
                    lazyEntries.push([key, getter]);
                    computedKeySet.add(key);
                }
                else if (
                    key !== "_"
                    && (!injectKeys || !injectKeys.has(key))
                    && (typeof getter === "function" || typeof setter === "function")
                ) {
                    if (!vueRuntime.computed && remainingComputedCount === 0) {
                        remainingComputed[key] = def;
                        remainingComputedCount++;
                        computedKeySet.add(key);
                    }
                    else {
                        computedEntries.push([
                            key,
                            typeof getter === "function"
                                ? getter
                                : null,
                            typeof setter === "function"
                                ? setter
                                : null,
                        ]);
                        computedKeySet.add(key);
                    }
                }
                else {
                    remainingComputed[key] = def;
                    remainingComputedCount++;
                    computedKeySet.add(key);
                }
            }
        }

        const methodEntries: Array<[string, (...args: any[]) => any]> = [];
        let hasNonFnMethods = false;
        let remainingMethods: Record<string, unknown> | null = null;
        if (methods && typeof methods === "object") {
            for (const key in methods) {
                if (!hasOwn.call(methods, key)) continue;
                const fn = methods[key];
                if (
                    typeof fn === "function"
                    && key !== "_"
                    && !computedKeySet.has(key)
                    && (!injectKeys || !injectKeys.has(key))
                ) {
                    methodEntries.push([key, fn]);
                }
                else {
                    if (!remainingMethods) remainingMethods = {};
                    remainingMethods[key] = fn;
                    hasNonFnMethods = true;
                }
            }
        }

        if (
            lazyEntries.length === 0
            && methodEntries.length === 0
            && computedEntries.length === 0
        ) {
            processedOpts.add(compOpts);
            return compOpts;
        }

        const optL = Object.assign({}, compOpts);
        if (lazyEntries.length > 0 || computedEntries.length > 0) {
            optL.computed = remainingComputedCount > 0
                ? remainingComputed
                : undefined;
        }
        if (methodEntries.length > 0) {
            optL.methods = hasNonFnMethods ? remainingMethods : undefined;
        }

        const earlyDescs
            = lazyEntries.length > 0 || methodEntries.length > 0
                ? buildEarlyDescriptors(lazyEntries, methodEntries)
                : null;
        const compDescs
            = computedEntries.length > 0
                ? buildComputedDescriptors(computedEntries)
                : null;

        let deferCompAfterData = false;
        let mergedEarlyDescs = earlyDescs;
        if (compDescs && typeof optL.data === "function") {
            deferCompAfterData = true;
            const origData = optL.data;
            const compCount = computedEntries.length;
            optL.data = function (this: any, ...args: any[]) {
                const res = origData.apply(this, args);
                const curInst = this?._ || args[0]?._;
                const ctxObj = curInst?.ctx;
                if (ctxObj && typeof ctxObj === "object" && !appliedCompCtxs.has(ctxObj)) {
                    appliedCompCtxs.add(ctxObj);
                    Object.defineProperties(ctxObj, compDescs);
                    stats.vueComputedLazyDeferred += compCount;
                }
                return res;
            };
        }
        else if (compDescs) {
            if (mergedEarlyDescs) {
                const combined = Object.create(null) as PropertyDescriptorMap;
                for (const k in mergedEarlyDescs) combined[k] = mergedEarlyDescs[k];
                for (const k in compDescs) combined[k] = compDescs[k];
                mergedEarlyDescs = combined;
            }
            else {
                mergedEarlyDescs = compDescs;
            }
        }

        const plan: OptimizedOptionsPlan = {
            earlyDescs: mergedEarlyDescs,
            hasMergedComp: !deferCompAfterData && Boolean(compDescs),
            lazyCount: lazyEntries.length,
            methodCount: methodEntries.length,
            earlyCompCount: deferCompAfterData ? 0 : computedEntries.length,
        };

        processedOpts.add(optL);
        planByOpts.set(optL, plan);
        if (lazyEntries.length > 0) {
            stats.vueLazyInjectClasses++;
        }

        try {
            const type = inst?.type;
            const cache = inst?.appContext?.optionsCache;
            if (cache && type && typeof type === "object") {
                cache.set(type, optL);
            }
        }
        catch {}

        return optL;
    }

    let captureComputedHandle: BatchedHookHandle | null = null;

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "vueLazyInject.captureComputed",
                script: SCRIPT_GLOB.VENDORS_VUE,
                arity: 2,
                isArrow: false,
                readsProps: ["get", "set"],
                callsMethods: ["isFunction"],
                irPattern: [
                    { kind: "Construct" },
                ],
                policy: "all",
            },
            detour(orig, a0, a1, a2) {
                if (!vueRuntime.computed) {
                    vueRuntime.computed = orig;
                    if (captureComputedHandle) {
                        try {
                            captureComputedHandle.disable?.();
                        }
                        catch {}
                    }
                }
                return orig(a0, a1, a2);
            },
        },
        {
            target: {
                label: "vueLazyInject.tag",
                script: SCRIPT_GLOB.APP,
                arity: 4,
                hasStrings: ["[qq-container] @LazyInject 只能用于类属性或构造函数参数。"],
                policy: "all",
            },
            detour(orig, a0, a1, a2, a3) {
                const desc = orig(a0, a1, a2, a3);
                if (desc && typeof desc.get === "function" && desc.set === undefined) {
                    desc.get[LAZY_INJECT_SYM] = true;
                }
                return desc;
            },
        },
        {
            target: {
                label: "vueLazyInject.resolveMergedOptions",
                script: SCRIPT_GLOB.VENDORS_VUE,
                arity: 1,
                readsProps: ["optionsCache", "optionMergeStrategies", "mixins"],
                callsMethods: ["get", "set"],
                policy: "all",
            },
            detour(orig, inst) {
                let compOpts = orig(inst);
                if (compOpts && typeof compOpts === "object") {
                    compOpts = buildOptimizedOptions(compOpts, inst);
                    const plan = planByOpts.get(compOpts);
                    if (plan && inst?.ctx && typeof inst.ctx === "object" && !appliedCtxs.has(inst.ctx)) {
                        appliedCtxs.add(inst.ctx);
                        if (plan.earlyDescs) {
                            Object.defineProperties(inst.ctx, plan.earlyDescs);
                        }
                        if (plan.hasMergedComp) {
                            appliedCompCtxs.add(inst.ctx);
                        }
                        if (plan.lazyCount > 0) {
                            stats.vueLazyInjectEliminated += plan.lazyCount;
                        }
                        if (plan.methodCount > 0) {
                            stats.vueMethodsLazyDeferred += plan.methodCount;
                        }
                        if (plan.earlyCompCount > 0) {
                            stats.vueComputedLazyDeferred += plan.earlyCompCount;
                        }
                    }
                }
                return compOpts;
            },
        },
    ];

    const installed = batcher.inlineAll(specs, { watchFutureScripts: true });
    captureComputedHandle = installed[0] ?? null;
    if (vueRuntime.computed && captureComputedHandle) {
        try {
            captureComputedHandle.disable?.();
        }
        catch {}
    }
    return installed;
}
