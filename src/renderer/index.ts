import type { CloverRendererContext } from "clover:renderer";
import type { HookHandleLike, JsOptimizeConfig, RendererJsStats } from "../shared";
import type { VueRuntimeBox } from "./features/framework/vue-lazy-inject";
import { hasJsHook, jsHook } from "clover:renderer";
import {
    createJsHookBatcher,
    DEFAULT_JS_CONFIG,
    installDiContainerCache,
    installLoggerShortCircuit,
    normalizeJsConfig,
    RENDERER_CONFIG_CACHE_KEY,
    SCRIPT_GLOB,
} from "../shared";
import { cloverOptimizeApi, rendererLog } from "./bridge-client";
import { installBarrierFreeOptimize } from "./features/a11y";
import { installAvatarCache } from "./features/chat/avatar-cache";
import { installChatCacheCap } from "./features/chat/chat-cache-cap";
import { installFastDateFormat } from "./features/chat/fast-date-format";
import { installMsgItemOptimize } from "./features/chat/msg-item-optimize";
import { installRecentContactOptimize } from "./features/chat/recent-contact";
import { installRecognizeTextCache } from "./features/chat/recognize-text-cache";
import { installVlistScrollOptimize } from "./features/chat/vlist-scroll";
import {
    installEmojiPanelOptimize,
    installQqFaceStoreCache,
    installStickerDecryptCache,
} from "./features/emoji";
import { installFlatVueInject } from "./features/framework/flat-vue-inject";
import { installQuteEngineOptimize } from "./features/framework/qute-lifecycle";
import { installVueLazyInjectOptimize } from "./features/framework/vue-lazy-inject";
import { installCssContainment } from "./features/layout/css-containment";
import { installRendererIdleGc } from "./features/layout/idle-gc";
import { installNavDragOptimize } from "./features/layout/nav-drag";
import { installSvgSpriteOptimize } from "./features/layout/svg-sprite-inline";
import { installWindowLeaksFix } from "./features/layout/window-leaks";
import { installDtReportOptimize } from "./features/telemetry/dt-report";
import { installGuildWebviewDefer } from "./features/telemetry/guild-webview";
import { registerCloverOptimizeSettingsPage } from "./ui/settings-page";

function isIgnoredWindow(url: string): boolean {
    const lower = url.toLowerCase();
    return (
        lower.includes("login.html")
        || lower.includes("screenshot.html")
        || lower.startsWith("http://")
        || lower.startsWith("https://")
        || lower.startsWith("about:")
    );
}

function readCachedRendererConfig(): JsOptimizeConfig {
    try {
        const raw = typeof localStorage !== "undefined"
            ? localStorage.getItem(RENDERER_CONFIG_CACHE_KEY)
            : null;
        if (raw) {
            return normalizeJsConfig(JSON.parse(raw) as Record<string, unknown>);
        }
    }
    catch {}
    return structuredClone(DEFAULT_JS_CONFIG);
}

function writeCachedRendererConfig(cfg: JsOptimizeConfig): void {
    try {
        if (typeof localStorage !== "undefined") {
            localStorage.setItem(RENDERER_CONFIG_CACHE_KEY, JSON.stringify(cfg));
        }
    }
    catch {}
}

