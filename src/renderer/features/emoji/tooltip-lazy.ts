import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const HOVER_TRIGGER = "hover";
const FOLLOW_POSITION = "follow";
const SHARED_TIP_ID = "clover-shared-emoji-tip";
const SHARED_TIP_DELAY_MS = 200;

export interface SharedEmojiTooltip {
    schedule: (tile: Element, isCurrentTile: () => boolean, getTipText: () => string) => void;
    hide: () => void;
    isVisible: () => boolean;
    dispose: () => void;
}

export function createSharedEmojiTooltip(): SharedEmojiTooltip {
    let sharedTipEl: HTMLDivElement | null = null;
    let sharedTipTimer: ReturnType<typeof setTimeout> | null = null;

    function ensureSharedTipEl(): HTMLDivElement | null {
        if (sharedTipEl && sharedTipEl.isConnected) {
            return sharedTipEl;
        }
        if (typeof document === "undefined" || !document.body) {
            return null;
        }
        const existing = document.getElementById(SHARED_TIP_ID);
        if (existing instanceof HTMLDivElement) {
            sharedTipEl = existing;
            return sharedTipEl;
        }
        const el = document.createElement("div");
        el.id = SHARED_TIP_ID;
        el.setAttribute("aria-hidden", "true");
        el.style.cssText = [
            "position:fixed",
            "top:0",
            "left:0",
            "z-index:9999",
            "pointer-events:none",
            "display:none",
            "padding:4px 8px",
            "border-radius:6px",
            "font-size:12px",
            "line-height:18px",
            "white-space:nowrap",
            "background:var(--bg_top_surface, #2b2b2b)",
            "color:var(--text_primary, #f0f0f0)",
            "box-shadow:0 4px 12px rgba(0,0,0,0.22)",
            "border:1px solid var(--border_secondary, rgba(128,128,128,0.18))",
            "transform:translate(-50%,-100%)",
        ].join(";");
        document.body.appendChild(el);
        sharedTipEl = el;
        return el;
    }

    function hide(): void {
        if (sharedTipTimer !== null) {
            clearTimeout(sharedTipTimer);
            sharedTipTimer = null;
        }
        if (sharedTipEl) {
            sharedTipEl.style.display = "none";
        }
    }

    function schedule(tile: Element, isCurrentTile: () => boolean, getTipText: () => string): void {
        hide();
        sharedTipTimer = setTimeout(() => {
            sharedTipTimer = null;
            if (!isCurrentTile() || !tile.isConnected) {
                return;
            }
            let text = "";
            try {
                text = getTipText() || "";
            }
            catch {}
            if (!text) {
                return;
            }
            const tip = ensureSharedTipEl();
            if (!tip) {
                return;
            }
            const rc = tile.getBoundingClientRect();
            if (!rc || (rc.width === 0 && rc.height === 0)) {
                return;
            }
            tip.textContent = text;
            const cx = Math.max(40, Math.min(window.innerWidth - 40, rc.left + rc.width * 0.5));
            const topY = rc.top - 8;
            if (topY < 32) {
                tip.style.transform = "translate(-50%, 0)";
                tip.style.top = `${Math.round(rc.bottom + 8)}px`;
            }
            else {
                tip.style.transform = "translate(-50%, -100%)";
                tip.style.top = `${Math.round(topY)}px`;
            }
            tip.style.left = `${Math.round(cx)}px`;
            tip.style.display = "block";
        }, SHARED_TIP_DELAY_MS);
    }

    function dispose(): void {
        hide();
        if (sharedTipEl && sharedTipEl.parentNode) {
            sharedTipEl.parentNode.removeChild(sharedTipEl);
        }
        sharedTipEl = null;
    }

    return {
        schedule,
        hide,
        isVisible: () => Boolean(sharedTipEl && sharedTipEl.style.display !== "none"),
        dispose,
    };
}

