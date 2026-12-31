import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const MAX_AVATAR_CACHE = 2048;
const MAX_URL_CACHE = 2048;

export function installAvatarCache(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const loadedAvatars = new Set<string>();
    const formattedUrlCache = new Map<string, string>();

    function markLoaded(url: string): void {
        if (loadedAvatars.has(url)) {
            loadedAvatars.delete(url);
        }
        else if (loadedAvatars.size >= MAX_AVATAR_CACHE) {
            const oldest = loadedAvatars.values().next().value;
            if (oldest !== undefined) loadedAvatars.delete(oldest);
        }
        loadedAvatars.add(url);
    }

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "avatar.onAvatarPathChange",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                readsProps: ["complete", "width"],
                writesProps: ["hasLoad", "onload", "onerror", "src"],
                callsMethods: ["isWaitLoad", "handleLoad"],
                policy: "all",
            },
            detour(_orig, url) {
                if (!url) {
                    return;
                }
                if (loadedAvatars.has(url)) {
                    stats.avatarLoadCacheHits++;
                    this.src = url;
                    this.hasLoad = true;
                    this.loadError = false;
                    this.load();
                    return;
                }
                stats.avatarLoadCacheMisses++;
                const waitLoad = this.isWaitLoad(url);
                if (!waitLoad) {
                    this.src = url;
                }
                this.hasLoad = false;
                const img = new Image();
                img.onload = () => {
                    img.onload = null;
                    img.onerror = null;
                    markLoaded(url);
                    this.load();
                    if (url === this.avatarPath) {
                        this.handleLoad(url, waitLoad);
                    }
                };
                img.onerror = () => {
                    img.onload = null;
                    img.onerror = null;
                    loadedAvatars.delete(url);
                    this.loadError = true;
                    if (this.updatedCachePath && this.updatedCachePath === url) {
                        this.triggerGetAvatarUrl();
                    }
                };
                img.src = url;
                if (img.complete && img.naturalWidth > 0) {
                    img.onload = null;
                    img.onerror = null;
                    markLoaded(url);
                    this.load();
                    this.handleLoad(url, waitLoad);
                }
            },
        },
        {
            target: {
                label: "avatar.formatUrl",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: ["'", "%27"],
                callsMethods: ["replaceAll"],
                policy: "all",
            },
            detour(orig, raw) {
                if (!raw || typeof raw !== "string") {
                    return "";
                }
                const hit = formattedUrlCache.get(raw);
                if (hit !== undefined) {
                    stats.avatarUrlCacheHits++;
                    return hit;
                }
                const formatted = orig(raw) as string;
                if (formattedUrlCache.size >= MAX_URL_CACHE) {
                    const oldest = formattedUrlCache.keys().next().value;
                    if (oldest !== undefined) formattedUrlCache.delete(oldest);
                }
                formattedUrlCache.set(raw, formatted);
                return formatted;
            },
        },
    ];

    return batcher.inlineAll(specs, { watchFutureScripts: true });
}