function createInitialRendererStats(): RendererJsStats {
    return {
        diCacheHits: 0,
        diEternalHits: 0,
        diCacheMisses: 0,
        diSimpleIdSkips: 0,
        diServiceLazyInjectMemoized: 0,
        diReactiveLazyUnlocked: 0,
        diManualGetterMemoized: 0,
        logInfoDrops: 0,
        logDebugDrops: 0,
        logVerboseDrops: 0,
        bfDeepWatchDowngrades: 0,
        bfReactiveStaticSkips: 0,
        bfItemBindReuses: 0,
        bfItemBindNew: 0,
        bfListCoalesced: 0,
        bfSetLabelFast: 0,
        bfFocusDelegated: 0,
        bfFocusDeferred: 0,
        bfGetItemElListFast: 0,
        quteBindCached: 0,
        quteLazyProtoSetups: 0,
        quteLazyMethodBinds: 0,
        quteInitPropsFast: 0,
        quteCleanupFast: 0,
        quteDestroyFast: 0,
        quteDoubleBindSkipped: 0,
        quteApplyEventsFast: 0,
        quteFragMounts: 0,
        quteNativeElFast: 0,
        quteStyleFast: 0,
        flatInjectMounts: 0,
        flatProvideMounts: 0,
        lazyProvidesDeferred: 0,
        lazyProvidesMaterialized: 0,
        overriddenMsgSkips: 0,
        stickerCacheHits: 0,
        stickerCacheMisses: 0,
        base64NativeFast: 0,
        rcAbstractFast: 0,
        rcAbstractKeyFast: 0,
        rcSliceCacheHits: 0,
        rcRangeNoopSkips: 0,
        rcRangeLogSkips: 0,
        vlistScrollCoalesced: 0,
        vlistRangeNoopSkips: 0,
        speculativePreloadsDeferred: 0,
        fastDateHits: 0,
        recognizeTextCacheHits: 0,
        avatarLoadCacheHits: 0,
        avatarLoadCacheMisses: 0,
        avatarUrlCacheHits: 0,
        guildWebviewDeferred: 0,
        guildWebviewUnloaded: 0,
        dtElDirectivesSkipped: 0,
        telemetryDrops: 0,
        vueLazyInjectClasses: 0,
        vueLazyInjectEliminated: 0,
        nonVueLazyInjectMemoized: 0,
        vueMethodsLazyDeferred: 0,
        vueComputedLazyDeferred: 0,
        vueComputedMaterialized: 0,
        qqFaceCacheHits: 0,
        tooltipLazyActivations: 0,
        tooltipFloatCardDeferred: 0,
        emojiFaceTooltipBypassed: 0,
        emojiCollTooltipBypassed: 0,
        emojiLazyImgs: 0,
        emojiImgSrcDeferred: 0,
        imageCompLazyImgs: 0,
        emojiCollectionDeferred: 0,
        emojiQQFacesDeferred: 0,
        emojiColsCacheHits: 0,
        vlistKeFast: 0,
        vlistOeCoalesced: 0,
        vlistScrollBarCoalesced: 0,
        vlistUpdateIdxScrollSkipped: 0,
        vlistThumbAttached: 0,
        vlistThumbGpuUpdates: 0,
        honorKeyFast: 0,
        arkFixHeightFast: 0,
        findScrollViewHits: 0,
        msgVisibleFast: 0,
        nativeVlistMountFast: 0,
        rcScrollIntoViewDeferred: 0,
        toxicCssRulesScoped: 0,
        navBodyMouseMoveEliminated: 0,
        chatStoreCacheTrimmed: 0,
        auxCssObserverFixed: 0,
        miniProfileWinClosed: 0,
        svgDocsEliminated: 0,
        svgUseInlined: 0,
        svgUsePreIntercepted: 0,
        idleGcRuns: 0,
        hooksInstalled: 0,
        installMs: 0,
        compilerHooked: false,
        trackedScripts: 0,
    };
}

