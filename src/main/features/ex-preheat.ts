import type { CloverContext, JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, MainJsStats } from "../../shared";
import { NATIVE_BRIDGE_RPC, PLUGIN_NAME, SCRIPT_GLOB } from "../../shared";

const EX_CLOSE_WINDOW_TYPE = 1;
const EX_REAP_INTERVAL_MS = 30_000;
const EX_REAP_GRACE_MS = 60_000;
const EX_REAP_REQUIRED_STREAK = 2;

export interface ExPreheatOptions {
    disablePreheat: boolean;
    reapIdleExApps: boolean;
}

interface ExStarterLike {
    exServerConfigMap?: Map<unknown, { processId?: number }>;
    closeExApp?: (args: { appId: unknown; type: number }) => void;
}

function resolveHasVisibleWindowProbe(ctx: CloverContext): ((pid: number) => boolean) | null {
    const bridge = ctx.bridge as unknown as {
        callSync?: (name: string, ...args: unknown[]) => unknown;
        peer?: (plugin: string) => { callSync?: (name: string, ...args: unknown[]) => unknown } | null;
    } | undefined;
    if (!bridge) return null;

    const callOn = (
        target: { callSync?: (name: string, ...args: unknown[]) => unknown } | null | undefined,
        pid: number,
    ): boolean | undefined => {
        if (!target || typeof target.callSync !== "function") return undefined;
        try {
            const res = target.callSync(NATIVE_BRIDGE_RPC.HAS_VISIBLE_WINDOW, pid);
            if (typeof res === "boolean") return res;
        }
        catch {}
        return undefined;
    };

    let cachedPeer: { callSync?: (name: string, ...args: unknown[]) => unknown } | null | undefined;
    return (pid: number): boolean => {
        const direct = callOn(bridge, pid);
        if (typeof direct === "boolean") return direct;
        if (cachedPeer === undefined && typeof bridge.peer === "function") {
            try {
                cachedPeer = bridge.peer(PLUGIN_NAME) ?? null;
            }
            catch {
                cachedPeer = null;
            }
        }
        const viaPeer = callOn(cachedPeer, pid);
        if (typeof viaPeer === "boolean") return viaPeer;
        return true;
    };
}

