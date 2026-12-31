import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, MainJsStats } from "../../shared";
import { SCRIPT_GLOB } from "../../shared";

export function installWindowPoolOptimize(
    batcher: JsHookBatcher,
    stats: MainJsStats,
): HookHandleLike[] {
    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "winPool.chatPoolInit",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 0,
                hasStrings: ["[chat-window/BasePoolBasicWindowManager]", "]init"],
                readsProps: ["basicWinContainer"],
                writesProps: ["basicWinContainer"],
                callsMethods: ["getLogPrefix", "createBasicWinContainer"],
                policy: "all",
            },
            detour() {
                stats.chatPoolPreheatsSkipped++;
            },
        },
        {
            target: {
                label: "winPool.getConcreteWindowForPool",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 4,
                isAsync: true,
                hasStrings: [
                    "[chat-window/BasePoolBasicWindowManager]",
                    "]getConcreteWindowForPool",
                ],
                callsMethods: ["ensureBasicWinContainer", "getAvailableWindow", "getConcreteWindow"],
                policy: "all",
            },
            async detour(orig, poolKind, winName, opts, key) {
                if (!this || this.basicWinContainer) {
                    return orig(poolKind, winName, opts, key);
                }
                stats.chatPoolOnDemandFallbacks++;
                return this.windowManager.getConcreteWindow(winName, {
                    ...(opts || {}),
                }, key);
            },
        },
        {
            target: {
                label: "winPool.openConcreteWindowForPool",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 4,
                isAsync: true,
                hasStrings: [
                    "[chat-window/BasePoolBasicWindowManager]",
                    "]openConcreteWindowForPool finish",
                ],
                callsMethods: ["setDelayClose", "rotateBasicWinContainerIfNeeded", "ensureBasicWinContainer"],
                policy: "all",
            },
            async detour(orig, poolKind, winWrap, params, openFn) {
                if (!this || this.basicWinContainer) {
                    return orig(poolKind, winWrap, params, openFn);
                }
                await openFn(winWrap, params);
                this.setDelayClose(winWrap);
                stats.chatPoolPreheatsSkipped++;
            },
        },
        {
            target: {
                label: "winPool.blankUpdatePool",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 1,
                isAsync: true,
                hasStrings: ["[window-manager/WindowPool]", "[WindowPool] app is quitting, skip updatePool"],
                readsProps: ["pool", "poolSize"],
                callsMethods: ["createWindow"],
                policy: "all",
            },
            async detour(orig, immediate) {
                if (this && this.hasSessionInited) {
                    stats.blankPoolPreheatsSkipped++;
                    return;
                }
                return orig(immediate);
            },
        },
        {
            target: {
                label: "winPool.qqBrowserPreheat",
                script: SCRIPT_GLOB.BACKGROUND,
                maxArity: 1,
                isAsync: true,
                hasStrings: [
                    "[QQBrowserStarterService]",
                    "[QQBrowserStarterService] preheat window cost:",
                ],
                callsMethods: ["createBaseTabWindow", "resetPreheatRecycleTimer"],
                policy: "all",
            },
            async detour() {
                stats.speculativeWinPreheatsSkipped++;
            },
        },
        {
            target: {
                label: "winPool.miniFishingPoolPreheat",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 0,
                isAsync: true,
                hasStrings: [
                    "[chat-window/MiniFishingWindowService]",
                    "[MiniFishingWindowService] requestPoolPreheat start",
                ],
                callsMethods: ["ensureNewPoolWin", "waitForIdlePoolWin"],
                policy: "all",
            },
            async detour() {
                stats.speculativeWinPreheatsSkipped++;
            },
        },
        {
            target: {
                label: "winPool.screenRecordPreOpen",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 0,
                isAsync: true,
                hasStrings: ["[ScreenRecordService]", "pre open"],
                writesProps: ["isInPreOpening"],
                callsMethods: ["openExternalWindow"],
                policy: "all",
            },
            async detour() {
                stats.speculativeWinPreheatsSkipped++;
            },
        },
    ];

    return batcher.inlineAll(specs, { watchFutureScripts: true });
}
