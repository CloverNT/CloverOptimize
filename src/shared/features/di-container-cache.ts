import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { JsHookBatcher } from "../jshook-batch";
import type { HookHandleLike, SharedHookStats } from "../types";
import { LAZY_INJECT_SYM, SCRIPT_GLOB } from "../constants";

const hasOwn = Object.prototype.hasOwnProperty;
const sharedValDesc: PropertyDescriptor = {
    value: undefined,
    writable: true,
    configurable: true,
    enumerable: false,
};

const GROUP_STORE_MANUAL_GETTERS = [
    "contactStore",
    "groupMembersStore",
    "groupMemberAuthStore",
] as const;

interface ContainerCacheEntry {
    epoch: number;
    instances: Map<unknown, unknown>;
    eternal: Set<unknown>;
    untracked: Set<unknown>;
}

interface ConsumerCacheEntry {
    epoch: number;
    bound: Set<unknown>;
}

export interface DiContainerCacheOptions {
    containerScript: string;
    helperScript?: string;
    enableReactiveModuleUnlock?: boolean;
    enableGroupStoreMemoize?: boolean;
    stats: SharedHookStats;
}

function defineDiOwnVal(target: object, key: PropertyKey, val: unknown): boolean {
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

export function installDiContainerCache(
    batcher: JsHookBatcher,
    options: DiContainerCacheOptions,
): HookHandleLike[] {
    const {
        containerScript,
        helperScript,
        enableReactiveModuleUnlock = false,
        enableGroupStoreMemoize = false,
        stats,
    } = options;

    let cacheEpoch = 1;
    const containerCaches = new WeakMap<object, ContainerCacheEntry>();
    const consumerCaches = new WeakMap<object, ConsumerCacheEntry>();
    const simpleIdAssigned = new WeakSet<object>();
    let eternalInstances = new WeakSet<object>();
    const serviceLazyDescsByProto = new WeakMap<object, PropertyDescriptorMap | null>();
    const memoizedServiceTargets = new WeakSet<object>();
    const patchedGroupStoreProtos = new WeakSet<object>();

    function collectServiceLazyInjectDescs(proto: object): PropertyDescriptorMap | null {
        const cached = serviceLazyDescsByProto.get(proto);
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
                        get(this: Record<string, unknown>) {
                            const svc = rawGet.call(this);
                            if (
                                svc
                                && (typeof svc === "object" || typeof svc === "function")
                                && eternalInstances.has(svc as object)
                                && this
                                && typeof this === "object"
                            ) {
                                const rawTarget = (this.__v_raw as object | undefined) || this;
                                if (defineDiOwnVal(rawTarget, key, svc)) {
                                    stats.diServiceLazyInjectMemoized++;
                                }
                            }
                            return svc;
                        },
                        set(this: Record<string, unknown>, val: unknown) {
                            if (this && typeof this === "object") {
                                const rawTarget = (this.__v_raw as object | undefined) || this;
                                defineDiOwnVal(rawTarget, key, val);
                            }
                        },
                    };
                }
            }
            cur = Object.getPrototypeOf(cur);
        }
        serviceLazyDescsByProto.set(proto, descs);
        return descs;
    }

    function outfitServiceLazyInjects(inst: unknown): void {
        if (!inst || typeof inst !== "object" || Array.isArray(inst)) return;
        const rawTarget = ((inst as Record<string, unknown>).__v_raw as object | undefined) || inst;
        if (!rawTarget || typeof rawTarget !== "object" || memoizedServiceTargets.has(rawTarget)) {
            return;
        }
        memoizedServiceTargets.add(rawTarget);
        if (!Object.isExtensible(rawTarget)) {
            return;
        }
        const proto = Object.getPrototypeOf(rawTarget);
        if (!proto || proto === Object.prototype) {
            return;
        }
        const descs = collectServiceLazyInjectDescs(proto);
        if (descs) {
            for (const key in descs) {
                try {
                    const own = Object.getOwnPropertyDescriptor(rawTarget, key);
                    if (own && !own.configurable) continue;
                    Object.defineProperty(rawTarget, key, descs[key]);
                }
                catch {}
            }
        }
    }

    function patchGroupStoreProto(proto: object): void {
        if (patchedGroupStoreProtos.has(proto)) return;
        patchedGroupStoreProtos.add(proto);
        for (const prop of GROUP_STORE_MANUAL_GETTERS) {
            let owner: object | null = proto;
            let desc: PropertyDescriptor | undefined;
            while (owner && owner !== Object.prototype) {
                desc = Object.getOwnPropertyDescriptor(owner, prop);
                if (desc) break;
                owner = Object.getPrototypeOf(owner);
            }
            if (!owner || !desc || !desc.configurable || typeof desc.get !== "function") {
                continue;
            }
            const rawGet = desc.get;
            const rawSet = desc.set;
            try {
                Object.defineProperty(owner, prop, {
                    configurable: true,
                    enumerable: desc.enumerable,
                    get(this: Record<string, unknown>) {
                        const svc = rawGet.call(this);
                        if (
                            svc
                            && (typeof svc === "object" || typeof svc === "function")
                            && eternalInstances.has(svc as object)
                            && this
                            && typeof this === "object"
                        ) {
                            const rawTarget = (this.__v_raw as object | undefined) || this;
                            if (
                                rawTarget
                                && typeof rawTarget === "object"
                                && !hasOwn.call(rawTarget, "constructor")
                                && defineDiOwnVal(rawTarget, prop, svc)
                            ) {
                                stats.diManualGetterMemoized++;
                            }
                        }
                        return svc;
                    },
                    set: rawSet,
                });
            }
            catch {}
        }
    }

    function getContainerEntry(container: object): ContainerCacheEntry {
        let entry = containerCaches.get(container);
        if (!entry || entry.epoch !== cacheEpoch) {
            entry = {
                epoch: cacheEpoch,
                instances: new Map(),
                eternal: new Set(),
                untracked: new Set(),
            };
            containerCaches.set(container, entry);
        }
        return entry;
    }

    function getConsumerSet(consumer: object): Set<unknown> {
        let entry = consumerCaches.get(consumer);
        if (!entry || entry.epoch !== cacheEpoch) {
            entry = {
                epoch: cacheEpoch,
                bound: new Set(),
            };
            consumerCaches.set(consumer, entry);
        }
        return entry.bound;
    }

    function bumpEpoch(): void {
        cacheEpoch++;
        eternalInstances = new WeakSet();
    }

    function isEternalService(container: any, serviceId: unknown): boolean {
        try {
            const info
                = typeof container.getServiceInfo === "function"
                    ? container.getServiceInfo(serviceId)
                    : container.serviceInfos && container.serviceInfos.get(serviceId);
            if (info && (info.keepAlive || info.untracked)) {
                return true;
            }
            if (!info && container.root && container.root !== container) {
                const rootInfo
                    = typeof container.root.getServiceInfo === "function"
                        ? container.root.getServiceInfo(serviceId)
                        : container.root.serviceInfos && container.root.serviceInfos.get(serviceId);
                if (rootInfo && (rootInfo.keepAlive || rootInfo.untracked)) {
                    return true;
                }
            }
        }
        catch {}
        return false;
    }

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "di.Yt.get",
                script: containerScript,
                arity: 2,
                readsProps: ["serviceInfos", "root", "globalSingleton"],
                callsMethods: [
                    "isRoot",
                    "prepareService",
                    "buildingRelationships",
                    "rebindService",
                    "getInstanceFromContainer",
                ],
                policy: "all",
            },
            detour(orig, serviceId, consumer) {
                if (!this || !serviceId) {
                    return orig(serviceId, consumer);
                }
                const entry = getContainerEntry(this);
                if (entry.instances.has(serviceId)) {
                    if (entry.eternal.has(serviceId)) {
                        stats.diCacheHits++;
                        stats.diEternalHits++;
                        return entry.instances.get(serviceId);
                    }
                    if (consumer === false) {
                        stats.diCacheHits++;
                        return entry.instances.get(serviceId);
                    }
                    if (consumer && (typeof consumer === "object" || typeof consumer === "function")) {
                        const bound = getConsumerSet(consumer);
                        if (bound.has(serviceId)) {
                            stats.diCacheHits++;
                            return entry.instances.get(serviceId);
                        }
                    }
                    else if (!consumer && entry.untracked.has(serviceId)) {
                        stats.diCacheHits++;
                        return entry.instances.get(serviceId);
                    }
                }

                stats.diCacheMisses++;
                const epochBefore = cacheEpoch;
                const inst = orig(serviceId, consumer);
                if (inst !== undefined && inst !== null && cacheEpoch === epochBefore) {
                    const cur = getContainerEntry(this);
                    cur.instances.set(serviceId, inst);
                    const isObjOrFn = typeof inst === "object" || typeof inst === "function";
                    if (isEternalService(this, serviceId)) {
                        cur.eternal.add(serviceId);
                        if (isObjOrFn) {
                            eternalInstances.add(inst);
                            if (inst.__v_raw && typeof inst.__v_raw === "object") {
                                eternalInstances.add(inst.__v_raw);
                            }
                        }
                    }
                    else if (consumer && (typeof consumer === "object" || typeof consumer === "function")) {
                        getConsumerSet(consumer).add(serviceId);
                    }
                    else if (!consumer && consumer !== false) {
                        cur.untracked.add(serviceId);
                        cur.eternal.add(serviceId);
                        if (isObjOrFn) {
                            eternalInstances.add(inst);
                            if (inst.__v_raw && typeof inst.__v_raw === "object") {
                                eternalInstances.add(inst.__v_raw);
                            }
                        }
                    }
                    outfitServiceLazyInjects(inst);
                }
                return inst;
            },
        },
        {
            target: {
                label: "di.Yt.cleanService",
                script: containerScript,
                arity: 1,
                readsProps: [
                    "serviceInfos",
                    "untracked",
                    "cleanTimer",
                    "container",
                    "cleanupDelay",
                ],
                callsMethods: ["dispose", "updateServiceInfo"],
                policy: "all",
            },
            detour(orig, id) {
                bumpEpoch();
                return orig(id);
            },
        },
        {
            target: {
                label: "di.Yt.unbind",
                script: containerScript,
                arity: 1,
                readsProps: ["serviceInfos"],
                callsMethods: ["cleanService", "delete"],
                policy: "all",
            },
            detour(orig, id) {
                bumpEpoch();
                return orig(id);
            },
        },
        {
            target: {
                label: "di.Yt.unbindAll",
                script: containerScript,
                arity: 0,
                readsProps: ["serviceInfos", "container"],
                callsMethods: ["forEach", "clear", "unbindAll"],
                policy: "all",
            },
            detour(orig) {
                bumpEpoch();
                return orig();
            },
        },
        {
            target: {
                label: "di.Yt.dispose",
                script: containerScript,
                arity: 2,
                readsProps: ["size"],
                callsMethods: ["forEach"],
                hasChildren: [
                    {
                        arity: 1,
                        callsMethods: ["reduceRetainCount"],
                    },
                ],
                policy: "all",
            },
            detour(orig, target, name) {
                if (target && (typeof target === "object" || typeof target === "function")) {
                    consumerCaches.delete(target);
                }
                return orig(target, name);
            },
        },
    ];

    if (helperScript) {
        specs.push({
            target: {
                label: "di.setInstanceSimpleIdentifier",
                script: helperScript,
                arity: 2,
                hasStrings: ["anonymous"],
                callsMethods: ["toString", "Symbol"],
                policy: "all",
            },
            detour(orig, target, fallback) {
                if (target && (typeof target === "object" || typeof target === "function")) {
                    if (simpleIdAssigned.has(target)) {
                        stats.diSimpleIdSkips++;
                        return;
                    }
                    simpleIdAssigned.add(target);
                }
                return orig(target, fallback);
            },
        });
    }

    if (enableReactiveModuleUnlock) {
        specs.push({
            target: {
                label: "di.reactiveModule.collectGetters",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                isArrow: false,
                isAsync: false,
                callsMethods: ["getOwnPropertyDescriptors", "entries", "getPrototypeOf"],
                policy: "all",
            },
            detour(orig, proto) {
                const map = orig(proto);
                if (map instanceof Map) {
                    map.forEach((desc: PropertyDescriptor | undefined, key: unknown) => {
                        if (
                            desc
                            && !desc.configurable
                            && typeof desc.get === "function"
                            && desc.set === undefined
                            && (desc.get as unknown as Record<symbol, unknown>)[LAZY_INJECT_SYM] === true
                        ) {
                            map.set(key, {
                                get: desc.get,
                                set: undefined,
                                enumerable: desc.enumerable,
                                configurable: true,
                            });
                            stats.diReactiveLazyUnlocked++;
                        }
                    });
                }
                return map;
            },
        });
    }

    if (enableGroupStoreMemoize) {
        specs.push({
            target: {
                label: "di.groupStore.created",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                callsMethods: [
                    "addBulletinChangeListener",
                    "addEssenceMsgListener",
                    "addGroupBulletinRemindNotifyListener",
                    "addGroupMemberLevelNameChangeListener",
                ],
                policy: "all",
            },
            detour(orig) {
                if (this && typeof this === "object") {
                    const raw = this.__v_raw || this;
                    const proto = Object.getPrototypeOf(raw);
                    if (proto && proto !== Object.prototype) {
                        patchGroupStoreProto(proto);
                    }
                }
                return orig();
            },
        });
    }

    return batcher.inlineAll(specs, { watchFutureScripts: true });
}