export function installExPreheatOptimize(
    batcher: JsHookBatcher,
    stats: MainJsStats,
    ctx: CloverContext,
    options: ExPreheatOptions,
): HookHandleLike[] {
    const handles: HookHandleLike[] = [];
    const specs: JsHookBatchInlineSpec[] = [];

    if (options.disablePreheat) {
        specs.push(
            {
                target: {
                    label: "exPreheat.preHeatExApp",
                    script: SCRIPT_GLOB.BACKGROUND,
                    arity: 1,
                    isAsync: true,
                    hasStrings: ["[qqex/ExPreheatManager]", "ALREADY_PREHEAT"],
                    callsMethods: ["startExApp"],
                    policy: "all",
                },
                async detour() {
                    stats.exAppPreheatsSkipped++;
                    return false;
                },
            },
            {
                target: {
                    label: "exPreheat.preHeatGuild",
                    script: SCRIPT_GLOB.BACKGROUND,
                    arity: 0,
                    isAsync: true,
                    hasStrings: ["[qqex/ExPreheatManager]", "[QQEX][EX GUILD] start preheat"],
                    callsMethods: ["canOpenExApp", "checkPreheatAllowed", "preHeatExApp"],
                    policy: "all",
                },
                async detour() {
                    stats.exAppPreheatsSkipped++;
                    return false;
                },
            },
            {
                target: {
                    label: "exPreheat.silentPreHeatDoc",
                    script: SCRIPT_GLOB.BACKGROUND,
                    arity: 0,
                    isAsync: true,
                    hasStrings: [
                        "[qqex/ExPreheatManager]",
                        "[QQEX][QQ DOC] silentPreHeatDoc ignoreTencentController",
                    ],
                    callsMethods: ["getCanSilentPreheat", "preHeatExApp"],
                    policy: "all",
                },
                async detour() {
                    stats.exAppPreheatsSkipped++;
                    return false;
                },
            },
            {
                target: {
                    label: "exPreheat.silentPreHeatDesktopPet",
                    script: SCRIPT_GLOB.BACKGROUND,
                    arity: 0,
                    isAsync: true,
                    hasStrings: [
                        "[qqex/ExPreheatManager]",
                        "[QQEX][DESKTOP PET] silentPreHeatDesktopPet try start",
                    ],
                    callsMethods: ["checkNavItemPetAllowed", "preHeatExApp"],
                    policy: "all",
                },
                async detour() {
                    stats.exAppPreheatsSkipped++;
                    return false;
                },
            },
        );
    }

    if (options.reapIdleExApps) {
        let capturedExStarter: ExStarterLike | null = null;
        const lastExActivityAt = new Map<unknown, number>();
        const invisibleStreakByApp = new Map<unknown, number>();
        const probeVisible = resolveHasVisibleWindowProbe(ctx);

        const noteExStarter = (starter: ExStarterLike | null | undefined, appId: unknown): void => {
            if (starter && starter.exServerConfigMap && typeof starter.closeExApp === "function") {
                capturedExStarter = starter;
            }
            if (appId !== undefined && appId !== null) {
                lastExActivityAt.set(appId, Date.now());
                invisibleStreakByApp.delete(appId);
            }
        };

        const runIdleExAppReapTick = (now = Date.now()): number => {
            const starter = capturedExStarter;
            if (!starter || !starter.exServerConfigMap || typeof starter.closeExApp !== "function") {
                return 0;
            }
            if (!probeVisible) {
                return 0;
            }
            const map = starter.exServerConfigMap;
            if (typeof map.entries !== "function" || map.size === 0) {
                invisibleStreakByApp.clear();
                return 0;
            }

            let reaped = 0;
            const activeIds = new Set<unknown>();
            for (const [appId, info] of Array.from(map.entries())) {
                activeIds.add(appId);
                const pid = info && typeof info.processId === "number"
                    ? info.processId
                    : 0;
                if (!Number.isInteger(pid) || pid <= 0) {
                    continue;
                }
                const lastActive = lastExActivityAt.get(appId) ?? 0;
                if (now - lastActive < EX_REAP_GRACE_MS) {
                    invisibleStreakByApp.delete(appId);
                    continue;
                }
                let hasVisible = true;
                try {
                    hasVisible = Boolean(probeVisible(pid));
                }
                catch {
                    hasVisible = true;
                }
                if (hasVisible) {
                    invisibleStreakByApp.delete(appId);
                    continue;
                }
                const streak = (invisibleStreakByApp.get(appId) ?? 0) + 1;
                if (streak < EX_REAP_REQUIRED_STREAK) {
                    invisibleStreakByApp.set(appId, streak);
                    continue;
                }
                invisibleStreakByApp.delete(appId);
                lastExActivityAt.delete(appId);
                try {
                    starter.closeExApp({ appId, type: EX_CLOSE_WINDOW_TYPE });
                    stats.exAppsReaped++;
                    reaped++;
                }
                catch (err) {
                    ctx.logger.warn(`Failed to terminate idle ExApp (appId=${String(appId)}): ${String(err)}`);
                }
            }
            for (const k of Array.from(invisibleStreakByApp.keys())) {
                if (!activeIds.has(k)) {
                    invisibleStreakByApp.delete(k);
                }
            }
            return reaped;
        };

        let reapTimer: ReturnType<typeof setInterval> | null = null;
        if (probeVisible && typeof setInterval === "function") {
            reapTimer = setInterval(() => {
                try {
                    runIdleExAppReapTick();
                }
                catch {}
            }, EX_REAP_INTERVAL_MS);
            if (typeof reapTimer.unref === "function") {
                reapTimer.unref();
            }
        }

        handles.push({
            remove() {
                if (reapTimer !== null) {
                    clearInterval(reapTimer);
                    reapTimer = null;
                }
                capturedExStarter = null;
                lastExActivityAt.clear();
                invisibleStreakByApp.clear();
            },
        });

        specs.push(
            {
                target: {
                    label: "exReaper.handleNTConnect",
                    script: SCRIPT_GLOB.BACKGROUND,
                    minArity: 1,
                    maxArity: 2,
                    isAsync: true,
                    hasStrings: ["[qqex/ExStarter]", "miss pid", "nt"],
                    callsMethods: ["launchAndConnectExHost", "registerIPCProcessForChild", "updateAliveServerList"],
                    policy: "all",
                },
                async detour(orig, appId, startTime) {
                    noteExStarter(this, appId);
                    const res = await orig(appId, startTime);
                    noteExStarter(this, appId);
                    return res;
                },
            },
            {
                target: {
                    label: "exReaper.safeOpenExApp",
                    script: SCRIPT_GLOB.BACKGROUND,
                    arity: 2,
                    isAsync: true,
                    hasStrings: ["[qqex/QQEXService]", "[QQEX] [EXService] safeOpenExApp: appId"],
                    callsMethods: ["startExApp", "getWindowCookies"],
                    policy: "all",
                },
                async detour(orig, appId, opts) {
                    noteExStarter(this?.exStarter, appId);
                    const res = await orig(appId, opts);
                    noteExStarter(this?.exStarter, appId);
                    return res;
                },
            },
        );
    }

    if (specs.length > 0) {
        handles.push(...batcher.inlineAll(specs, { watchFutureScripts: true }));
    }
    return handles;
}
