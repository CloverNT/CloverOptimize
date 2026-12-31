import type { HookHandleLike, RendererJsStats, WarnLogger } from "../../../shared";

const SPRITE_ID = "clover-svg-sprite";
const SVG_NS = "http://www.w3.org/2000/svg";
const XLINK_NS = "http://www.w3.org/1999/xlink";
const ICON_PREFIX = "/_upper_/resource/icons/";
const PENDING_HREF_ATTR = "data-clover-svg-href";
const SPRITE_HOST_STYLE
    = "position:fixed;left:-9999px;top:-9999px;width:0;height:0;overflow:hidden;pointer-events:none;";

const COPY_ATTRS = [
    "viewBox",
    "preserveAspectRatio",
    "fill",
    "fill-rule",
    "fill-opacity",
    "stroke",
    "stroke-width",
    "stroke-linecap",
    "stroke-linejoin",
    "stroke-miterlimit",
    "stroke-opacity",
    "clip-rule",
    "color",
] as const;

export function isEligibleIconHref(href: unknown): href is string {
    if (typeof href !== "string" || href.length === 0) return false;
    const hashIdx = href.indexOf("#");
    if (hashIdx <= 0) return false;
    const path = href.slice(0, hashIdx);
    return path.startsWith(ICON_PREFIX) && path.endsWith(".svg");
}

export function isSafeInlineSvgText(svgText: unknown): svgText is string {
    if (typeof svgText !== "string" || svgText.length === 0 || svgText.length > 32_768) {
        return false;
    }
    const lower = svgText.toLowerCase();
    if (
        lower.includes("url(#")
        || lower.includes("<defs")
        || lower.includes("<clippath")
        || lower.includes("<mask")
        || lower.includes("<lineargradient")
        || lower.includes("<radialgradient")
        || lower.includes("<filter")
        || lower.includes("<pattern")
        || lower.includes("<style")
        || lower.includes("<script")
        || lower.includes("<foreignobject")
        || lower.includes("<animate")
    ) {
        return false;
    }
    return lower.includes("<svg");
}

function isHrefAttrName(name: unknown): boolean {
    if (typeof name !== "string") return false;
    return name === "href" || name === "xlink:href" || name.toLowerCase() === "href" || name.toLowerCase() === "xlink:href";
}

