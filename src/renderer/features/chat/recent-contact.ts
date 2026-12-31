import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const CHAT_TYPE_GROUP_HELPER = 7;

interface RangeState {
    from: number;
    len: number;
    ds: unknown;
}

interface PendingScrollEntry {
    rafId: number | null;
    arg: unknown;
}

function arraySliceEquals(src: readonly unknown[], start: number, end: number, cached: readonly unknown[] | undefined): boolean {
    const len = end - start;
    if (!cached || cached.length !== len) return false;
    for (let i = 0; i < len; i++) {
        if (src[start + i] !== cached[i]) return false;
    }
    return true;
}

function shallowArrayEquals(a: unknown, b: unknown): boolean {
    if (a === b) return true;
    if (!Array.isArray(a) || !Array.isArray(b) || a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) {
        if (a[i] !== b[i]) return false;
    }
    return true;
}

export function installRecentContactOptimize(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
    includeScrollIntoViewDefer = true,
): HookHandleLike[] {
    const handles: HookHandleLike[] = [];
    const pinnedSliceCache = new WeakMap<object, unknown[]>();
    const unpinnedSliceCache = new WeakMap<object, unknown[]>();
    const lastUnpinnedState = new WeakMap<object, RangeState>();
    const lastPinnedState = new WeakMap<object, RangeState>();
    const pendingVlistScroll = new WeakMap<object, PendingScrollEntry>();
    const activeVlistScrollSet = new Set<PendingScrollEntry>();
    let rcScrollRafId: number | null = null;

    handles.push({
        remove() {
            for (const entry of activeVlistScrollSet) {
                if (entry.rafId !== null && typeof cancelAnimationFrame === "function") {
                    cancelAnimationFrame(entry.rafId);
                }
            }
            activeVlistScrollSet.clear();
            if (rcScrollRafId !== null && typeof cancelAnimationFrame === "function") {
                cancelAnimationFrame(rcScrollRafId);
            }
            rcScrollRafId = null;
        },
    });

    const isPoolWindow
        = typeof location !== "undefined"
            && typeof location.href === "string"
            && (location.href.includes("chatPoolWin=1")
                || location.href.includes("hiddenPoolBaseWin=1")
                || location.href.includes("#/blank"));

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "rc.getAbstracts",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: [
                    "rCItemData",
                    "abstractContent",
                    "msgTime",
                    "draftTime",
                    "draft",
                    "chatType",
                    "listOfSpecificEventTypeInfosInMsgBox",
                    "authStore",
                    "abstractParser",
                ],
                callsMethods: ["getGroupHelperAbstracts", "handleAbstract", "isShowDraftContent"],
                policy: "all",
            },
            detour(orig) {
                const d = this?.rCItemData;
                const authData = this?.authStore?.authData;
                const parser = this?.abstractParser;
                if (!d || !authData || !parser) {
                    return orig();
                }
                const chatType = d.chatType;
                if (chatType === CHAT_TYPE_GROUP_HELPER) {
                    stats.rcAbstractFast++;
                    return this.getGroupHelperAbstracts();
                }
                stats.rcAbstractFast++;
                return parser.handleAbstract({
                    abstracts: d.abstractContent,
                    selfUid: authData.uid,
                    senderUid: d.senderUid,
                    chatType,
                    senderName: this.senderName,
                    msgBox: d.listOfSpecificEventTypeInfosInMsgBox,
                    showDraftContent: this.isShowDraftContent(d.msgTime, d.draftTime),
                    draft: this.showDraft
                        ? d.draft
                        : [],
                    anonymousFlag: d.anonymousFlag,
                    isBeat: d.isBeat,
                    guildMsg: d.guildMsg,
                    guildMsgType: d.guildMsgType,
                    guildContactInfo: d.guildContactInfo,
                    peerUid: d.peerUid,
                    peerUin: d.peerUin,
                    peerName: d.peerName,
                    remark: d.remark,
                    memberName: d.memberName,
                    sendNickName: d.sendNickName,
                    sendMemberName: d.sendMemberName,
                });
            },
        },
        {
            target: {
                label: "rc.getAbstractKey",
                script: SCRIPT_GLOB.APP,
                arity: 2,
                readsProps: ["contactId"],
                callsMethods: ["stringify"],
                policy: "all",
            },
            detour(orig, seg, index) {
                if (seg && typeof seg === "object") {
                    const c = seg.content;
                    if (typeof c === "string" || typeof c === "number") {
                        stats.rcAbstractKeyFast++;
                        return `${this.contactId}_${index}_${seg.type ?? ""}_${c}_${seg.faceType ?? ""}_${seg.contentStyle ?? ""}`;
                    }
                    if (seg.type === "combination" && c && typeof c.content === "string") {
                        stats.rcAbstractKeyFast++;
                        return `${this.contactId}_${index}_comb_${c.content}`;
                    }
                }
                return orig(seg, index);
            },
        },
        {
            target: {
                label: "rc.scheduleAIAssistantPreload",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["chatType", "KChatTypeAIAssistant"],
                callsMethods: ["requestIdleCallback"],
                policy: "all",
            },
            detour() {
                stats.speculativePreloadsDeferred++;
            },
        },
        {
            target: {
                label: "ai.preload",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["preloadPromise", "recommendationService"],
                callsMethods: ["prefetchHint", "loadView"],
                policy: "all",
            },
            detour() {
                stats.speculativePreloadsDeferred++;
                return Promise.resolve();
            },
        },
        {
            target: {
                label: "md.preload",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["isInitialized", "initPromise"],
                callsMethods: ["ensureInitStarted"],
                policy: "all",
            },
            detour(orig, opts) {
                if (isPoolWindow || opts?.idle) {
                    stats.speculativePreloadsDeferred++;
                    return Promise.resolve();
                }
                return orig(opts);
            },
        },
        {
            target: {
                label: "rc.pinnedCacheList",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["rCList", "pinnedInCacheCount"],
                callsMethods: ["slice"],
                hasNumbers: [0],
                irPattern: [
                    { kind: "CallMethod", str: "slice", arity: 2 },
                ],
                policy: "all",
            },
            detour(orig) {
                const list = this?.rCList;
                if (!Array.isArray(list)) {
                    return orig();
                }
                const rawEnd = this.pinnedInCacheCount;
                const end = rawEnd > 0
                    ? (rawEnd < list.length
                            ? rawEnd
                            : list.length)
                    : 0;
                const cached = pinnedSliceCache.get(this);
                if (cached && arraySliceEquals(list, 0, end, cached)) {
                    stats.rcSliceCacheHits++;
                    return cached;
                }
                const fresh = list.slice(0, end);
                pinnedSliceCache.set(this, fresh);
                return fresh;
            },
        },
        {
            target: {
                label: "rc.unpinnedCacheList",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                readsProps: ["rCList", "pinnedInCacheCount"],
                callsMethods: ["slice"],
                irPattern: [
                    { kind: "CallMethod", str: "slice", arity: 1 },
                ],
                policy: "all",
            },
            detour(orig) {
                const list = this?.rCList;
                if (!Array.isArray(list)) {
                    return orig();
                }
                const rawStart = this.pinnedInCacheCount;
                const start = rawStart > 0
                    ? (rawStart < list.length
                            ? rawStart
                            : list.length)
                    : 0;
                const end = list.length;
                const cached = unpinnedSliceCache.get(this);
                if (cached && arraySliceEquals(list, start, end, cached)) {
                    stats.rcSliceCacheHits++;
                    return cached;
                }
                const fresh = list.slice(start);
                unpinnedSliceCache.set(this, fresh);
                return fresh;
            },
        },
        {
            target: {
                label: "rc.handleUnpinnedRangeChange",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                readsProps: ["dataSourceFrom", "renderSize", "sectionRanges"],
                writesProps: ["unpinned"],
                callsMethods: ["scheduleFlushRanges"],
                policy: "all",
            },
            detour(orig, range) {
                if (this && range && this.sectionRanges) {
                    const from = range.renderSize > 0
                        ? range.dataSourceFrom
                        : -1;
                    const len = range.renderSize > 0
                        ? range.renderSize
                        : 0;
                    const ds = this.unpinnedDataSource;
                    const prev = lastUnpinnedState.get(this);
                    const cur = this.sectionRanges.unpinned;
                    const curMatches
                        = len > 0
                            ? Boolean(cur && cur.from === from && cur.length === len)
                            : cur === undefined;
                    if (prev && curMatches && prev.from === from && prev.len === len && prev.ds === ds) {
                        stats.rcRangeNoopSkips++;
                        return;
                    }
                    lastUnpinnedState.set(this, { from, len, ds });
                }
                return orig(range);
            },
        },
        {
            target: {
                label: "rc.handlePinnedRangeChange",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                readsProps: ["sectionRanges"],
                writesProps: ["pinned"],
                callsMethods: ["scheduleFlushRanges"],
                policy: "all",
            },
            detour(orig, range) {
                if (this && this.sectionRanges) {
                    const from = range
                        ? range.from
                        : -1;
                    const len = range
                        ? range.length
                        : -1;
                    const ds = this.mainRCStore?.pinnedCacheList;
                    const prev = lastPinnedState.get(this);
                    const cur = this.sectionRanges.pinned;
                    const curMatches = range
                        ? Boolean(cur && cur.from === from && cur.length === len)
                        : cur === range;
                    if (prev && curMatches && prev.from === from && prev.len === len && prev.ds === ds) {
                        stats.rcRangeNoopSkips++;
                        return;
                    }
                    lastPinnedState.set(this, { from, len, ds });
                }
                return orig(range);
            },
        },
        {
            target: {
                label: "vlistRc.handleScroll",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                isAsync: true,
                readsProps: [
                    "direction",
                    "bufferSize",
                    "viewport",
                    "inner",
                    "itemHeight",
                ],
                callsMethods: ["getBoundingClientRect", "handleTopIn", "handleBottomIn"],
                policy: "all",
            },
            detour(orig, a0) {
                if (!this || !a0 || typeof requestAnimationFrame !== "function") {
                    return orig(a0);
                }
                let entry = pendingVlistScroll.get(this);
                if (entry) {
                    entry.arg = a0;
                    stats.vlistScrollCoalesced++;
                    return;
                }
                entry = { rafId: null, arg: a0 };
                pendingVlistScroll.set(this, entry);
                activeVlistScrollSet.add(entry);
                entry.rafId = requestAnimationFrame(() => {
                    entry.rafId = null;
                    if (pendingVlistScroll.get(this) === entry) {
                        pendingVlistScroll.delete(this);
                    }
                    activeVlistScrollSet.delete(entry);
                    try {
                        if (this.viewport && this.viewport.isConnected === false) {
                            return;
                        }
                        orig.call(this, entry.arg);
                    }
                    catch {}
                });
            },
        },
        {
            target: {
                label: "vlistRc.setDataRange",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                readsProps: [
                    "totalCount",
                    "bufferSize",
                    "renderSize",
                    "estimatedTopCount",
                    "dataSource",
                    "currentDataRange",
                ],
                writesProps: ["renderedList", "currentDataRange"],
                callsMethods: ["getRenderRange", "slice", "renderRangeChange"],
                policy: "all",
            },
            detour(orig, a0) {
                if (!this || !Array.isArray(this.dataSource) || !this.currentDataRange) {
                    return orig(a0);
                }
                const range = a0?.length
                    ? a0
                    : this.getRenderRange();
                let from = range.from;
                let length = range.length;
                const totalCount = this.totalCount;
                if (!a0 && length !== 0) {
                    from = Math.max(from - this.bufferSize, 0);
                    length = Math.min(totalCount, Math.max(length + this.bufferSize * 2, this.renderSize));
                }
                const dataSourceFrom = from - this.estimatedTopCount;
                const startIdx = Math.max(dataSourceFrom, 0);
                const endIdx = Math.max(dataSourceFrom + length, 0);
                const sliceLen = endIdx > startIdx
                    ? Math.min(endIdx, this.dataSource.length) - startIdx
                    : 0;
                const obj = {
                    from,
                    length: sliceLen > 0
                        ? sliceLen
                        : 0,
                };
                this.renderRangeChange({ ...obj, dataSourceFrom, renderSize: length });

                if (
                    this.currentDataRange.from === obj.from
                    && this.currentDataRange.length === obj.length
                    && Array.isArray(this.renderedList)
                    && this.renderedList.length === obj.length
                    && arraySliceEquals(this.dataSource, startIdx, startIdx + obj.length, this.renderedList)
                ) {
                    stats.vlistRangeNoopSkips++;
                    return;
                }
                const nextList = this.dataSource.slice(startIdx, endIdx);
                if (
                    this.currentDataRange.from === obj.from
                    && this.currentDataRange.length === nextList.length
                    && shallowArrayEquals(this.renderedList, nextList)
                ) {
                    stats.vlistRangeNoopSkips++;
                    return;
                }
                this.renderedList = nextList;
                this.currentDataRange = { from, length: nextList.length };
                if (typeof this.$nextTick === "function") {
                    this.$nextTick(() => {
                        if (typeof this.bfListUpdate === "function") {
                            this.bfListUpdate();
                        }
                    });
                }
            },
        },
        {
            target: {
                label: "rc.handleRenderRangeChanged",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: [
                    "[RecentContact/RCEndlessListStore]",
                    "handleRenderRangeChanged",
                    "preRenderData:",
                ],
                callsMethods: ["setCurRenderData", "getRelativeMoveCount", "getBufferCount"],
                policy: "all",
            },
            detour(orig, a0) {
                if (!this || !a0 || typeof this.setCurRenderData !== "function") {
                    return orig(a0);
                }
                stats.rcRangeLogSkips++;
                const from = a0.from;
                const renderCount = a0.renderCount;
                const endIdx = from + renderCount - 1;
                const downDist = this.cacheCount - 1 - endIdx;
                const distDiff = Math.abs(downDist - from);
                const bufferCount = this.getBufferCount(a0);
                const prevRenderData = this.curRenderData;
                this.setCurRenderData(a0);
                if (
                    !(distDiff < bufferCount || this.pendingReq || this.isRenderEmpty(a0))
                    && (!this.isRenderStatic(a0, prevRenderData) || this.isRenderRangeOutsideCache(a0))
                ) {
                    const relativeMoveCount = this.getRelativeMoveCount(distDiff);
                    if (downDist > from) {
                        if (this.isRenderDownInFirstPage(a0, prevRenderData)) {
                            return;
                        }
                        return this.handleUpRenderRangeChange(relativeMoveCount);
                    }
                    if (!this.isRenderUpInLastPage(a0, prevRenderData)) {
                        return this.handleDownRenderRangeChange(relativeMoveCount);
                    }
                }
            },
        },
    ];

    if (includeScrollIntoViewDefer) {
        specs.push({
            target: {
                label: "rc.handleIsSelectedChange",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: [
                    "$el",
                    "scrollIntoView",
                    "block",
                    "nearest",
                ],
                callsMethods: ["scrollIntoView"],
                policy: "all",
            },
            detour(orig, isSelected) {
                if (!isSelected) return;
                if (typeof requestAnimationFrame !== "function") {
                    return orig(isSelected);
                }
                const el = this?.$el;
                if (!el || typeof el.scrollIntoView !== "function") {
                    return orig(isSelected);
                }
                if (rcScrollRafId !== null && typeof cancelAnimationFrame === "function") {
                    cancelAnimationFrame(rcScrollRafId);
                }
                stats.rcScrollIntoViewDeferred++;
                rcScrollRafId = requestAnimationFrame(() => {
                    rcScrollRafId = null;
                    try {
                        if (this.isSelected === false) return;
                        const curEl = this.$el || el;
                        if (curEl && curEl.isConnected !== false && typeof curEl.scrollIntoView === "function") {
                            curEl.scrollIntoView({ block: "nearest" });
                        }
                    }
                    catch {}
                });
            },
        });
    }

    handles.push(...batcher.inlineAll(specs, { watchFutureScripts: true }));
    return handles;
}
