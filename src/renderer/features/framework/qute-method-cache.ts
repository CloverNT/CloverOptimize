import type { RendererJsStats } from "../../../shared";
import { LAZY_INJECT_SYM } from "../../../shared";

const QUTE_SKIP_METHODS = new Set<string>([
    "constructor",
    "render",
    "created",
    "mounted",
    "unmounted",
    "update",
    "destroy",
    "rerender",
    "hydrate",
    "bindEvents",
    "unbindEvents",
    "getValidFirstChildNode",
    "getSlot",
    "getTemplate",
]);

const hasOwn = Object.prototype.hasOwnProperty;
const sharedValDesc: PropertyDescriptor = {
    configurable: true,
    enumerable: false,
    writable: true,
    value: undefined,
};

export interface ParsedEventKey {
    eventName: string;
    modifiers: string[];
    options: AddEventListenerOptions | undefined;
    prevent: boolean;
    stop: boolean;
}

export interface QutePropDef {
    propName: string;
    propertyKey: string;
    defaultValue: unknown;
}

function defineQuteOwnVal(target: object, key: PropertyKey, val: unknown): boolean {
    try {
        sharedValDesc.value = val;
        Object.defineProperty(target, key, sharedValDesc);
        return true;
    }
    catch {
        return false;
    }
    finally {
        sharedValDesc.value = undefined;
    }
}

function hasOverrideBetween(startProto: object | null, ownerProto: object, key: string): boolean {
    let cur = startProto;
    while (cur && cur !== ownerProto && cur !== Object.prototype) {
        if (hasOwn.call(cur, key)) {
            return true;
        }
        cur = Object.getPrototypeOf(cur);
    }
    return false;
}

export interface QuteRuntimeCache {
    ensureLazyProto: (proto: object) => void;
    hasTransformedProto: (proto: object) => boolean;
    collectLazyInjectDescs: (proto: object) => PropertyDescriptorMap | null;
    getCtorPropDefs: (ctor: object) => QutePropDef[] | null | undefined;
    parseEventKeyFast: (rawKey: string) => ParsedEventKey;
    wrapEventHandler: (fn: (...args: any[]) => any, parsed: ParsedEventKey, host: unknown) => EventListener;
    restoreAll: () => void;
}

