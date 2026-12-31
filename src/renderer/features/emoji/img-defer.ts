import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

export const EAGER_EMOJI_IMG_COUNT = 55;
export const LAZY_SRC_ATTR = "data-clover-lazy-src";
export const LAZY_ROOT_MARGIN = "96px 0px";
export const LAZY_SCROLL_SELECTORS = ".qqstickers, .sticker-panel__pages";

export function buildFaceImgProps(prev: Record<string, unknown>, lazySrc: string | null): Record<string, unknown> {
    let keyCount = 0;
    for (const _ in prev) keyCount++;
    if (
        keyCount === 5
        && prev.key === 1
        && prev.class === "sticker__face"
        && prev.alt === ""
        && prev.ondragstart === "return false"
        && "src" in prev
    ) {
        return lazySrc === null
            ? {
                    loading: "lazy",
                    decoding: "async",
                    draggable: false,
                    key: 1,
                    class: "sticker__face",
                    src: prev.src,
                    alt: "",
                }
            : {
                    loading: "lazy",
                    decoding: "async",
                    draggable: false,
                    key: 1,
                    class: "sticker__face",
                    alt: "",
                    [LAZY_SRC_ATTR]: lazySrc,
                };
    }
    const nextProps: Record<string, unknown> = { loading: "lazy", decoding: "async", draggable: false };
    for (const k in prev) {
        if (
            k !== "loading"
            && k !== "decoding"
            && k !== "ondragstart"
            && k !== "draggable"
            && (lazySrc === null || k !== "src")
        ) {
            nextProps[k] = prev[k];
        }
    }
    if (lazySrc !== null) {
        nextProps[LAZY_SRC_ATTR] = lazySrc;
    }
    return nextProps;
}

export function findTileImgEl(tileEl: Element | null | undefined): HTMLImageElement | null {
    if (!tileEl) return null;
    const first = tileEl.firstElementChild || tileEl.children?.[0];
    if (
        first
        && (first.tagName === "IMG"
            || first.className === "sticker__face"
            || (typeof first.getAttribute === "function" && first.getAttribute(LAZY_SRC_ATTR)))
    ) {
        return first as HTMLImageElement;
    }
    if (typeof tileEl.querySelector === "function") {
        return tileEl.querySelector<HTMLImageElement>(`img[${LAZY_SRC_ATTR}]`);
    }
    return null;
}

export interface EmojiImgDeferrer {
    shouldMountEager: (faceProxy: object, imgSrc: unknown, useStatic: unknown, recent: unknown) => boolean;
    observeImg: (tileEl: Element, imgEl: HTMLImageElement, faceProxy?: object | null) => void;
    unobserveImg: (tileEl: Element, faceProxy?: object | null) => void;
    hydrateImgEl: (imgEl: HTMLImageElement | null, faceProxy?: object | null) => void;
    resetBatch: () => void;
    disconnectAll: () => void;
}

