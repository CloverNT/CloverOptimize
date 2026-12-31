import type { CloverContext } from "@clovernt/sdk";
import type { HookHandleLike, MainJsStats, MainRuntimeSnapshot } from "../shared";
import v8 from "node:v8";
import vm from "node:vm";
import {
    createJsHookBatcher,
    installDiContainerCache,
    installLoggerShortCircuit,
    JS_BRIDGE_RPC,
    SCRIPT_GLOB,
} from "../shared";
import { MainConfigStore } from "./config-store";
import { applyChromiumMemSwitches } from "./features/chromium-switches";
import { installExPreheatOptimize } from "./features/ex-preheat";
import { installMainTelemetryOptimize } from "./features/telemetry";
import { installWindowPoolOptimize } from "./features/window-pool";

function resolveMainGc(): { fn: (() => void) | null; source: string } {
    const g = globalThis as unknown as { gc?: () => void };
    if (typeof g.gc === "function") {
        return { fn: g.gc, source: "global" };
    }
    try {
        if (typeof v8.setFlagsFromString === "function" && typeof vm.runInNewContext === "function") {
            v8.setFlagsFromString("--expose-gc");
            const gcFn = vm.runInNewContext("gc") as unknown;
            if (typeof gcFn === "function") {
                return { fn: gcFn as () => void, source: "v8+vm" };
            }
        }
    }
    catch {}
    return { fn: null, source: "unavailable" };
}

function createInitialMainStats(): MainJsStats {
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
        chatPoolPreheatsSkipped: 0,
        chatPoolOnDemandFallbacks: 0,
        blankPoolPreheatsSkipped: 0,
        speculativeWinPreheatsSkipped: 0,
        exAppPreheatsSkipped: 0,
        exAppsReaped: 0,
        mainTelemetryDrops: 0,
        mainGcRuns: 0,
        mainGcSource: "unavailable",
        hooksInstalled: 0,
        compilerHooked: false,
        trackedScripts: 0,
    };
}

export function initMain(ctx: CloverContext): void {
    const configStore = new MainConfigStore(ctx);
    const cfg = configStore.get();
    const stats = createInitialMainStats();

    if (cfg.main.chromiumSwitches) {
        applyChromiumMemSwitches(ctx);
    }

    ctx.bridge.handle(
        JS_BRIDGE_RPC.GET_MAIN_STATS,
        (): MainJsStats => ({ ...stats }),
        { exposure: "renderer" },
    );

    ctx.bridge.handle(
        JS_BRIDGE_RPC.GET_RUNTIME_SNAPSHOT,
        (): MainRuntimeSnapshot => ({
            coreVersion: ctx.version,
            qqVersion: ctx.qqVersion,
            mode: ctx.env.mode,
            mainStats: { ...stats },
        }),
        { exposure: "renderer" },
    );

    const handles: HookHandleLike[] = [];
    const jsHook = ctx.jsHook;
    let batcher: ReturnType<typeof createJsHookBatcher> | null = null;

    if (jsHook) {
        const st = jsHook.status();
        stats.compilerHooked = st.compilerHooked;
        stats.trackedScripts = st.trackedScripts;

        batcher = createJsHookBatcher(jsHook, ctx.logger, "JsOptimize/Main");

        if (cfg.main.diCache) {
            handles.push(
                ...installDiContainerCache(batcher, {
                    containerScript: SCRIPT_GLOB.NODE_PLUGIN_BG,
                    helperScript: SCRIPT_GLOB.NODE_PLUGIN_BG,
                    stats,
                }),
            );
        }

        if (cfg.main.loggerShortCircuit) {
            handles.push(
                ...installLoggerShortCircuit(batcher, {
                    scriptPattern: SCRIPT_GLOB.BACKGROUND,
                    stats,
                }),
            );
        }

        if (cfg.main.windowPool) {
            handles.push(...installWindowPoolOptimize(batcher, stats));
        }

        if (cfg.main.exPreheat || cfg.main.exIdleReap) {
            handles.push(
                ...installExPreheatOptimize(batcher, stats, ctx, {
                    disablePreheat: cfg.main.exPreheat,
                    reapIdleExApps: cfg.main.exIdleReap,
                }),
            );
        }

        if (cfg.main.telemetry) {
            handles.push(...installMainTelemetryOptimize(batcher, stats));
        }

        batcher.commit();
        stats.hooksInstalled = handles.length;
    }

    let bootGcTimer: ReturnType<typeof setTimeout> | null = null;
    let blurGcTimer: ReturnType<typeof setTimeout> | null = null;
    let periodicGcTimer: ReturnType<typeof setInterval> | null = null;
    let lastMainGcAt = 0;

    const appRef = ctx.electron?.app;
    let onWinBlur: (() => void) | null = null;

    if (cfg.main.mainIdleGc) {
        const resolvedGc = resolveMainGc();
        const mainGcFn = resolvedGc.fn;
        stats.mainGcSource = resolvedGc.source;

        const runMainGc = (): void => {
            if (!mainGcFn) return;
            const now = Date.now();
            if (now - lastMainGcAt < 60_000) return;
            lastMainGcAt = now;
            try {
                mainGcFn();
                stats.mainGcRuns++;
            }
            catch {}
        };

        if (mainGcFn) {
            onWinBlur = () => {
                if (blurGcTimer !== null) {
                    clearTimeout(blurGcTimer);
                }
                blurGcTimer = setTimeout(() => {
                    blurGcTimer = null;
                    runMainGc();
                }, 15_000);
                if (typeof blurGcTimer.unref === "function") {
                    blurGcTimer.unref();
                }
            };

            bootGcTimer = setTimeout(() => {
                bootGcTimer = null;
                runMainGc();
            }, 15_000);
            if (typeof bootGcTimer.unref === "function") {
                bootGcTimer.unref();
            }

            periodicGcTimer = setInterval(runMainGc, 180_000);
            if (typeof periodicGcTimer.unref === "function") {
                periodicGcTimer.unref();
            }

            if (appRef && typeof appRef.on === "function") {
                appRef.on("browser-window-blur", onWinBlur);
            }
        }
    }

    try {
        Object.defineProperty(globalThis, "__cloverOptimizeMainJsStats__", {
            value: stats,
            configurable: true,
            enumerable: false,
            writable: false,
        });
    }
    catch {}

    ctx.onUnload(() => {
        if (bootGcTimer !== null) {
            clearTimeout(bootGcTimer);
            bootGcTimer = null;
        }
        if (blurGcTimer !== null) {
            clearTimeout(blurGcTimer);
            blurGcTimer = null;
        }
        if (periodicGcTimer !== null) {
            clearInterval(periodicGcTimer);
            periodicGcTimer = null;
        }
        if (onWinBlur && appRef && typeof appRef.removeListener === "function") {
            appRef.removeListener("browser-window-blur", onWinBlur);
            onWinBlur = null;
        }
        if (batcher) {
            batcher.disposeAll(handles, false);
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
            delete (globalThis as Record<string, unknown>).__cloverOptimizeMainJsStats__;
        }
        catch {}
    });
}