export function createQuteRuntimeCache(stats: RendererJsStats): QuteRuntimeCache {
    const transformedProtos = new WeakSet<object>();
    const lazyInjectDescsByProto = new WeakMap<object, PropertyDescriptorMap | null>();
    const restoredDescriptors: Array<[object, string, PropertyDescriptor]> = [];
    const ctorPropsCache = new WeakMap<object, QutePropDef[] | null>();
    const eventKeyCache = new Map<string, ParsedEventKey>();
    let propMetaSym: symbol | null = null;

    function collectLazyInjectDescs(proto: object): PropertyDescriptorMap | null {
        const cached = lazyInjectDescsByProto.get(proto);
        if (cached !== undefined) {
            return cached;
        }
        let descs: PropertyDescriptorMap | null = null;
        let cur: object | null = proto;
        const seen = new Set<string>();
        while (cur && cur !== Object.prototype) {
            const names = Object.getOwnPropertyNames(cur);
            for (let i = 0; i < names.length; i++) {
                const key = names[i];
                if (seen.has(key)) continue;
                seen.add(key);
                const desc = Object.getOwnPropertyDescriptor(cur, key);
                if (
                    desc
                    && typeof desc.get === "function"
                    && desc.set === undefined
                    && (desc.get as unknown as Record<symbol, unknown>)[LAZY_INJECT_SYM] === true
                ) {
                    const rawGet = desc.get;
                    if (!descs) descs = Object.create(null) as PropertyDescriptorMap;
                    descs[key] = {
                        configurable: true,
                        enumerable: false,
                        get(this: unknown) {
                            const svc = rawGet.call(this);
                            if (svc !== undefined && this && typeof this === "object") {
                                if (defineQuteOwnVal(this, key, svc)) {
                                    stats.nonVueLazyInjectMemoized++;
                                }
                            }
                            return svc;
                        },
                        set(this: unknown, val: unknown) {
                            if (this && typeof this === "object") {
                                defineQuteOwnVal(this, key, val);
                            }
                        },
                    };
                }
            }
            cur = Object.getPrototypeOf(cur);
        }
        lazyInjectDescsByProto.set(proto, descs);
        return descs;
    }

    function ensureLazyProto(proto: object): void {
        let cur: object | null = proto;
        while (cur && cur !== Object.prototype) {
            if (transformedProtos.has(cur)) {
                return;
            }
            transformedProtos.add(cur);
            stats.quteLazyProtoSetups++;
            const ownerProto = cur;
            const names = Object.getOwnPropertyNames(ownerProto);
            for (let i = 0; i < names.length; i++) {
                const key = names[i];
                if (QUTE_SKIP_METHODS.has(key)) {
                    continue;
                }
                const desc = Object.getOwnPropertyDescriptor(ownerProto, key);
                if (
                    !desc
                    || !desc.configurable
                    || typeof desc.value !== "function"
                    || desc.get
                    || desc.set
                ) {
                    continue;
                }
                const origFn = desc.value as (...args: any[]) => any;
                restoredDescriptors.push([ownerProto, key, desc]);
                Object.defineProperty(ownerProto, key, {
                    configurable: true,
                    enumerable: desc.enumerable,
                    get(this: unknown) {
                        if (this === ownerProto || this === null || this === undefined) {
                            return origFn;
                        }
                        stats.quteLazyMethodBinds++;
                        const bound = origFn.bind(this);
                        const selfProto = Object.getPrototypeOf(this);
                        if (
                            selfProto === ownerProto
                            || !hasOverrideBetween(selfProto, ownerProto, key)
                        ) {
                            defineQuteOwnVal(this, key, bound);
                        }
                        return bound;
                    },
                    set(this: unknown, val: unknown) {
                        if (this === ownerProto) {
                            Object.defineProperty(ownerProto, key, {
                                configurable: true,
                                enumerable: desc.enumerable,
                                writable: true,
                                value: val,
                            });
                            return;
                        }
                        if (this && typeof this === "object") {
                            defineQuteOwnVal(this, key, val);
                        }
                    },
                });
            }
            cur = Object.getPrototypeOf(cur);
        }
    }

    function discoverPropMetaSym(ctor: object): symbol | null {
        let cur: object | null = ctor;
        while (cur && cur !== Function.prototype && cur !== Object.prototype) {
            const syms = Object.getOwnPropertySymbols(cur);
            for (let i = 0; i < syms.length; i++) {
                if (syms[i].description === "prop:metadata") {
                    propMetaSym = syms[i];
                    return propMetaSym;
                }
            }
            cur = Object.getPrototypeOf(cur);
        }
        return null;
    }

    function getCtorPropDefs(ctor: object): QutePropDef[] | null | undefined {
        let defs = ctorPropsCache.get(ctor);
        if (defs !== undefined) {
            return defs;
        }
        if (propMetaSym === null) {
            discoverPropMetaSym(ctor);
        }
        if (propMetaSym === null) {
            return undefined;
        }
        defs = ((ctor as Record<symbol, QutePropDef[] | undefined>)[propMetaSym]) ?? null;
        ctorPropsCache.set(ctor, defs);
        return defs;
    }

    function parseEventKeyFast(rawKey: string): ParsedEventKey {
        let parsed = eventKeyCache.get(rawKey);
        if (parsed !== undefined) {
            return parsed;
        }
        const dot = rawKey.indexOf(".");
        if (dot === -1) {
            parsed = {
                eventName: rawKey,
                modifiers: [],
                options: undefined,
                prevent: false,
                stop: false,
            };
        }
        else {
            const parts = rawKey.split(".");
            const eventName = parts[0];
            const modifiers = parts.slice(1);
            let opts: AddEventListenerOptions | undefined;
            let prevent = false;
            let stop = false;
            for (let i = 0; i < modifiers.length; i++) {
                const m = modifiers[i];
                if (m === "capture") {
                    if (!opts) opts = {};
                    opts.capture = true;
                }
                else if (m === "once") {
                    if (!opts) opts = {};
                    opts.once = true;
                }
                else if (m === "passive") {
                    if (!opts) opts = {};
                    opts.passive = true;
                }
                else if (m === "prevent") {
                    prevent = true;
                }
                else if (m === "stop") {
                    stop = true;
                }
            }
            parsed = {
                eventName,
                modifiers,
                options: opts,
                prevent,
                stop,
            };
        }
        if (eventKeyCache.size < 256) {
            eventKeyCache.set(rawKey, parsed);
        }
        return parsed;
    }

    function wrapEventHandler(
        fn: (...args: any[]) => any,
        parsed: ParsedEventKey,
        host: unknown,
    ): EventListener {
        if (parsed.prevent || parsed.stop) {
            const prevent = parsed.prevent;
            const stop = parsed.stop;
            return function (ev: Event) {
                if (prevent) ev.preventDefault();
                if (stop) ev.stopPropagation();
                return fn.call(host, ev);
            };
        }
        if (typeof fn.name === "string" && fn.name.startsWith("bound ")) {
            stats.quteDoubleBindSkipped++;
            return fn as EventListener;
        }
        return fn.bind(host) as EventListener;
    }

    function restoreAll(): void {
        for (let i = restoredDescriptors.length - 1; i >= 0; i--) {
            const [proto, key, desc] = restoredDescriptors[i];
            try {
                Object.defineProperty(proto, key, desc);
            }
            catch {}
        }
        restoredDescriptors.length = 0;
    }

    return {
        ensureLazyProto,
        hasTransformedProto: proto => transformedProtos.has(proto),
        collectLazyInjectDescs,
        getCtorPropDefs,
        parseEventKeyFast,
        wrapEventHandler,
        restoreAll,
    };
}
