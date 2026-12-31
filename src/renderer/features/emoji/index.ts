import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { installImageLazyDefault } from "./img-defer";
import { installEmojiPanelRender } from "./panel-render";
import { installTooltipV2Lazy } from "./tooltip-lazy";

export { installQqFaceStoreCache } from "./qq-face-cache";
export { installStickerDecryptCache } from "./sticker-decrypt-cache";

export function installEmojiPanelOptimize(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    return [
        ...installEmojiPanelRender(batcher, stats),
        ...installTooltipV2Lazy(batcher, stats),
        ...installImageLazyDefault(batcher, stats),
    ];
}
