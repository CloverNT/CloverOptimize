import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const MAX_CACHE_ENTRIES = 24;
const MAX_CACHE_BYTES = 2 * 1024 * 1024;
const HIDDEN_CLEAR_DELAY_MS = 10_000;

interface NativeBase64Uint8ArrayCtor {
    fromBase64?: (input: string) => Uint8Array;
}

interface NativeBase64Uint8Array extends Uint8Array {
    toBase64?: () => string;
}

export function installStickerDecryptCache(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const handles: HookHandleLike[] = [];
    const cache = new Map<string, string>();
    const inflight = new Map<string, Promise<unknown>>();
    let cacheBytes = 0;

    function clearCache(): void {
        cache.clear();
        cacheBytes = 0;
    }

    function lruGet(key: string): string | undefined {
        const val = cache.get(key);
        if (val !== undefined) {
            cache.delete(key);
            cache.set(key, val);
        }
        return val;
    }

    function lruSet(key: string, val: string): void {
        const valBytes = val.length;
        if (valBytes > MAX_CACHE_BYTES) {
            return;
        }
        const prev = cache.get(key);
        if (prev !== undefined) {
            cacheBytes -= prev.length;
            cache.delete(key);
        }
        while (cache.size >= MAX_CACHE_ENTRIES || (cache.size > 0 && cacheBytes + valBytes > MAX_CACHE_BYTES)) {
            const oldestKey = cache.keys().next().value;
            if (oldestKey === undefined) break;
            const oldestVal = cache.get(oldestKey);
            cache.delete(oldestKey);
            if (oldestVal) {
                cacheBytes -= oldestVal.length;
            }
        }
        cache.set(key, val);
        cacheBytes += valBytes;
    }

    if (typeof document !== "undefined" && typeof document.addEventListener === "function") {
        let hideTimer: ReturnType<typeof setTimeout> | null = null;
        const onVisibilityChange = (): void => {
            if (hideTimer !== null) {
                clearTimeout(hideTimer);
                hideTimer = null;
            }
            if (document.hidden && cache.size > 0) {
                hideTimer = setTimeout(() => {
                    hideTimer = null;
                    if (document.hidden) {
                        clearCache();
                    }
                }, HIDDEN_CLEAR_DELAY_MS);
            }
        };
        document.addEventListener("visibilitychange", onVisibilityChange);
        handles.push({
            remove() {
                document.removeEventListener("visibilitychange", onVisibilityChange);
                if (hideTimer !== null) {
                    clearTimeout(hideTimer);
                    hideTimer = null;
                }
                clearCache();
                inflight.clear();
            },
        });
    }
    else {
        handles.push({
            remove() {
                clearCache();
                inflight.clear();
            },
        });
    }

    const u8Proto = Uint8Array.prototype as NativeBase64Uint8Array;
    const u8Ctor = Uint8Array as unknown as NativeBase64Uint8ArrayCtor;
    const hasNativeToBase64 = typeof u8Proto.toBase64 === "function";
    const hasNativeFromBase64 = typeof u8Ctor.fromBase64 === "function";

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "sticker.decryptStickerFile",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                isAsync: true,
                hasStrings: ["data:image/gif;base64,", "[rich-media/MarketFaceServices]"],
                callsMethods: [
                    "readFile",
                    "decryptStickerData",
                    "from",
                    "fromByteArray",
                ],
                policy: "all",
            },
            detour(orig, filePath) {
                if (typeof filePath !== "string" || !filePath) {
                    return orig(filePath);
                }
                const hit = lruGet(filePath);
                if (hit !== undefined) {
                    stats.stickerCacheHits++;
                    return Promise.resolve(hit);
                }
                const pending = inflight.get(filePath);
                if (pending) {
                    stats.stickerCacheHits++;
                    return pending;
                }
                stats.stickerCacheMisses++;
                const promise = Promise.resolve(orig(filePath)).then(
                    (res) => {
                        inflight.delete(filePath);
                        if (typeof res === "string" && res.length > 0) {
                            lruSet(filePath, res);
                        }
                        return res;
                    },
                    (err) => {
                        inflight.delete(filePath);
                        throw err;
                    },
                );
                inflight.set(filePath, promise);
                return promise;
            },
        },
    ];

    if (hasNativeToBase64) {
        specs.push({
            target: {
                label: "base64js.fromByteArray",
                script: SCRIPT_GLOB.BASE64_JS,
                arity: 1,
                hasStrings: ["==", "="],
                callsMethods: ["push", "join"],
                policy: "all",
            },
            detour(orig, bytes) {
                if (bytes instanceof Uint8Array) {
                    stats.base64NativeFast++;
                    return (bytes as NativeBase64Uint8Array).toBase64!();
                }
                if (Array.isArray(bytes)) {
                    stats.base64NativeFast++;
                    return (new Uint8Array(bytes) as NativeBase64Uint8Array).toBase64!();
                }
                return orig(bytes);
            },
        });
    }

    if (hasNativeFromBase64) {
        specs.push({
            target: {
                label: "base64js.toByteArray",
                script: SCRIPT_GLOB.BASE64_JS,
                arity: 1,
                callsMethods: ["charCodeAt"],
                policy: "all",
            },
            detour(orig, str) {
                if (
                    typeof str === "string"
                    && str.length % 4 === 0
                    && !str.includes("-")
                    && !str.includes("_")
                ) {
                    try {
                        const res = u8Ctor.fromBase64!(str);
                        stats.base64NativeFast++;
                        return res;
                    }
                    catch {}
                }
                return orig(str);
            },
        });
    }

    handles.push(...batcher.inlineAll(specs, { watchFutureScripts: true }));
    return handles;
}
