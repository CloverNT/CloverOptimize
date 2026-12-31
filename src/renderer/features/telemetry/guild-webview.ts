import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const DEFERRED_INIT_SYM = Symbol("cloverOptimize.guildDeferredInit");
const UNLOAD_TIMER_SYM = Symbol("cloverOptimize.guildIdleUnloadTimer");

export interface GuildWebviewDeferOptions {
    idleUnloadSec?: number;
    startupSweepMs?: number;
}

export function installGuildWebviewDefer(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
    options: GuildWebviewDeferOptions = {},
): HookHandleLike[] {
    const idleUnloadMs = Math.max(10_000, Math.min(600_000, Math.round((options.idleUnloadSec ?? 45) * 1000)));
    const startupSweepMs = options.startupSweepMs ?? 1500;

    const activeTimers = new Set<ReturnType<typeof setTimeout>>();
    let savedOrigInit: ((this: any) => unknown) | null = null;

    function cancelIdleUnload(ctx: any): void {
        if (!ctx) return;
        const tid = ctx[UNLOAD_TIMER_SYM] as ReturnType<typeof setTimeout> | null | undefined;
        if (tid !== undefined && tid !== null) {
            clearTimeout(tid);
            activeTimers.delete(tid);
            ctx[UNLOAD_TIMER_SYM] = null;
        }
    }

    function unloadGuildWebview(ctx: any): void {
        if (!ctx || ctx.isShow || !ctx.hasInit) {
            return;
        }
        try {
            if (ctx.webviewHandler?.leaveTimeout) {
                clearTimeout(ctx.webviewHandler.leaveTimeout);
                ctx.webviewHandler.leaveTimeout = undefined;
            }
        }
        catch {}
        try {
            if (ctx.onDidFinishLoad && ctx.webview && typeof ctx.webview.removeEventListener === "function") {
                ctx.webview.removeEventListener("did-finish-load", ctx.onDidFinishLoad);
            }
        }
        catch {}
        try {
            if (typeof document !== "undefined" && typeof ctx.handleKeyDown === "function") {
                document.removeEventListener("keydown", ctx.handleKeyDown);
            }
        }
        catch {}
        try {
            if (ctx.webview && typeof ctx.webview.closeDevTools === "function") {
                ctx.webview.closeDevTools();
            }
        }
        catch {}

        ctx.onDidFinishLoad = undefined;
        ctx.webview = undefined;
        ctx.webHostApi = undefined;
        ctx[DEFERRED_INIT_SYM] = true;
        ctx.hasInit = false;
        stats.guildWebviewUnloaded++;
    }

    function scheduleIdleUnload(ctx: any): void {
        if (!ctx || ctx.isShow || !ctx.hasInit) {
            return;
        }
        cancelIdleUnload(ctx);
        const tid = setTimeout(() => {
            activeTimers.delete(tid);
            if (ctx[UNLOAD_TIMER_SYM] === tid) {
                ctx[UNLOAD_TIMER_SYM] = null;
            }
            unloadGuildWebview(ctx);
        }, idleUnloadMs);
        ctx[UNLOAD_TIMER_SYM] = tid;
        activeTimers.add(tid);
    }

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "guild.init",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                isAsync: true,
                hasStrings: ["[QQEX] guildWebview init", "about:blank"],
                callsMethods: ["getHasInjectedGuildSession", "loadPersistUrlParams", "initWebview"],
                policy: "all",
            },
            async detour(orig) {
                savedOrigInit = orig;
                cancelIdleUnload(this);
                if (this && !this.isShow) {
                    this[DEFERRED_INIT_SYM] = true;
                    stats.guildWebviewDeferred++;
                    return;
                }
                if (this) {
                    this[DEFERRED_INIT_SYM] = false;
                }
                return orig();
            },
        },
        {
            target: {
                label: "guild.onShowChange",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: ["onShowChange", "guildWebview no webview"],
                callsMethods: ["reportGuildWebviewVisibility"],
                policy: "all",
            },
            detour(orig, show) {
                if (show) {
                    cancelIdleUnload(this);
                    if (this && this[DEFERRED_INIT_SYM] && !this.hasInit) {
                        this[DEFERRED_INIT_SYM] = false;
                        if (typeof savedOrigInit === "function") {
                            void Promise.resolve(savedOrigInit.call(this)).catch(() => {});
                        }
                        else if (typeof this.init === "function") {
                            void Promise.resolve(this.init()).catch(() => {});
                        }
                    }
                    return orig(show);
                }
                const res = orig(show);
                scheduleIdleUnload(this);
                return res;
            },
        },
        {
            target: {
                label: "guild.unmounted",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                hasStrings: ["did-finish-load"],
                callsMethods: ["unregisterWebviewHandler", "reportGuildWebviewVisibility"],
                policy: "all",
            },
            detour(orig) {
                cancelIdleUnload(this);
                return orig();
            },
        },
    ];

    const handles: HookHandleLike[] = batcher.inlineAll(specs, { watchFutureScripts: true });

    if (typeof document !== "undefined") {
        const sweepTid = setTimeout(() => {
            activeTimers.delete(sweepTid);
            try {
                const wv = document.getElementById("guild_web") as (Element & { __vueParentComponent?: any }) | null;
                if (!wv) return;
                let inst = wv.__vueParentComponent;
                for (let depth = 0; depth < 3 && inst; depth++) {
                    const p = inst.proxy;
                    if (p && p.businessName === "guild_web") {
                        const url = String(p.pageUrl || wv.getAttribute("src") || "");
                        if (!p.isShow && p.hasInit && url.startsWith("about:blank")) {
                            unloadGuildWebview(p);
                        }
                        break;
                    }
                    inst = inst.parent;
                }
            }
            catch {}
        }, startupSweepMs);
        activeTimers.add(sweepTid);
    }

    handles.push({
        remove() {
            for (const tid of activeTimers) {
                clearTimeout(tid);
            }
            activeTimers.clear();
        },
    });

    return handles;
}