export function createEmojiImgDeferrer(): EmojiImgDeferrer {
    const hydratedFaces = new WeakSet<object>();
    const faceByImgEl = new WeakMap<Element, object>();
    let scrollObservers = new WeakMap<Element, IntersectionObserver>();
    const activeObservers = new Set<IntersectionObserver>();
    let fallbackNullObserver: IntersectionObserver | null = null;
    let faceMountBatchCount = 0;
    let faceMountBatchTimer: ReturnType<typeof setTimeout> | null = null;

    function resetBatch(): void {
        faceMountBatchCount = 0;
        if (faceMountBatchTimer !== null) {
            clearTimeout(faceMountBatchTimer);
            faceMountBatchTimer = null;
        }
    }

    function hydrateImgEl(imgEl: HTMLImageElement | null, face?: object | null): void {
        if (!imgEl) return;
        if (face) {
            hydratedFaces.add(face);
        }
        const lazySrc = typeof imgEl.getAttribute === "function"
            ? imgEl.getAttribute(LAZY_SRC_ATTR)
            : null;
        if (lazySrc) {
            if (typeof imgEl.removeAttribute === "function") {
                imgEl.removeAttribute(LAZY_SRC_ATTR);
            }
            imgEl.src = lazySrc;
        }
    }

    function disconnectAll(): void {
        for (const obs of activeObservers) {
            try {
                obs.disconnect();
            }
            catch {}
        }
        activeObservers.clear();
        scrollObservers = new WeakMap();
        fallbackNullObserver = null;
    }

    function getLazyObserver(scrollRoot: Element | null): IntersectionObserver | null {
        if (typeof IntersectionObserver !== "function") {
            return null;
        }
        if (scrollRoot) {
            let obs = scrollObservers.get(scrollRoot);
            if (obs) return obs;
            obs = new IntersectionObserver(
                (entries, observer) => {
                    for (let i = 0; i < entries.length; i++) {
                        const entry = entries[i];
                        if (!entry || !entry.isIntersecting) continue;
                        const imgEl = entry.target as HTMLImageElement;
                        const face = faceByImgEl.get(imgEl);
                        hydrateImgEl(imgEl, face);
                        try {
                            observer.unobserve(imgEl);
                        }
                        catch {}
                    }
                },
                { root: scrollRoot, rootMargin: LAZY_ROOT_MARGIN },
            );
            scrollObservers.set(scrollRoot, obs);
            activeObservers.add(obs);
            return obs;
        }
        if (!fallbackNullObserver) {
            fallbackNullObserver = new IntersectionObserver(
                (entries, observer) => {
                    for (let i = 0; i < entries.length; i++) {
                        const entry = entries[i];
                        if (!entry || !entry.isIntersecting) continue;
                        const imgEl = entry.target as HTMLImageElement;
                        const face = faceByImgEl.get(imgEl);
                        hydrateImgEl(imgEl, face);
                        try {
                            observer.unobserve(imgEl);
                        }
                        catch {}
                    }
                },
                { root: null, rootMargin: LAZY_ROOT_MARGIN },
            );
            activeObservers.add(fallbackNullObserver);
        }
        return fallbackNullObserver;
    }

    function shouldMountEager(
        faceProxy: object,
        imgSrc: unknown,
        useStatic: unknown,
        recent: unknown,
    ): boolean {
        const canObserve = typeof IntersectionObserver === "function";
        const eager
            = !canObserve
                || !imgSrc
                || hydratedFaces.has(faceProxy)
                || useStatic === false
                || Boolean(recent)
                || faceMountBatchCount < EAGER_EMOJI_IMG_COUNT;

        if (eager && !hydratedFaces.has(faceProxy)) {
            hydratedFaces.add(faceProxy);
            if (faceMountBatchCount === 0 && faceMountBatchTimer === null) {
                faceMountBatchTimer = setTimeout(resetBatch, 200);
            }
            faceMountBatchCount++;
        }
        return eager;
    }

    function observeImg(tileEl: Element, imgEl: HTMLImageElement, faceProxy?: object | null): void {
        if (faceProxy) {
            faceByImgEl.set(imgEl, faceProxy);
        }
        const scrollRoot
            = typeof tileEl.closest === "function"
                ? tileEl.closest(LAZY_SCROLL_SELECTORS)
                : null;
        const obs = getLazyObserver(scrollRoot);
        if (obs) {
            obs.observe(imgEl);
        }
        else {
            hydrateImgEl(imgEl, faceProxy);
        }
    }

    function unobserveImg(tileEl: Element, faceProxy?: object | null): void {
        const imgEl = findTileImgEl(tileEl);
        if (imgEl && faceByImgEl.has(imgEl)) {
            const scrollRoot
                = typeof tileEl.closest === "function"
                    ? tileEl.closest(LAZY_SCROLL_SELECTORS)
                    : null;
            const obs = scrollRoot
                ? scrollObservers.get(scrollRoot)
                : fallbackNullObserver;
            if (obs) {
                try {
                    obs.unobserve(imgEl);
                }
                catch {}
            }
            faceByImgEl.delete(imgEl);
        }
        if (faceProxy) {
            hydratedFaces.delete(faceProxy);
        }
    }

    return {
        shouldMountEager,
        observeImg,
        unobserveImg,
        hydrateImgEl,
        resetBatch,
        disconnectAll,
    };
}

export function installImageLazyDefault(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    return [
        batcher.inline(
            {
                label: "image.lazyRender",
                script: SCRIPT_GLOB.APP,
                arity: 6,
                hasStrings: [
                    "image-loading",
                    "image-error",
                    "image-uploading",
                    "bf-img",
                ],
                policy: "all",
            },
            (orig, e, a1, a2, a3, a4, a5) => {
                const vnode = orig(e, a1, a2, a3, a4, a5);
                if (e && e.isSuccess && vnode && Array.isArray(vnode.children)) {
                    const frag = vnode.children[0];
                    const img = frag && Array.isArray(frag.children)
                        ? frag.children[0]
                        : null;
                    if (img && img.type === "img" && img.props) {
                        const prev = img.props as Record<string, unknown>;
                        const targetLoading = !e.loading || e.loading === "eager"
                            ? "lazy"
                            : e.loading;
                        if (prev.loading !== targetLoading || prev.decoding !== "async") {
                            const nextProps: Record<string, unknown> = { loading: targetLoading, decoding: "async" };
                            for (const k in prev) {
                                if (k !== "loading" && k !== "decoding") {
                                    nextProps[k] = prev[k];
                                }
                            }
                            img.props = nextProps;
                            stats.imageCompLazyImgs++;
                        }
                    }
                }
                return vnode;
            },
            { watchFutureScripts: true },
        ),
    ];
}