export function initRenderer(ctx: CloverRendererContext): void {
    const href = typeof location !== "undefined"
        ? location.href
        : "";
    if (isIgnoredWindow(href)) {
        return;
    }

    const stats = createInitialRendererStats();
    const handles: HookHandleLike[] = [];
    const cfg = readCachedRendererConfig();
    const rc = cfg.renderer;
    const isHiddenPoolWin = href.toLowerCase().includes("hiddenpoolbasewin=1");

    if (!isHiddenPoolWin) {
        try {
            const unregisterSettings = registerCloverOptimizeSettingsPage(
                () => stats,
                writeCachedRendererConfig,
            );
            handles.push({ remove: unregisterSettings });
        }
        catch (err) {
            rendererLog.warn(`Settings page registration failed: ${String(err)}`);
        }
    }

    let unsubscribeConfig: (() => void) | null = null;
    void cloverOptimizeApi.getJsConfig()
        .then((remoteCfg) => {
            writeCachedRendererConfig(normalizeJsConfig(remoteCfg));
        })
        .catch(() => {});

    void cloverOptimizeApi.subscribeJsConfig((nextCfg) => {
        writeCachedRendererConfig(normalizeJsConfig(nextCfg));
    })
        .then((unsub) => {
            unsubscribeConfig = unsub;
        })
        .catch(() => {});

    let batcher: ReturnType<typeof createJsHookBatcher> | null = null;

    if (hasJsHook()) {
        const tInstallStart = typeof performance !== "undefined"
            ? performance.now()
            : 0;
        const st = jsHook.status();
        stats.compilerHooked = st.compilerHooked;
        stats.trackedScripts = st.trackedScripts;

        batcher = createJsHookBatcher(jsHook, ctx.logger || rendererLog, "JsOptimize/Renderer");

        if (rc.diCache) {
            handles.push(
                ...installDiContainerCache(batcher, {
                    containerScript: SCRIPT_GLOB.APP,
                    helperScript: SCRIPT_GLOB.QQ_CONTAINER,
                    enableReactiveModuleUnlock: true,
                    enableGroupStoreMemoize: true,
                    stats,
                }),
            );
        }

        if (rc.loggerShortCircuit) {
            handles.push(
                ...installLoggerShortCircuit(batcher, {
                    scriptPattern: SCRIPT_GLOB.APP,
                    stats,
                }),
            );
        }

        if (rc.recentContact) {
            handles.push(...installRecentContactOptimize(batcher, stats, !isHiddenPoolWin));
        }

        if (!isHiddenPoolWin) {
            const vueRuntime: VueRuntimeBox = { computed: null };

            if (rc.barrierFree) {
                handles.push(...installBarrierFreeOptimize(batcher, stats));
            }
            if (rc.quteEngine) {
                handles.push(...installQuteEngineOptimize(batcher, stats));
            }
            if (rc.flatVueInject) {
                handles.push(...installFlatVueInject(batcher, stats, vueRuntime));
            }
            if (rc.vueLazyInject) {
                handles.push(...installVueLazyInjectOptimize(batcher, stats, vueRuntime));
            }
            if (rc.msgItem) {
                handles.push(...installMsgItemOptimize(batcher, stats));
            }
            if (rc.vlistScroll) {
                handles.push(...installVlistScrollOptimize(batcher, stats));
            }
            if (rc.chatCacheCap) {
                handles.push(...installChatCacheCap(batcher, stats, rc.chatCacheMaxChats));
            }
            if (rc.stickerDecryptCache) {
                handles.push(...installStickerDecryptCache(batcher, stats));
            }
            if (rc.fastDateFormat) {
                handles.push(...installFastDateFormat(batcher, stats));
            }
            if (rc.recognizeTextCache) {
                handles.push(...installRecognizeTextCache(batcher, stats));
            }
            if (rc.avatarCache) {
                handles.push(...installAvatarCache(batcher, stats));
            }
            if (rc.guildWebviewDefer) {
                handles.push(
                    ...installGuildWebviewDefer(batcher, stats, {
                        idleUnloadSec: rc.guildIdleUnloadSec,
                    }),
                );
            }
            if (rc.telemetry) {
                handles.push(...installDtReportOptimize(batcher, stats));
            }
            if (rc.emojiPanel) {
                handles.push(...installEmojiPanelOptimize(batcher, stats));
            }
            if (rc.qqFaceCache) {
                handles.push(...installQqFaceStoreCache(batcher, stats));
            }
            if (rc.cssContainment) {
                handles.push(...installCssContainment(stats));
            }
            if (rc.svgSpriteInline) {
                handles.push(...installSvgSpriteOptimize(stats, ctx.logger || rendererLog));
            }
            if (rc.windowLeaks) {
                handles.push(...installWindowLeaksFix(batcher, stats, rc.miniProfileIdleCloseSec));
                handles.push(...installNavDragOptimize(batcher, stats));
            }
            if (rc.idleGc) {
                handles.push(...installRendererIdleGc(stats));
            }
        }

        batcher.commit();
        stats.hooksInstalled = handles.length;
        stats.installMs = typeof performance !== "undefined"
            ? performance.now() - tInstallStart
            : 0;
    }

    try {
        Object.defineProperty(window, "__cloverOptimizeJsStats__", {
            value: stats,
            configurable: true,
            enumerable: false,
            writable: false,
        });
    }
    catch {}

    let unloaded = false;
    const runCleanup = (isWindowClosing: boolean): void => {
        if (unloaded) return;
        unloaded = true;
        if (unsubscribeConfig) {
            try {
                unsubscribeConfig();
            }
            catch {}
            unsubscribeConfig = null;
        }
        if (isWindowClosing) {
            try {
                (window as unknown as { __cloverntNativeJsHook__?: { clearContext?: () => void } })
                    .__cloverntNativeJsHook__
                    ?.clearContext
                    ?.();
            }
            catch {}
        }
        if (batcher) {
            batcher.disposeAll(handles, isWindowClosing);
        }
        else {
            for (const h of handles) {
                try {
                    h.remove();
                }
                catch {}
            }
            handles.length = 0;
        }
        try {
            delete (window as unknown as Record<string, unknown>).__cloverOptimizeJsStats__;
        }
        catch {}
    };

    if (typeof window !== "undefined" && typeof window.addEventListener === "function") {
        const onPageHide = (e: PageTransitionEvent): void => {
            if (e?.persisted) return;
            runCleanup(true);
        };
        window.addEventListener("pagehide", onPageHide, { once: true });
        handles.push({
            remove() {
                window.removeEventListener("pagehide", onPageHide);
            },
        });
    }

    ctx.onUnload(() => runCleanup(false));
}
