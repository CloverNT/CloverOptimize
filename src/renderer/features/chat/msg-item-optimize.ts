import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const ELEM_MARKDOWN = 14;
const ELEM_ADELIE_RECOMMENDED = 43;
const ELEM_ADELIE_ACTION_BAR = 44;
const ELEM_AI_ASSISTANT_CHAT = 86;

function needsMsgOverride(rec: any): boolean {
    const elems = rec.tailElements || rec.elements;
    if (elems && elems.length > 0) {
        for (let i = 0; i < elems.length; i++) {
            const t = elems[i]?.elementType;
            if (t === ELEM_MARKDOWN || t === ELEM_ADELIE_RECOMMENDED || t === ELEM_ADELIE_ACTION_BAR) {
                return true;
            }
        }
    }
    const aux = rec.auxiliaryElements;
    if (aux && aux.length > 0) {
        for (let i = 0; i < aux.length; i++) {
            const t = aux[i]?.elementType;
            if (
                t === ELEM_ADELIE_RECOMMENDED
                || t === ELEM_ADELIE_ACTION_BAR
                || t === ELEM_AI_ASSISTANT_CHAT
            ) {
                return true;
            }
        }
    }
    return false;
}

export function installMsgItemOptimize(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const handles: HookHandleLike[] = [];
    const honorMapStrCache = new WeakMap<object, string>();
    const scrollViewMicroCache = new Map<Element, Element>();
    const scrollRectMicroCache = new Map<Element, DOMRect>();
    const pendingNativeVlistRafs = new Set<number>();
    let scrollMicroClearQueued = false;

    function scheduleScrollMicroClear(): void {
        if (scrollMicroClearQueued) return;
        scrollMicroClearQueued = true;
        void Promise.resolve().then(() => {
            scrollMicroClearQueued = false;
            scrollViewMicroCache.clear();
            scrollRectMicroCache.clear();
        });
    }

    function getCachedHonorMapJson(map: unknown): string {
        if (!map || typeof map !== "object") return "{}";
        let str = honorMapStrCache.get(map);
        if (str === undefined) {
            str = JSON.stringify(map);
            honorMapStrCache.set(map, str);
        }
        return str;
    }

    handles.push({
        remove() {
            if (typeof cancelAnimationFrame === "function") {
                for (const raf of pendingNativeVlistRafs) {
                    cancelAnimationFrame(raf);
                }
            }
            pendingNativeVlistRafs.clear();
            scrollViewMicroCache.clear();
            scrollRectMicroCache.clear();
            scrollMicroClearQueued = false;
        },
    });

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "msg.overriddenMsgRecord",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["uid", "scene", "msgRecord"],
                hasObjectShapes: [
                    ["uid", "scene"],
                ],
                irPattern: [
                    { kind: "GetProp", str: "uid" },
                    { wildcard: true, minSkip: 0, maxSkip: 3 },
                    { kind: "GetProp", str: "scene" },
                ],
                policy: "all",
            },
            detour(orig) {
                const rec = this?.msgRecord;
                if (rec && !needsMsgOverride(rec)) {
                    stats.overriddenMsgSkips++;
                    return rec;
                }
                return orig();
            },
        },
        {
            target: {
                label: "msgItem.groupMemberHonorKey",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["parentLevelTextMap", "memberSpecialTitle", "memberRealLevel"],
                callsMethods: ["getGroupHonorConfig", "stringify"],
                policy: "all",
            },
            detour(orig) {
                if (!this || !this.props || typeof this.props.getGroupHonorConfig !== "function") {
                    return orig();
                }
                const cfg = this.props.getGroupHonorConfig();
                const md = this.memberData;
                const mapJson = getCachedHonorMapJson(cfg?.parentLevelTextMap);
                stats.honorKeyFast++;
                const role = md?.role != null
                    ? String(md.role)
                    : "";
                const titleId = md?.memberTitleId != null
                    ? String(md.memberTitleId)
                    : "";
                const specialTitle = md?.memberSpecialTitle != null
                    ? String(md.memberSpecialTitle)
                    : "";
                const realLevel = md?.memberRealLevel != null
                    ? String(md.memberRealLevel)
                    : "";
                const showLevel = cfg
                    ? cfg.showLevel
                    : undefined;
                const showTitle = cfg
                    ? cfg.showTitle
                    : undefined;
                return `${role}${titleId}${specialTitle}${realLevel}${String(showLevel)}${String(showTitle)}${mapJson}`;
            },
        },
        {
            target: {
                label: "ark.fixHeight",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                hasStrings: ["auto", "[ArkRichUIContainer] fixHeight error:"],
                readsProps: ["scrollHeight"],
                policy: "all",
            },
            detour(orig) {
                try {
                    const node = this?.contentNode;
                    if (node) {
                        this.containerHeight = "auto";
                        if (node.style) {
                            node.style.height = "auto";
                        }
                    }
                    stats.arkFixHeightFast++;
                }
                catch {
                    return orig();
                }
            },
        },
        {
            target: {
                label: "chatStore.checkAndPreloadArk",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                isAsync: true,
                hasStrings: ["[AIO][ChatStore][checkAndPreloadArk] error"],
                callsMethods: ["checkAndPreloadArk"],
                policy: "all",
            },
            detour() {
                stats.speculativePreloadsDeferred++;
                return Promise.resolve();
            },
        },
        {
            target: {
                label: "dom.findScrollView",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: [
                    "findScrollView: currentEl=",
                    "findScrollView: The scrolling container cannot be found, the body element will be taken.",
                ],
                callsMethods: ["getComputedStyle"],
                policy: "all",
            },
            detour(orig, el) {
                const parent = el?.parentElement as Element | null | undefined;
                if (parent) {
                    const cached = scrollViewMicroCache.get(parent);
                    if (cached !== undefined && cached.isConnected !== false) {
                        stats.findScrollViewHits++;
                        return cached;
                    }
                    const found = orig(el);
                    if (found && found.isConnected !== false) {
                        scrollViewMicroCache.set(parent, found);
                        scheduleScrollMicroClear();
                    }
                    return found;
                }
                return orig(el);
            },
        },
        {
            target: {
                label: "msg.isInScrollViewport",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                isArrow: true,
                readsProps: ["msgId", "bottom", "top"],
                callsMethods: ["getElementById", "getBoundingClientRect"],
                policy: "all",
            },
            detour(orig, msg) {
                if (typeof document === "undefined" || !msg || !msg.msgId) {
                    return orig(msg);
                }
                const el = document.getElementById(msg.msgId);
                if (!el) {
                    return false;
                }
                const parent = el.parentElement;
                const scrollEl = parent
                    ? scrollViewMicroCache.get(parent)
                    : undefined;
                if (scrollEl && scrollEl.isConnected !== false) {
                    let scrollRect = scrollRectMicroCache.get(scrollEl);
                    if (scrollRect === undefined) {
                        scrollRect = scrollEl.getBoundingClientRect();
                        scrollRectMicroCache.set(scrollEl, scrollRect);
                        scheduleScrollMicroClear();
                    }
                    const elRect = el.getBoundingClientRect();
                    stats.msgVisibleFast++;
                    return elRect.bottom > scrollRect.top && elRect.top < scrollRect.bottom;
                }
                return orig(msg);
            },
        },
        {
            target: {
                label: "nativeVlist.mount",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: ["native-viewport-list", "scroll"],
                callsMethods: [
                    "createDomStructure",
                    "addEventListener",
                    "observe",
                    "updateRenderSize",
                    "updateRenderList",
                ],
                policy: "all",
            },
            detour(orig, containerEl) {
                if (
                    !this
                    || !containerEl
                    || !this.options
                    || !this.options.itemHeight
                    || typeof ResizeObserver !== "function"
                ) {
                    return orig(containerEl);
                }
                this.scrollContainer = containerEl;
                this.scrollContainer.classList.add("native-viewport-list");
                this.createDomStructure();
                this.scrollContainer.addEventListener("scroll", this.handleScroll);

                let measuredByRo = false;
                let fallbackRaf: number | null = null;
                const cancelFallback = (): void => {
                    if (fallbackRaf !== null) {
                        pendingNativeVlistRafs.delete(fallbackRaf);
                        if (typeof cancelAnimationFrame === "function") {
                            cancelAnimationFrame(fallbackRaf);
                        }
                        fallbackRaf = null;
                    }
                };

                this.resizeObserver = new ResizeObserver((entries) => {
                    const entry = entries[0];
                    const height = entry?.contentRect ? entry.contentRect.height : 0;
                    if (!height || !this.scrollContainer || !this.options || !this.options.itemHeight) {
                        return;
                    }
                    measuredByRo = true;
                    cancelFallback();
                    this.renderSize = Math.ceil(height / this.options.itemHeight);
                    this.updateRenderList();
                });
                this.resizeObserver.observe(this.scrollContainer);

                if (typeof requestAnimationFrame === "function") {
                    fallbackRaf = requestAnimationFrame(() => {
                        if (fallbackRaf !== null) {
                            pendingNativeVlistRafs.delete(fallbackRaf);
                        }
                        fallbackRaf = null;
                        if (
                            !measuredByRo
                            && this.scrollContainer
                            && this.scrollContainer.isConnected !== false
                            && this.rowsContainer
                            && this.rowsContainer.isConnected !== false
                        ) {
                            this.updateRenderSize();
                            this.updateRenderList();
                        }
                    });
                    pendingNativeVlistRafs.add(fallbackRaf);
                }
                else {
                    this.updateRenderSize();
                    this.updateRenderList();
                }
                stats.nativeVlistMountFast++;
            },
        },
    ];

    handles.push(...batcher.inlineAll(specs, { watchFutureScripts: true }));
    return handles;
}
