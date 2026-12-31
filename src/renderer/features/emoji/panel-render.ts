import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";
import { buildFaceImgProps, createEmojiImgDeferrer, findTileImgEl, LAZY_SRC_ATTR } from "./img-defer";
import { createSharedEmojiTooltip } from "./tooltip-lazy";

const EMPTY_PROPS = Object.freeze({});
const FACE_CTX_SYM = Symbol("cloverOptimize.faceCtx");
const FACE_DEFER_SYM = Symbol("cloverOptimize.faceDeferImg");
const COLL_CTX_SYM = Symbol("cloverOptimize.collCtx");

interface ColsCacheEntry {
    cols: number;
    winW: number;
}

function computeColumnsFromWidth(width: number, cfg: any): number {
    const paddingLeft = cfg.paddingLeft || 0;
    const paddingRight = cfg.paddingRight || 0;
    const itemWidth = cfg.itemWidth;
    const itemGap = cfg.itemGap || 0;
    const layoutType = cfg.layoutType || "gap";
    const inner = width - (paddingLeft + paddingRight);
    const computed
        = layoutType === "margin"
            ? Math.floor(inner / (itemWidth + itemGap))
            : Math.floor((inner + itemGap) / (itemWidth + itemGap));
    return computed > 0
        ? computed
        : cfg.defaultColumns;
}