export function installTooltipV2Lazy(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    return [
        batcher.inline(
            {
                label: "tooltip.v2.setup",
                script: SCRIPT_GLOB.KIT_INDEX,
                arity: 2,
                hasStrings: ["modelValue"],
                readsProps: ["activator", "expose"],
                callsMethods: ["expose"],
                hasChildren: [
                    {
                        arity: 0,
                        readsProps: ["tipMargin", "position", "FOLLOW"],
                    },
                ],
                policy: "all",
            },
            (orig, props, ctx) => {
                const canDefer
                    = Boolean(props)
                        && props.trigger === HOVER_TRIGGER
                        && !props.modelValue
                        && !props.activator;

                if (!canDefer || !ctx || typeof ctx.expose !== "function") {
                    return orig(props, ctx);
                }

                let capturedExposed: any = null;
                const wrappedCtx = {
                    ...ctx,
                    expose(obj: unknown) {
                        capturedExposed = obj;
                        return ctx.expose(obj);
                    },
                };

                const origRender = orig(props, wrappedCtx);
                if (typeof origRender !== "function") {
                    return origRender;
                }

                const state: {
                    activated: boolean;
                    forceUpdate: (() => void) | null;
                    props: any;
                } = {
                    activated: false,
                    forceUpdate: null,
                    props,
                };

                const activatorProps
                    = capturedExposed && typeof capturedExposed.getActivatorProps === "function"
                        ? capturedExposed.getActivatorProps()
                        : null;

                if (activatorProps && typeof activatorProps.onMouseenter === "function") {
                    const rawEnter = activatorProps.onMouseenter;
                    const rawLeave = activatorProps.onMouseleave;
                    const rawMove = activatorProps.onMousemove;
                    const rawClick = activatorProps.onClick;
                    const rawCtx = activatorProps.onContextmenu;

                    delete activatorProps.onMouseleave;
                    delete activatorProps.onMousemove;
                    delete activatorProps.onClick;
                    delete activatorProps.onContextmenu;

                    let boundEl: Element | null = null;
                    let boundFollow = false;

                    const onClick = (ev: Event): void => {
                        if (rawClick) rawClick(ev);
                    };
                    const onContextmenu = (ev: Event): void => {
                        if (rawCtx) rawCtx(ev);
                    };
                    const onMousemove = (ev: Event): void => {
                        if (rawMove) rawMove(ev);
                    };
                    const detach = (): void => {
                        if (!boundEl) return;
                        const el = boundEl;
                        const hadFollow = boundFollow;
                        boundEl = null;
                        boundFollow = false;
                        el.removeEventListener("mouseleave", onMouseleave);
                        el.removeEventListener("click", onClick);
                        el.removeEventListener("contextmenu", onContextmenu);
                        if (hadFollow) {
                            el.removeEventListener("mousemove", onMousemove);
                        }
                    };
                    function onMouseleave(ev: Event): void {
                        detach();
                        if (rawLeave) {
                            rawLeave(ev);
                        }
                    }

                    activatorProps.onMouseenter = function lazyHoverEnter(ev: MouseEvent) {
                        if (state.props?.disabled) {
                            return;
                        }
                        const el = ev?.currentTarget as Element | null;
                        if (el && el !== boundEl) {
                            detach();
                            boundEl = el;
                            boundFollow = Boolean(state.props?.position === FOLLOW_POSITION);
                            el.addEventListener("mouseleave", onMouseleave);
                            el.addEventListener("click", onClick);
                            el.addEventListener("contextmenu", onContextmenu);
                            if (boundFollow) {
                                el.addEventListener("mousemove", onMousemove);
                            }
                        }
                        if (!state.activated) {
                            state.activated = true;
                            stats.tooltipLazyActivations++;
                            if (state.forceUpdate) {
                                state.forceUpdate();
                            }
                        }
                        rawEnter(ev);
                    };
                }

                return function lazyTooltipRender(this: unknown, t: any, a1: unknown) {
                    if (t && !state.forceUpdate && typeof t.$forceUpdate === "function") {
                        state.forceUpdate = () => t.$forceUpdate();
                    }
                    if (!state.activated && state.props?.modelValue) {
                        state.activated = true;
                        stats.tooltipLazyActivations++;
                    }
                    const vnode = origRender.call(this, t, a1);
                    if (vnode && Array.isArray(vnode.children) && vnode.children.length >= 2) {
                        if (!state.activated) {
                            vnode.children = [vnode.children[0]];
                            stats.tooltipFloatCardDeferred++;
                        }
                        vnode.dynamicChildren = null;
                        vnode.patchFlag = 0;
                    }
                    return vnode;
                };
            },
            { watchFutureScripts: true },
        ),
    ];
}
