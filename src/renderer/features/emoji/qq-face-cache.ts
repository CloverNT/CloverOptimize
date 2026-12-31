import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

interface CachedStoreEntry {
    mapRef: object;
    ver: number;
    value: any;
}

export function installQqFaceStoreCache(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    let emojiMapVersion = 0;

    const mapperCidCache = new WeakMap<object, CachedStoreEntry>();
    const faceName2IdCache = new WeakMap<object, CachedStoreEntry>();
    const faceNamesSortedCache = new WeakMap<object, CachedStoreEntry>();
    const faceTextRegCache = new WeakMap<object, CachedStoreEntry>();
    const faceTextRegGCache = new WeakMap<object, CachedStoreEntry>();

    function getCachedByStdMap(
        store: any,
        cache: WeakMap<object, CachedStoreEntry>,
        orig: () => any,
    ): any {
        const mapRef = store?.emojiStore?.stdEmojiMap;
        if (!mapRef || typeof mapRef !== "object") {
            return orig();
        }
        const ver = emojiMapVersion;
        const hit = cache.get(store);
        if (hit && hit.mapRef === mapRef && hit.ver === ver) {
            stats.qqFaceCacheHits++;
            return hit.value;
        }
        const val = orig();
        cache.set(store, { mapRef, ver, value: val });
        return val;
    }

    function getCachedByQqMap(
        store: any,
        cache: WeakMap<object, CachedStoreEntry>,
        orig: () => any,
        resetLastIndex: boolean,
    ): any {
        const mapRef = store?.emojiStore?.qqEmojiMap;
        if (!mapRef || typeof mapRef !== "object") {
            return orig();
        }
        const ver = emojiMapVersion;
        const hit = cache.get(store);
        if (hit && hit.mapRef === mapRef && hit.ver === ver) {
            stats.qqFaceCacheHits++;
            if (resetLastIndex && hit.value) {
                hit.value.lastIndex = 0;
            }
            return hit.value;
        }
        const val = orig();
        cache.set(store, { mapRef, ver, value: val });
        return val;
    }

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "qqFace.setEmojiPathInfo",
                script: SCRIPT_GLOB.APP,
                arity: 2,
                readsProps: ["emojiId", "qqEmojiMap", "stdEmojiMap"],
                callsMethods: ["pathInfo2Paths", "entries", "forEach"],
                policy: "all",
            },
            detour(orig, a0, a1) {
                if (a1) {
                    emojiMapVersion++;
                }
                return orig(a0, a1);
            },
        },
        {
            target: {
                label: "qqFace.mapperQQEmojiId",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["mapperQQEmoji"],
                callsMethods: ["fromEntries", "values", "map"],
                policy: "all",
            },
            detour(orig) {
                return getCachedByStdMap(this, mapperCidCache, orig);
            },
        },
        {
            target: {
                label: "qqFace.faceName2Id",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["dataMap"],
                callsMethods: ["fromEntries"],
                policy: "all",
            },
            detour(orig) {
                return getCachedByQqMap(this, faceName2IdCache, orig, false);
            },
        },
        {
            target: {
                label: "qqFace.faceNamesSorted",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["faceName2Id"],
                callsMethods: ["keys", "sort"],
                policy: "all",
            },
            detour(orig) {
                return getCachedByQqMap(this, faceNamesSortedCache, orig, false);
            },
        },
        {
            target: {
                label: "qqFace.faceTextReg",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                hasStrings: ["\x14/(?:", "|"],
                readsProps: ["faceNamesSorted"],
                callsMethods: ["map", "join"],
                policy: "all",
            },
            detour(orig) {
                return getCachedByQqMap(this, faceTextRegCache, orig, false);
            },
        },
        {
            target: {
                label: "qqFace.faceTextRegG",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                hasStrings: ["\x14/(", "g"],
                readsProps: ["faceNamesSorted"],
                callsMethods: ["map", "join"],
                policy: "all",
            },
            detour(orig) {
                return getCachedByQqMap(this, faceTextRegGCache, orig, true);
            },
        },
    ];

    return batcher.inlineAll(specs, { watchFutureScripts: true });
}