export function installEmojiPanelRender(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const handles: HookHandleLike[] = [];
    const imgDeferrer = createEmojiImgDeferrer();
    const sharedTip = createSharedEmojiTooltip();

    const colsConfigCache = new Map<string, ColsCacheEntry>();
    const pendingColsRoByVm = new WeakMap<object, ResizeObserver>();
    const activeColsRoSet = new Set<ResizeObserver>();

    const faceByEl = new WeakMap<Element, any>();
    const collByEl = new WeakMap<Element, any>();

    let currentHoverTile: Element | null = null;
    let currentHoverFace: any = null;
    let currentHoverColl: any = null;

    function cancelPendingColsVerify(vm: object): void {
        const ro = pendingColsRoByVm.get(vm);
        if (!ro) return;
        pendingColsRoByVm.delete(vm);
        activeColsRoSet.delete(ro);
        try {
            ro.disconnect();
        }
        catch {}
    }

    function disconnectPendingColsRos(): void {
        for (const ro of activeColsRoSet) {
            try {
                ro.disconnect();
            }
            catch {}
        }
        activeColsRoSet.clear();
    }

    function scheduleOneShotResizeColsMeasure(
        vm: any,
        root: Element,
        cfg: any,
        cfgKey: string,
    ): boolean {
        if (typeof ResizeObserver !== "function") {
            return false;
        }
        const scrollSelector = cfg.scrollSelector || ".sticker-list";
        const scrollEl = root.querySelector(scrollSelector);
        if (!scrollEl) {
            return false;
        }
        cancelPendingColsVerify(vm);
        const ro = new ResizeObserver((entries) => {
            const entry = entries[0];
            const width = entry?.contentRect ? entry.contentRect.width : 0;
            if (!width) {
                return;
            }
            if (pendingColsRoByVm.get(vm) === ro) {
                pendingColsRoByVm.delete(vm);
            }
            activeColsRoSet.delete(ro);
            try {
                ro.disconnect();
            }
            catch {}
            const cols = computeColumnsFromWidth(width, cfg);
            const winW = typeof window !== "undefined"
                ? window.innerWidth
                : 0;
            colsConfigCache.set(cfgKey, { cols, winW });
            if (vm.columnsCount !== cols) {
                vm.columnsCount = cols;
                if (typeof vm.calculateSteps === "function") {
                    try {
                        vm.calculateSteps();
                    }
                    catch {}
                }
            }
        });
        pendingColsRoByVm.set(vm, ro);
        activeColsRoSet.add(ro);
        ro.observe(scrollEl);
        return true;
    }

    function resetHoverState(): void {
        sharedTip.hide();
        if (currentHoverFace) {
            try {
                currentHoverFace.setImageStatic(true);
            }
            catch {}
        }
        if (currentHoverColl) {
            try {
                if (typeof currentHoverColl.useThumbPic === "function") {
                    currentHoverColl.useThumbPic();
                }
            }
            catch {}
        }
        currentHoverTile = null;
        currentHoverFace = null;
        currentHoverColl = null;
    }

    function resolveCollProxy(vn: any): any {
        if (!vn) return null;
        return (
            vn[COLL_CTX_SYM]
            || vn.ctx?.proxy
            || vn.el?.__vueParentComponent?.proxy
            || null
        );
    }

    function onCollVnodeMounted(vn: any): void {
        if (!vn || !vn.el) return;
        const e = resolveCollProxy(vn);
        if (e) {
            collByEl.set(vn.el, e);
        }
    }

    function onCollVnodeUpdated(vn: any): void {
        if (!vn || !vn.el || collByEl.has(vn.el)) return;
        const e = resolveCollProxy(vn);
        if (e) {
            collByEl.set(vn.el, e);
        }
    }

    function onCollVnodeBeforeUnmount(vn: any): void {
        if (!vn || !vn.el) return;
        if (currentHoverTile === vn.el) {
            resetHoverState();
        }
        collByEl.delete(vn.el);
    }

    function onFaceVnodeMounted(vn: any): void {
        if (!vn || !vn.el) return;
        const e = vn[FACE_CTX_SYM] || vn.ctx?.proxy;
        if (e) {
            faceByEl.set(vn.el, e);
        }
        const imgEl = vn[FACE_DEFER_SYM]
            ? findTileImgEl(vn.el)
            : vn[FACE_DEFER_SYM] === undefined
                ? findTileImgEl(vn.el)
                : null;
        if (imgEl && (vn[FACE_DEFER_SYM] || (typeof imgEl.getAttribute === "function" && imgEl.getAttribute(LAZY_SRC_ATTR)))) {
            imgDeferrer.observeImg(vn.el, imgEl, e);
        }
    }

    function onFaceVnodeBeforeUnmount(vn: any): void {
        if (!vn || !vn.el) return;
        const e = vn[FACE_CTX_SYM] || vn.ctx?.proxy || faceByEl.get(vn.el);
        if (currentHoverTile === vn.el) {
            resetHoverState();
        }
        if (vn[FACE_DEFER_SYM] !== false) {
            imgDeferrer.unobserveImg(vn.el, e);
        }
        faceByEl.delete(vn.el);
    }

    if (typeof document !== "undefined") {
        const onDocClick = (ev: MouseEvent): void => {
            const target = ev.target;
            const tile
                = target instanceof Element
                    ? target.closest(".sticker, .collection-sticker")
                    : null;
            if (!tile) return;
            const face = faceByEl.get(tile);
            if (face) {
                sharedTip.hide();
                if (typeof face.handleClick === "function") {
                    face.handleClick(ev);
                }
                return;
            }
            const coll = collByEl.get(tile);
            if (coll) {
                sharedTip.hide();
                if (typeof coll.emitClick === "function") {
                    coll.emitClick(ev);
                }
            }
        };

        const onDocContextMenu = (ev: MouseEvent): void => {
            const target = ev.target;
            const tile = target instanceof Element
                ? target.closest(".collection-sticker")
                : null;
            if (!tile) return;
            const coll = collByEl.get(tile);
            if (!coll) return;
            sharedTip.hide();
            if (typeof coll.emitContextMenu === "function") {
                coll.emitContextMenu(ev);
            }
        };

        const onDocMouseOver = (ev: MouseEvent): void => {
            const target = ev.target;
            const tile
                = target instanceof Element
                    ? target.closest(".sticker, .collection-sticker")
                    : null;
            if (tile === currentHoverTile) {
                return;
            }
            resetHoverState();
            if (!tile) {
                return;
            }
            const face = faceByEl.get(tile);
            if (face) {
                currentHoverTile = tile;
                currentHoverFace = face;
                imgDeferrer.hydrateImgEl(findTileImgEl(tile), face);
                try {
                    if (typeof face.setImageStatic === "function") {
                        face.setImageStatic(false);
                    }
                }
                catch {}
                sharedTip.schedule(
                    tile,
                    () => currentHoverTile === tile,
                    () => (face?.tooltip
                        ? String(face.tooltip)
                        : ""),
                );
                return;
            }
            const coll = collByEl.get(tile);
            if (coll) {
                currentHoverTile = tile;
                currentHoverColl = coll;
                try {
                    if (typeof coll.useOriginPic === "function") {
                        coll.useOriginPic(ev);
                    }
                }
                catch {}
                const desc = coll.sticker?.desc
                    ? String(coll.sticker.desc)
                    : "";
                if (desc) {
                    sharedTip.schedule(
                        tile,
                        () => currentHoverTile === tile,
                        () => desc,
                    );
                }
            }
        };

        const onDocMouseOut = (ev: MouseEvent): void => {
            if (!currentHoverTile) {
                return;
            }
            const rel = ev.relatedTarget;
            if (rel instanceof Node && currentHoverTile.contains(rel)) {
                return;
            }
            resetHoverState();
        };

        const onDocScroll = (): void => {
            if (sharedTip.isVisible()) {
                sharedTip.hide();
            }
        };

        const onDocDragStart = (ev: DragEvent): void => {
            const target = ev.target;
            if (target instanceof Element && target.closest(".sticker-panel__pages")) {
                ev.preventDefault();
            }
        };

        document.addEventListener("click", onDocClick);
        document.addEventListener("contextmenu", onDocContextMenu);
        document.addEventListener("mouseover", onDocMouseOver);
        document.addEventListener("mouseout", onDocMouseOut);
        document.addEventListener("scroll", onDocScroll, { capture: true, passive: true });
        document.addEventListener("dragstart", onDocDragStart);

        handles.push({
            remove() {
                document.removeEventListener("click", onDocClick);
                document.removeEventListener("contextmenu", onDocContextMenu);
                document.removeEventListener("mouseover", onDocMouseOver);
                document.removeEventListener("mouseout", onDocMouseOut);
                document.removeEventListener("scroll", onDocScroll, { capture: true });
                document.removeEventListener("dragstart", onDocDragStart);
            },
        });
    }

    let hideGcTimer: ReturnType<typeof setTimeout> | null = null;
    let hideGcIdleId: number | null = null;

    function schedulePostCloseGc(panelCtx: any): void {
        if (hideGcTimer !== null) {
            clearTimeout(hideGcTimer);
            hideGcTimer = null;
        }
        if (hideGcIdleId !== null && typeof cancelIdleCallback === "function") {
            cancelIdleCallback(hideGcIdleId);
            hideGcIdleId = null;
        }
        const winGc = typeof window !== "undefined"
            ? (window as unknown as { gc?: () => void }).gc
            : undefined;
        if (typeof winGc !== "function") {
            return;
        }
        hideGcTimer = setTimeout(() => {
            hideGcTimer = null;
            if (panelCtx?.vShowStickerPanel) {
                return;
            }
            const run = (): void => {
                hideGcIdleId = null;
                if (panelCtx?.vShowStickerPanel) {
                    return;
                }
                try {
                    winGc();
                    stats.idleGcRuns++;
                }
                catch {}
            };
            if (typeof requestIdleCallback === "function") {
                hideGcIdleId = requestIdleCallback(run, { timeout: 2000 });
            }
            else {
                run();
            }
        }, 1500);
    }

    handles.push({
        remove() {
            resetHoverState();
            imgDeferrer.resetBatch();
            imgDeferrer.disconnectAll();
            disconnectPendingColsRos();
            colsConfigCache.clear();
            sharedTip.dispose();
            if (hideGcTimer !== null) {
                clearTimeout(hideGcTimer);
                hideGcTimer = null;
            }
            if (hideGcIdleId !== null && typeof cancelIdleCallback === "function") {
                cancelIdleCallback(hideGcIdleId);
                hideGcIdleId = null;
            }
        },
    });

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "emoji.faceRender",
                script: SCRIPT_GLOB.APP,
                arity: 6,
                hasStrings: [
                    "q-tooltips-v2",
                    "sticker_emoji--tooltip",
                    "bf-list-item",
                    "LoadingBlack",
                ],
                policy: "all",
            },
            detour(orig, e, a1, a2, a3, a4, a5) {
                const vnode = orig(e, a1, a2, a3, a4, a5);
                if (!vnode || vnode.type !== "div" || !e || !e.sticker) {
                    return vnode;
                }

                const p = vnode.props;
                let deferImgSrc = false;

                if (Array.isArray(vnode.dirs) && vnode.dirs.length > 1) {
                    vnode.dirs = [vnode.dirs[0]];
                }

                const firstChild = Array.isArray(vnode.children)
                    ? vnode.children[0]
                    : null;
                const slots = firstChild?.children;
                if (slots && typeof slots.activator === "function") {
                    const innerNodes = slots.activator({ props: EMPTY_PROPS });
                    const inner = Array.isArray(innerNodes)
                        ? innerNodes[0]
                        : innerNodes;
                    if (inner) {
                        if (inner.type === "img" && inner.props) {
                            const prev = inner.props as Record<string, unknown>;
                            const imgSrc = prev.src;
                            const isEager = imgDeferrer.shouldMountEager(e, imgSrc, e.useStatic, e.recent);
                            if (isEager) {
                                inner.props = buildFaceImgProps(prev, null);
                            }
                            else {
                                deferImgSrc = true;
                                inner.props = buildFaceImgProps(prev, String(imgSrc));
                                stats.emojiImgSrcDeferred++;
                            }
                            stats.emojiLazyImgs++;
                        }
                        vnode.children = [inner];
                        vnode.dynamicChildren = null;
                        vnode.patchFlag = 0;
                        stats.emojiFaceTooltipBypassed++;
                    }
                }

                if (p) {
                    delete p.onClick;
                    delete p.onMouseenter;
                    delete p.onMouseleave;
                    if (p.tabindex === undefined) {
                        p.tabindex = "-1";
                    }
                    if (p["aria-label"] === undefined && typeof e.sticker.name === "string" && e.sticker.name.length > 0) {
                        p["aria-label"] = e.sticker.name;
                    }
                    vnode[FACE_CTX_SYM] = e;
                    vnode[FACE_DEFER_SYM] = deferImgSrc;
                    const prevMounted = p.onVnodeMounted;
                    p.onVnodeMounted
                        = typeof prevMounted === "function"
                            ? (vn: any) => {
                                    onFaceVnodeMounted(vn);
                                    prevMounted(vn);
                                }
                            : onFaceVnodeMounted;
                    const prevUpdated = p.onVnodeUpdated;
                    if (typeof prevUpdated === "function") {
                        p.onVnodeUpdated = (vn: any, prev: any) => {
                            if (vn?.el && !faceByEl.has(vn.el)) {
                                faceByEl.set(vn.el, e);
                            }
                            prevUpdated(vn, prev);
                        };
                    }
                    const prevBeforeUnmount = p.onVnodeBeforeUnmount;
                    p.onVnodeBeforeUnmount
                        = typeof prevBeforeUnmount === "function"
                            ? (vn: any) => {
                                    onFaceVnodeBeforeUnmount(vn);
                                    prevBeforeUnmount(vn);
                                }
                            : onFaceVnodeBeforeUnmount;
                }
                return vnode;
            },
        },
        {
            target: {
                label: "emoji.collectionStickerRender",
                script: SCRIPT_GLOB.APP,
                arity: 6,
                hasStrings: [
                    "collection-sticker__tooltips",
                    "collection-sticker",
                    "q-tooltips-v2",
                    "dt-el",
                ],
                policy: "all",
            },
            detour(orig, e, a1, a2, a3, a4, a5) {
                const vnode = orig(e, a1, a2, a3, a4, a5);
                if (!vnode || vnode.type !== "div" || !e || !e.sticker) {
                    return vnode;
                }
                if (Array.isArray(vnode.dirs)) {
                    vnode.dirs = null;
                }
                const firstChild = Array.isArray(vnode.children)
                    ? vnode.children[0]
                    : null;
                const slots = firstChild?.children;
                if (slots && typeof slots.activator === "function") {
                    const innerNodes = slots.activator({ props: EMPTY_PROPS });
                    const inner = Array.isArray(innerNodes)
                        ? innerNodes[0]
                        : innerNodes;
                    if (inner) {
                        if (inner.props) {
                            if (inner.props.ondragstart !== undefined) {
                                delete inner.props.ondragstart;
                            }
                            inner.props.draggable = false;
                            if (!inner.props.loading || inner.props.loading === "eager") {
                                inner.props.loading = "lazy";
                            }
                        }
                        vnode.children = [inner];
                        vnode.dynamicChildren = null;
                        vnode.patchFlag = 0;
                        stats.emojiCollTooltipBypassed++;
                    }
                }
                const p = vnode.props;
                if (p) {
                    delete p.onClick;
                    delete p.onContextmenu;
                    delete p.onMouseenter;
                    delete p.onMouseleave;
                    if (p.tabindex === undefined) {
                        p.tabindex = "-1";
                    }
                    vnode[COLL_CTX_SYM] = e;
                    const prevMounted = p.onVnodeMounted;
                    p.onVnodeMounted
                        = typeof prevMounted === "function"
                            ? (vn: any) => {
                                    onCollVnodeMounted(vn);
                                    prevMounted(vn);
                                }
                            : onCollVnodeMounted;
                    const prevUpdated = p.onVnodeUpdated;
                    p.onVnodeUpdated
                        = typeof prevUpdated === "function"
                            ? (vn: any, prev: any) => {
                                    onCollVnodeUpdated(vn);
                                    prevUpdated(vn, prev);
                                }
                            : onCollVnodeUpdated;
                    const prevBeforeUnmount = p.onVnodeBeforeUnmount;
                    p.onVnodeBeforeUnmount
                        = typeof prevBeforeUnmount === "function"
                            ? (vn: any) => {
                                    onCollVnodeBeforeUnmount(vn);
                                    prevBeforeUnmount(vn);
                                }
                            : onCollVnodeBeforeUnmount;
                }
                return vnode;
            },
        },
        {
            target: {
                label: "emoji.stickerPanelRender",
                script: SCRIPT_GLOB.APP,
                arity: 6,
                hasStrings: [
                    "sticker-panel-ref",
                    "sticker-panel__pages",
                    "RecentUsedQQFace",
                    "yellow-face-panel",
                    "MallPackage",
                    "PackageIconBar",
                ],
                policy: "all",
            },
            detour(orig, e, a1, a2, a3, a4, a5) {
                const vnode = orig(e, a1, a2, a3, a4, a5);
                if (!e || !e.vShowStickerPanel || !vnode || !Array.isArray(vnode.children)) {
                    return vnode;
                }
                const panel = vnode.children[0];
                const inner = panel && Array.isArray(panel.children)
                    ? panel.children[1]
                    : null;
                const pages = inner && Array.isArray(inner.children)
                    ? inner.children[0]
                    : null;
                if (!pages || !Array.isArray(pages.children) || pages.children.length < 5) {
                    return vnode;
                }

                let cmtTemplate: any = null;
                for (let i = 0; i < pages.children.length; i++) {
                    const ch = pages.children[i];
                    if (ch && typeof ch.type === "symbol" && ch.children === "v-if") {
                        cmtTemplate = ch;
                        break;
                    }
                }
                if (!cmtTemplate) {
                    return vnode;
                }

                const dyn = panel && Array.isArray(panel.dynamicChildren)
                    ? panel.dynamicChildren
                    : null;
                const replaceSlotWithComment = (slotIdx: number): boolean => {
                    const oldNode = pages.children[slotIdx];
                    if (!oldNode || oldNode.type === cmtTemplate.type) {
                        return false;
                    }
                    const cmt = {
                        ...cmtTemplate,
                        el: null,
                        anchor: null,
                        component: null,
                        dirs: null,
                        dynamicChildren: null,
                        patchFlag: 0,
                    };
                    pages.children[slotIdx] = cmt;
                    if (dyn) {
                        const dIdx = dyn.indexOf(oldNode);
                        if (dIdx !== -1) {
                            dyn[dIdx] = cmt;
                        }
                    }
                    return true;
                };

                if (!e.vShowQQFaces && replaceSlotWithComment(0)) {
                    stats.emojiQQFacesDeferred++;
                }
                if (!e.vShowCollection && replaceSlotWithComment(1)) {
                    stats.emojiCollectionDeferred++;
                }
                return vnode;
            },
        },
        {
            target: {
                label: "emoji.updateColumnsCount",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                hasStrings: ["[StickerPanel/GridColumns]", ".sticker-list"],
                readsProps: ["gridConfig", "clientWidth"],
                writesProps: ["columnsCount"],
                policy: "all",
            },
            detour(orig) {
                const cfg = this?.gridConfig;
                const root = this?.$el as Element | undefined;
                if (!cfg || !root || typeof root.querySelector !== "function") {
                    return orig();
                }
                const scrollSelector = cfg.scrollSelector || ".sticker-list";
                const paddingLeft = cfg.paddingLeft || 0;
                const paddingRight = cfg.paddingRight || 0;
                const itemWidth = cfg.itemWidth;
                const itemGap = cfg.itemGap || 0;
                const layoutType = cfg.layoutType || "gap";
                const componentName = cfg.componentName || "GridColumns";
                const cfgKey = `${componentName}|${scrollSelector}|${itemWidth}|${itemGap}|${paddingLeft}|${paddingRight}|${layoutType}`;
                const winW = typeof window !== "undefined"
                    ? window.innerWidth
                    : 0;

                const cached = colsConfigCache.get(cfgKey);
                if (cached && cached.winW === winW) {
                    stats.emojiColsCacheHits++;
                    if (this.columnsCount !== cached.cols) {
                        this.columnsCount = cached.cols;
                    }
                    return;
                }

                if (scheduleOneShotResizeColsMeasure(this, root, cfg, cfgKey)) {
                    if (!this.columnsCount) {
                        this.columnsCount = cfg.defaultColumns;
                    }
                    return;
                }

                const scrollEl = root.querySelector(scrollSelector);
                const width = scrollEl ? scrollEl.clientWidth : 0;
                if (!width) {
                    const defCols = cfg.defaultColumns;
                    if (this.columnsCount !== defCols) {
                        this.columnsCount = defCols;
                    }
                    return;
                }
                const cols = computeColumnsFromWidth(width, cfg);
                colsConfigCache.set(cfgKey, { cols, winW });
                if (this.columnsCount !== cols) {
                    this.columnsCount = cols;
                }
            },
        },
        {
            target: {
                label: "emoji.hide",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["refStickerExpressionSearch", "FACE_PANEL_CLOSE"],
                writesProps: ["vShowStickerPanel", "isRecentUsed"],
                callsMethods: ["emitHide"],
                policy: "all",
            },
            detour(orig) {
                const wasOpen = Boolean(this?.vShowStickerPanel);
                if (wasOpen) {
                    resetHoverState();
                    imgDeferrer.resetBatch();
                    imgDeferrer.disconnectAll();
                    disconnectPendingColsRos();
                }
                const res = orig();
                if (wasOpen) {
                    schedulePostCloseGc(this);
                }
                return res;
            },
        },
    ];

    handles.push(...batcher.inlineAll(specs, { watchFutureScripts: true }));
    return handles;
}