export function installSvgSpriteOptimize(
    stats: RendererJsStats,
    log?: WarnLogger,
): HookHandleLike[] {
    if (
        typeof document === "undefined"
        || typeof fetch !== "function"
        || typeof DOMParser === "undefined"
    ) {
        return [];
    }

    let spriteSvg: SVGSVGElement | null = null;
    let spriteDefs: Element | null = null;
    let nextSymId = 1;
    let disposed = false;

    const symbolCache = new Map<string, Promise<string | null> | string | null>();
    const latestRequestedHref = new WeakMap<Element, string>();
    const parser = new DOMParser();

    const svgUseProto = typeof SVGUseElement !== "undefined"
        ? SVGUseElement.prototype
        : null;
    const elemProto = typeof Element !== "undefined"
        ? Element.prototype
        : null;
    const nativeSetAttr = elemProto?.setAttribute || svgUseProto?.setAttribute;
    const nativeSetAttrNS = elemProto?.setAttributeNS || svgUseProto?.setAttributeNS;
    const nativeRemoveAttr = elemProto?.removeAttribute || svgUseProto?.removeAttribute;
    const nativeRemoveAttrNS = elemProto?.removeAttributeNS || svgUseProto?.removeAttributeNS;

    function ensureSprite(): Element | null {
        if (spriteSvg && spriteSvg.isConnected && spriteDefs) {
            return spriteDefs;
        }
        const existing = document.getElementById(SPRITE_ID);
        if (existing instanceof SVGSVGElement) {
            spriteSvg = existing;
            spriteSvg.style.cssText = SPRITE_HOST_STYLE;
            spriteDefs = existing.querySelector("defs") || existing;
            return spriteDefs;
        }
        const host = document.body || document.documentElement;
        if (!host) return null;
        spriteSvg = document.createElementNS(SVG_NS, "svg");
        spriteSvg.id = SPRITE_ID;
        spriteSvg.setAttribute("aria-hidden", "true");
        spriteSvg.style.cssText = SPRITE_HOST_STYLE;
        spriteDefs = document.createElementNS(SVG_NS, "defs");
        spriteSvg.appendChild(spriteDefs);
        host.appendChild(spriteSvg);
        return spriteDefs;
    }

    function clearPendingAttr(useEl: Element): void {
        try {
            if (nativeRemoveAttr) nativeRemoveAttr.call(useEl, PENDING_HREF_ATTR);
            else useEl.removeAttribute(PENDING_HREF_ATTR);
        }
        catch {}
    }

    function clearInlinedHref(useEl: Element): void {
        if (typeof useEl.getAttribute !== "function") return;
        clearPendingAttr(useEl);
        const cur = useEl.getAttribute("href");
        if (typeof cur === "string" && cur.startsWith("#clover-ico-")) {
            try {
                if (nativeRemoveAttr) nativeRemoveAttr.call(useEl, "href");
                else useEl.removeAttribute("href");
            }
            catch {}
        }
    }

    function applyLocalHash(useEl: Element, symId: string, isPreIntercept: boolean): void {
        if (disposed || !useEl || !symId) return;
        const localRef = `#${symId}`;
        const curHref = typeof useEl.getAttribute === "function"
            ? useEl.getAttribute("href")
            : null;
        const curPending
            = typeof useEl.getAttribute === "function"
                ? useEl.getAttribute(PENDING_HREF_ATTR)
                : null;
        if (curHref === localRef && !curPending) {
            return;
        }
        ensureSprite();
        clearPendingAttr(useEl);
        try {
            if (nativeRemoveAttrNS) nativeRemoveAttrNS.call(useEl, XLINK_NS, "href");
            else useEl.removeAttributeNS(XLINK_NS, "href");
        }
        catch {}
        try {
            if (nativeRemoveAttr) nativeRemoveAttr.call(useEl, "xlink:href");
            else useEl.removeAttribute("xlink:href");
        }
        catch {}
        if (nativeSetAttr) {
            nativeSetAttr.call(useEl, "href", localRef);
        }
        else {
            useEl.setAttribute("href", localRef);
        }
        stats.svgUseInlined++;
        if (isPreIntercept) {
            stats.svgUsePreIntercepted++;
        }
    }

    function applyFallbackExternal(useEl: Element, rawHref: string): void {
        if (disposed || !useEl || !rawHref) return;
        clearInlinedHref(useEl);
        if (nativeSetAttr) {
            nativeSetAttr.call(useEl, "href", rawHref);
        }
        else {
            useEl.setAttribute("href", rawHref);
        }
    }

    function resolvePendingClones(rawHref: string, symId: string | null): void {
        if (disposed || typeof document === "undefined" || typeof document.querySelectorAll !== "function") {
            return;
        }
        const pendingNodes = document.querySelectorAll(`use[${PENDING_HREF_ATTR}]`);
        for (let i = 0; i < pendingNodes.length; i++) {
            const node = pendingNodes[i];
            if (!node || typeof node.getAttribute !== "function") continue;
            if (node.getAttribute(PENDING_HREF_ATTR) !== rawHref) continue;
            const latest = latestRequestedHref.get(node);
            if (latest !== undefined && latest !== rawHref) continue;
            if (symId) {
                applyLocalHash(node, symId, true);
            }
            else {
                applyFallbackExternal(node, rawHref);
            }
        }
    }

    function loadAndDefineSymbol(href: string): Promise<string | null> | string | null {
        if (symbolCache.has(href)) {
            return symbolCache.get(href) ?? null;
        }
        const hashIdx = href.indexOf("#");
        const url = href.slice(0, hashIdx);
        const fragId = href.slice(hashIdx + 1);

        const pending = fetch(url)
            .then(res => (res && res.ok
                ? res.text()
                : undefined))
            .then((txt) => {
                if (disposed) {
                    symbolCache.delete(href);
                    return null;
                }
                if (txt === undefined) {
                    symbolCache.delete(href);
                    return null;
                }
                if (!txt || !isSafeInlineSvgText(txt)) {
                    symbolCache.set(href, null);
                    return null;
                }
                const doc = parser.parseFromString(txt, "image/svg+xml");
                if (!doc || doc.querySelector("parsererror")) {
                    symbolCache.set(href, null);
                    return null;
                }
                const srcEl = (fragId && doc.getElementById(fragId)) || doc.documentElement;
                if (!srcEl || srcEl.tagName.toLowerCase() === "parsererror") {
                    symbolCache.set(href, null);
                    return null;
                }
                const defs = ensureSprite();
                if (!defs) {
                    symbolCache.delete(href);
                    return null;
                }

                const symId = `clover-ico-${nextSymId++}`;
                const sym = document.createElementNS(SVG_NS, "symbol");
                sym.id = symId;
                for (let i = 0; i < COPY_ATTRS.length; i++) {
                    const a = COPY_ATTRS[i];
                    const v = srcEl.getAttribute(a) || doc.documentElement?.getAttribute(a);
                    if (v !== null && v !== undefined) {
                        sym.setAttribute(a, v);
                    }
                }
                if (!sym.getAttribute("viewBox")) {
                    const rw = Number.parseFloat(
                        srcEl.getAttribute("width") || doc.documentElement?.getAttribute("width") || "",
                    );
                    const rh = Number.parseFloat(
                        srcEl.getAttribute("height") || doc.documentElement?.getAttribute("height") || "",
                    );
                    if (Number.isFinite(rw) && rw > 0 && Number.isFinite(rh) && rh > 0) {
                        sym.setAttribute("viewBox", `0 0 ${rw} ${rh}`);
                    }
                }
                const srcTag = String(srcEl.tagName || "").toLowerCase();
                if (srcTag === "svg" || srcTag === "symbol") {
                    const children = srcEl.childNodes;
                    for (let i = 0; i < children.length; i++) {
                        const ch = children[i];
                        if (ch.nodeType === 1) {
                            sym.appendChild(document.importNode(ch, true));
                        }
                    }
                }
                else {
                    const cloned = document.importNode(srcEl, true);
                    if (cloned instanceof Element) {
                        cloned.removeAttribute("id");
                    }
                    sym.appendChild(cloned);
                }
                defs.appendChild(sym);
                symbolCache.set(href, symId);
                stats.svgDocsEliminated++;
                return symId;
            })
            .catch(() => {
                symbolCache.delete(href);
                return null;
            });

        symbolCache.set(href, pending);
        return pending;
    }

    function handlePreIntercept(
        useEl: Element,
        rawHref: string,
        fallbackInvoke: () => void,
    ): void {
        latestRequestedHref.set(useEl, rawHref);
        const entry = loadAndDefineSymbol(rawHref);
        if (typeof entry === "string") {
            applyLocalHash(useEl, entry, true);
            return;
        }
        if (entry === null) {
            clearInlinedHref(useEl);
            fallbackInvoke();
            return;
        }
        if (entry instanceof Promise) {
            clearInlinedHref(useEl);
            try {
                if (nativeSetAttr) nativeSetAttr.call(useEl, PENDING_HREF_ATTR, rawHref);
                else useEl.setAttribute(PENDING_HREF_ATTR, rawHref);
            }
            catch {}
            void entry.then((symId) => {
                if (disposed) return;
                if (latestRequestedHref.get(useEl) === rawHref) {
                    if (symId) {
                        applyLocalHash(useEl, symId, true);
                    }
                    else {
                        clearInlinedHref(useEl);
                        fallbackInvoke();
                    }
                }
                resolvePendingClones(rawHref, symId);
            });
        }
    }

    let ownSetAttrDesc: PropertyDescriptor | null = null;
    let ownSetAttrNSDesc: PropertyDescriptor | null = null;
    let ownRemoveAttrDesc: PropertyDescriptor | null = null;
    let ownRemoveAttrNSDesc: PropertyDescriptor | null = null;
    let patchedProto = false;

    if (svgUseProto && nativeSetAttr && nativeSetAttrNS) {
        ownSetAttrDesc = Object.getOwnPropertyDescriptor(svgUseProto, "setAttribute") ?? null;
        ownSetAttrNSDesc = Object.getOwnPropertyDescriptor(svgUseProto, "setAttributeNS") ?? null;
        ownRemoveAttrDesc = Object.getOwnPropertyDescriptor(svgUseProto, "removeAttribute") ?? null;
        ownRemoveAttrNSDesc = Object.getOwnPropertyDescriptor(svgUseProto, "removeAttributeNS") ?? null;
        try {
            Object.defineProperty(svgUseProto, "setAttribute", {
                configurable: true,
                writable: true,
                value: function setAttribute(this: Element, name: string, value: string) {
                    if (!disposed && isHrefAttrName(name)) {
                        const strVal = String(value ?? "");
                        if (isEligibleIconHref(strVal)) {
                            handlePreIntercept(this, strVal, () => nativeSetAttr.call(this, name, value));
                            return;
                        }
                        latestRequestedHref.delete(this);
                        clearPendingAttr(this);
                        if (name !== "href") {
                            clearInlinedHref(this);
                        }
                    }
                    return nativeSetAttr.call(this, name, value);
                },
            });
            Object.defineProperty(svgUseProto, "setAttributeNS", {
                configurable: true,
                writable: true,
                value: function setAttributeNS(this: Element, ns: string | null, name: string, value: string) {
                    if (!disposed && isHrefAttrName(name)) {
                        const strVal = String(value ?? "");
                        if (isEligibleIconHref(strVal)) {
                            handlePreIntercept(this, strVal, () => nativeSetAttrNS.call(this, ns, name, value));
                            return;
                        }
                        latestRequestedHref.delete(this);
                        clearPendingAttr(this);
                        if (ns === XLINK_NS || name !== "href") {
                            clearInlinedHref(this);
                        }
                    }
                    return nativeSetAttrNS.call(this, ns, name, value);
                },
            });
            if (nativeRemoveAttr) {
                Object.defineProperty(svgUseProto, "removeAttribute", {
                    configurable: true,
                    writable: true,
                    value: function removeAttribute(this: Element, name: string) {
                        if (!disposed && isHrefAttrName(name)) {
                            latestRequestedHref.delete(this);
                            clearInlinedHref(this);
                        }
                        return nativeRemoveAttr.call(this, name);
                    },
                });
            }
            if (nativeRemoveAttrNS) {
                Object.defineProperty(svgUseProto, "removeAttributeNS", {
                    configurable: true,
                    writable: true,
                    value: function removeAttributeNS(this: Element, ns: string | null, name: string) {
                        if (!disposed && isHrefAttrName(name)) {
                            latestRequestedHref.delete(this);
                            clearInlinedHref(this);
                        }
                        return nativeRemoveAttrNS.call(this, ns, name);
                    },
                });
            }
            patchedProto = true;
        }
        catch (err) {
            log?.warn(`[SvgSprite] SVGUseElement prototype patch failed: ${String(err)}`);
        }
    }

    function processExistingUseEl(useEl: Element): void {
        if (disposed || !useEl || !useEl.isConnected) return;
        const directHref = useEl.getAttribute("href");
        if (directHref && directHref.charCodeAt(0) === 35) {
            return;
        }
        const pendingHref = useEl.getAttribute(PENDING_HREF_ATTR) || "";
        const href = directHref || useEl.getAttribute("xlink:href") || pendingHref;
        if (!isEligibleIconHref(href)) return;
        const fromPending = Boolean(pendingHref && pendingHref === href);
        latestRequestedHref.set(useEl, href);
        const entry = loadAndDefineSymbol(href);
        if (typeof entry === "string") {
            applyLocalHash(useEl, entry, fromPending);
        }
        else if (entry === null) {
            if (fromPending) {
                applyFallbackExternal(useEl, href);
            }
            else {
                clearPendingAttr(useEl);
            }
        }
        else if (entry instanceof Promise) {
            void entry.then((symId) => {
                if (disposed || latestRequestedHref.get(useEl) !== href) return;
                if (symId) {
                    applyLocalHash(useEl, symId, fromPending);
                }
                else if (fromPending) {
                    applyFallbackExternal(useEl, href);
                }
                else {
                    clearPendingAttr(useEl);
                }
            });
        }
    }

    function scanRoot(root: ParentNode): void {
        if (disposed || typeof root.querySelectorAll !== "function") return;
        const uses = root.querySelectorAll("use");
        for (let i = 0; i < uses.length; i++) {
            processExistingUseEl(uses[i]);
        }
    }

    const observer
        = typeof MutationObserver !== "undefined"
            ? new MutationObserver((mutations) => {
                    if (disposed) return;
                    const mLen = mutations.length;
                    const seenAdded = mLen > 4
                        ? new Set<Element>()
                        : null;
                    for (let i = 0; i < mLen; i++) {
                        const added = mutations[i].addedNodes;
                        const addedLen = added.length;
                        if (addedLen === 0) continue;
                        for (let j = 0; j < addedLen; j++) {
                            const n = added[j];
                            if (!(n instanceof Element)) continue;
                            const fc = n.firstElementChild;
                            if (!fc) {
                                if (n.localName === "use") {
                                    processExistingUseEl(n);
                                }
                                continue;
                            }
                            if (seenAdded !== null) {
                                if (seenAdded.has(n)) continue;
                                seenAdded.add(n);
                                const p = n.parentElement;
                                if (p && seenAdded.has(p)) continue;
                            }
                            const lname = n.localName;
                            if (lname === "svg") {
                                if (n.id === SPRITE_ID) continue;
                            }
                            else if (lname === "template" || lname === "style" || lname === "script") {
                                continue;
                            }
                            if (fc === n.lastElementChild && !fc.firstElementChild) {
                                if (fc.localName === "use") {
                                    processExistingUseEl(fc);
                                }
                                continue;
                            }
                            const nested
                                = typeof n.getElementsByTagName === "function"
                                    ? n.getElementsByTagName("use")
                                    : typeof n.querySelectorAll === "function"
                                        ? n.querySelectorAll("use")
                                        : null;
                            const len = nested ? nested.length : 0;
                            if (len === 1 && nested) {
                                processExistingUseEl(nested[0]);
                            }
                            else if (len > 1 && nested) {
                                const snap = Array.from(nested);
                                for (let k = 0; k < len; k++) {
                                    processExistingUseEl(snap[k]);
                                }
                            }
                        }
                    }
                })
            : null;

    const start = (): void => {
        if (disposed) return;
        const root = document.body || document.documentElement;
        if (!root) return;
        scanRoot(root);
        if (observer) {
            observer.observe(root, { childList: true, subtree: true });
        }
    };

    if (document.body) {
        start();
    }
    else if (typeof document.addEventListener === "function") {
        document.addEventListener("DOMContentLoaded", start, { once: true });
    }

    return [
        {
            remove() {
                disposed = true;
                if (typeof document.removeEventListener === "function") {
                    document.removeEventListener("DOMContentLoaded", start);
                }
                if (observer) observer.disconnect();
                symbolCache.clear();
                if (patchedProto && svgUseProto) {
                    try {
                        if (ownSetAttrDesc) Object.defineProperty(svgUseProto, "setAttribute", ownSetAttrDesc);
                        else delete (svgUseProto as Partial<SVGUseElement>).setAttribute;
                        if (ownSetAttrNSDesc) Object.defineProperty(svgUseProto, "setAttributeNS", ownSetAttrNSDesc);
                        else delete (svgUseProto as Partial<SVGUseElement>).setAttributeNS;
                        if (nativeRemoveAttr) {
                            if (ownRemoveAttrDesc) Object.defineProperty(svgUseProto, "removeAttribute", ownRemoveAttrDesc);
                            else delete (svgUseProto as Partial<SVGUseElement>).removeAttribute;
                        }
                        if (nativeRemoveAttrNS) {
                            if (ownRemoveAttrNSDesc) Object.defineProperty(svgUseProto, "removeAttributeNS", ownRemoveAttrNSDesc);
                            else delete (svgUseProto as Partial<SVGUseElement>).removeAttributeNS;
                        }
                    }
                    catch {}
                }
                if (spriteSvg && spriteSvg.parentNode) {
                    spriteSvg.parentNode.removeChild(spriteSvg);
                }
                spriteSvg = null;
                spriteDefs = null;
            },
        },
    ];
}
