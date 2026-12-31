import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import type { VueRuntimeBox } from "./vue-lazy-inject";
import { SCRIPT_GLOB } from "../../../shared";

const EMPTY_OBJ = Object.freeze({});
const EMPTY_DATA = (): Record<string, never> => EMPTY_OBJ;
const INJECT_LIST_SYM = Symbol("cloverOptimize.flatInjects");
const PROVIDE_LIST_SYM = Symbol("cloverOptimize.flatProvides");
const PROBE_SENTINEL = Symbol("cloverOptimize.provideProbeSentinel");
const hasOwn = Object.prototype.hasOwnProperty;

type ProviderEntry
    = | { kind: "reactive"; outKey: PropertyKey; propKey: PropertyKey }
        | { kind: "direct"; outKey: PropertyKey; propKey: PropertyKey }
        | { kind: "fallback"; fn: (this: any) => any; outKey: PropertyKey | null };

export function installFlatVueInject(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
    vueRuntime: VueRuntimeBox,
): HookHandleLike[] {
    class LazyProvideRef {
        readonly __v_isRef = true;
        readonly __v_isReadonly = true;
        private readonly _vm: any;
        private readonly _k: PropertyKey;
        private _c: { value: unknown } | undefined;

        constructor(vm: any, propKey: PropertyKey) {
            this._vm = vm;
            this._k = propKey;
            this._c = undefined;
        }

        get value(): unknown {
            let c = this._c;
            if (c === undefined) {
                const vm = this._vm;
                const k = this._k;
                const createComputed = vueRuntime.computed;
                if (createComputed) {
                    c = createComputed(() => vm[k]);
                    this._c = c;
                    stats.lazyProvidesMaterialized++;
                }
                else {
                    return vm[k];
                }
            }
            return c!.value;
        }
    }

    let probeLastReadKey: PropertyKey | null = null;
    let probeReadCount = 0;
    const probeVm = new Proxy(Object.create(null) as Record<PropertyKey, unknown>, {
        get(_target, prop) {
            probeLastReadKey = prop;
            probeReadCount++;
            return PROBE_SENTINEL;
        },
    });

    function classifyProvider(singleProvider: (this: any) => any, propKey: PropertyKey): ProviderEntry {
        probeLastReadKey = null;
        probeReadCount = 0;
        try {
            const sample = singleProvider.call(probeVm);
            if (sample && typeof sample === "object") {
                const keys = Reflect.ownKeys(sample);
                if (keys.length === 1) {
                    const outKey = keys[0];
                    const val = sample[outKey];
                    if (val && typeof val === "object" && val.__v_isRef === true) {
                        return { kind: "reactive", outKey, propKey };
                    }
                    if (val === PROBE_SENTINEL && probeReadCount === 1 && probeLastReadKey === propKey) {
                        return { kind: "direct", outKey, propKey };
                    }
                }
            }
        }
        catch {}
        return { kind: "fallback", fn: singleProvider, outKey: null };
    }

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "vue.flatInjectData",
                script: SCRIPT_GLOB.APP,
                arity: 2,
                readsProps: ["data"],
                writesProps: ["data"],
                hasChildren: [
                    {
                        arity: 0,
                        readsProps: ["from", "default"],
                    },
                ],
                policy: "all",
            },
            detour(orig, options, propKey) {
                if (!options || typeof options !== "object") {
                    return orig(options, propKey);
                }
                const probe: { data: any } = { data: EMPTY_DATA };
                orig(probe, propKey);
                const singleGetter = probe.data;
                if (typeof singleGetter !== "function") {
                    return orig(options, propKey);
                }

                let list: Array<[PropertyKey, (this: any) => any]>;
                if (hasOwn.call(options, INJECT_LIST_SYM)) {
                    list = options[INJECT_LIST_SYM];
                }
                else {
                    list = [];
                    const baseData = options.data;
                    Object.defineProperty(options, INJECT_LIST_SYM, {
                        value: list,
                        configurable: true,
                        enumerable: false,
                    });
                    options.data = function (this: any, ...args: any[]) {
                        const res = typeof baseData === "function"
                            ? baseData.apply(this, args) || {}
                            : {};
                        for (let i = 0; i < list.length; i++) {
                            const entry = list[i];
                            const injectedObj = entry[1].call(this);
                            res[entry[0]] = injectedObj[entry[0]];
                        }
                        stats.flatInjectMounts++;
                        return res;
                    };
                }
                list.push([propKey, singleGetter]);
            },
        },
        {
            target: {
                label: "vue.flatProvide",
                script: SCRIPT_GLOB.APP,
                arity: 2,
                readsProps: ["provide"],
                writesProps: ["provide"],
                hasChildren: [
                    {
                        arity: 0,
                        readsProps: ["to", "reactive"],
                    },
                ],
                policy: "all",
            },
            detour(orig, options, propKey) {
                if (!options || typeof options !== "object") {
                    return orig(options, propKey);
                }
                const probe: { provide: any } = { provide: EMPTY_OBJ };
                orig(probe, propKey);
                const singleProvider = probe.provide;
                if (typeof singleProvider !== "function") {
                    return orig(options, propKey);
                }

                let list: ProviderEntry[];
                if (hasOwn.call(options, PROVIDE_LIST_SYM)) {
                    list = options[PROVIDE_LIST_SYM];
                }
                else {
                    list = [];
                    const baseProvide = options.provide;
                    Object.defineProperty(options, PROVIDE_LIST_SYM, {
                        value: list,
                        configurable: true,
                        enumerable: false,
                    });
                    options.provide = function (this: any) {
                        const res: Record<PropertyKey, unknown>
                            = typeof baseProvide === "function"
                                ? {
                                        ...baseProvide.call(this),
                                    }
                                : baseProvide && typeof baseProvide === "object"
                                    ? { ...baseProvide }
                                    : {};
                        let lazyCount = 0;
                        for (let i = 0; i < list.length; i++) {
                            const entry = list[i];
                            if (entry.kind === "reactive") {
                                res[entry.outKey] = new LazyProvideRef(this, entry.propKey);
                                lazyCount++;
                            }
                            else if (entry.kind === "direct") {
                                res[entry.outKey] = this[entry.propKey];
                            }
                            else {
                                const out = entry.fn.call(this);
                                let outKey = entry.outKey;
                                if (outKey === null) {
                                    const keys = Reflect.ownKeys(out);
                                    if (keys.length > 0) {
                                        outKey = keys[0];
                                        entry.outKey = outKey;
                                    }
                                }
                                if (outKey !== null) {
                                    res[outKey] = out[outKey];
                                }
                            }
                        }
                        stats.flatProvideMounts++;
                        if (lazyCount > 0) {
                            stats.lazyProvidesDeferred += lazyCount;
                        }
                        return res;
                    };
                }
                list.push(classifyProvider(singleProvider, propKey));
            },
        },
    ];

    return batcher.inlineAll(specs, { watchFutureScripts: true });
}
