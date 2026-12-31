import type { HookHandleLike, RendererJsStats } from "../../../shared";

const STYLE_ELEMENT_ID = "clover-optimize-layout";

const LAYOUT_CONTAINMENT_CSS = `
.sticker-panel__pages,
.recent-contact-item,
.ml-item,
.chat-msg-area,
.chat-input-area,
.chat-func-bar,
.recent-contact,
.sidebar,
.qqstickers,
.native-viewport-list {
  contain: style;
}
.v-scrollbar-track {
  contain: strict;
}
.v-list-area > .q-scroll-view {
  overflow-anchor: none;
}
.v-scrollbar-thumb[data-co-gpu-thumb="1"] {
  bottom: 0px !important;
}
`.trim();

export function sanitizeToxicStyleSheet(
    sheet: CSSStyleSheet | null | undefined,
    stats?: RendererJsStats | null,
): number {
    if (!sheet) return 0;
    let rules: CSSRuleList;
    try {
        rules = sheet.cssRules;
    }
    catch {
        return -1;
    }
    if (!rules || !rules.length) return 0;
    let changed = 0;
    for (let j = rules.length - 1; j >= 0; j--) {
        const rule = rules[j];
        const txt = rule?.cssText;
        if (!txt) continue;
        if (txt.startsWith(":not(body):has(> .driver-active-element)")) {
            try {
                sheet.deleteRule(j);
                sheet.insertRule(`.driver-active ${txt}`, j);
                changed++;
            }
            catch {}
        }
        else if (
            txt.includes("exeditor-placeholder-content")
            && txt.includes("style*=")
            && !txt.includes(".ProseMirror")
        ) {
            const scoped = txt.replace(/\[style\*=/g, ".ProseMirror [style*=");
            if (scoped !== txt) {
                try {
                    sheet.deleteRule(j);
                    sheet.insertRule(scoped, j);
                    changed++;
                }
                catch {}
            }
        }
    }
    if (changed > 0 && stats) {
        stats.toxicCssRulesScoped += changed;
    }
    return changed;
}

export function installCssContainment(stats: RendererJsStats): HookHandleLike[] {
    if (typeof document === "undefined") {
        return [];
    }

    let styleEl: HTMLStyleElement | null = null;
    let headSheetObserver: MutationObserver | null = null;
    const sanitizedSheets = new WeakSet<CSSStyleSheet>();

    const trySanitizeSheet = (sheet: CSSStyleSheet | null | undefined): void => {
        if (!sheet || sanitizedSheets.has(sheet)) return;
        let len = 0;
        try {
            len = sheet.cssRules ? sheet.cssRules.length : 0;
        }
        catch {
            return;
        }
        if (len === 0) return;
        const res = sanitizeToxicStyleSheet(sheet, stats);
        if (res >= 0) {
            sanitizedSheets.add(sheet);
        }
    };

    const scanAllStyleSheets = (): void => {
        const sheets = document.styleSheets;
        if (!sheets) return;
        for (let i = 0; i < sheets.length; i++) {
            trySanitizeSheet(sheets[i]);
        }
    };

    const watchHeadForNewSheets = (): void => {
        if (headSheetObserver || !document.head || typeof MutationObserver !== "function") return;
        headSheetObserver = new MutationObserver((mutations) => {
            for (let i = 0; i < mutations.length; i++) {
                const added = mutations[i].addedNodes;
                for (let j = 0; j < added.length; j++) {
                    const node = added[j];
                    if (!(node instanceof HTMLElement)) continue;
                    if (node.tagName === "STYLE") {
                        const styleNode = node as HTMLStyleElement;
                        if (styleNode.sheet) trySanitizeSheet(styleNode.sheet);
                        void Promise.resolve().then(() => {
                            if (styleNode.sheet) trySanitizeSheet(styleNode.sheet);
                        });
                    }
                    else if (node.tagName === "LINK" && (node as HTMLLinkElement).rel === "stylesheet") {
                        const linkNode = node as HTMLLinkElement;
                        if (linkNode.sheet) {
                            trySanitizeSheet(linkNode.sheet);
                        }
                        else if (typeof linkNode.addEventListener === "function") {
                            linkNode.addEventListener(
                                "load",
                                () => {
                                    if (linkNode.sheet) trySanitizeSheet(linkNode.sheet);
                                },
                                { once: true },
                            );
                        }
                    }
                }
            }
        });
        headSheetObserver.observe(document.head, { childList: true });
    };

    const injectStyle = (): void => {
        scanAllStyleSheets();
        watchHeadForNewSheets();
        if (styleEl && styleEl.isConnected) return;
        const existing = document.getElementById(STYLE_ELEMENT_ID);
        if (existing instanceof HTMLStyleElement) {
            styleEl = existing;
            styleEl.textContent = LAYOUT_CONTAINMENT_CSS;
            return;
        }
        const parent = document.head || document.documentElement;
        if (!parent) return;
        styleEl = document.createElement("style");
        styleEl.id = STYLE_ELEMENT_ID;
        styleEl.textContent = LAYOUT_CONTAINMENT_CSS;
        parent.appendChild(styleEl);
    };

    if (document.head || document.documentElement) {
        injectStyle();
    }
    else {
        document.addEventListener("DOMContentLoaded", injectStyle, { once: true });
    }

    return [
        {
            remove() {
                document.removeEventListener("DOMContentLoaded", injectStyle);
                if (headSheetObserver) {
                    headSheetObserver.disconnect();
                    headSheetObserver = null;
                }
                if (styleEl && styleEl.parentNode) {
                    styleEl.parentNode.removeChild(styleEl);
                }
                styleEl = null;
            },
        },
    ];
}
