import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

export function installChatCacheCap(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
    maxChats: number,
): HookHandleLike[] {
    const cap = Math.max(1, Math.min(30, Math.round(maxChats || 4)));

    return [
        batcher.inline(
            {
                label: "chatStore.setMsgCache",
                script: SCRIPT_GLOB.APP,
                hasStrings: ["[AIO][ChatStore][setMsgCache]set cache finish-"],
                policy: "all",
            },
            function (orig, action, payload, peerUid) {
                const helper = this?.cacheHelper;
                if (helper && typeof helper.max === "number" && helper.max > cap) {
                    helper.max = cap;
                }
                const res = orig(action, payload, peerUid);
                if (helper && helper.cacheMap instanceof Map && helper.cacheMap.size > cap) {
                    while (helper.cacheMap.size > cap) {
                        const oldestKey = helper.cacheMap.keys().next().value;
                        if (oldestKey === undefined) break;
                        helper.cacheMap.delete(oldestKey);
                        stats.chatStoreCacheTrimmed++;
                    }
                }
                return res;
            },
            { watchFutureScripts: true },
        ),
    ];
}
