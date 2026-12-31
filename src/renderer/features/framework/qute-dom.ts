const QUTE_SVG_NS = "http://www.w3.org/2000/svg";
const QUTE_MATH_NS = "http://www.w3.org/1998/Math/MathML";
const QUTE_VENDOR_PREFIXES = ["webkit", "moz", "ms", "o"] as const;
const QUTE_UNITLESS_PROPS = new Set<string>([
    "animationIterationCount",
    "borderImageOutset",
    "borderImageSlice",
    "borderImageWidth",
    "boxFlex",
    "boxFlexGroup",
    "boxOrdinalGroup",
    "columnCount",
    "fillOpacity",
    "flex",
    "flexGrow",
    "flexPositive",
    "flexShrink",
    "flexNegative",
    "flexOrder",
    "fontWeight",
    "gridColumn",
    "gridRow",
    "lineClamp",
    "lineHeight",
    "opacity",
    "order",
    "orphans",
    "stopOpacity",
    "strokeDashoffset",
    "strokeOpacity",
    "strokeWidth",
    "tabSize",
    "widows",
    "zIndex",
    "zoom",
]);

const hasOwn = Object.prototype.hasOwnProperty;

interface KebabInfo {
    kebab: string;
    prefixed: string[] | null;
}

const kebabCache = new Map<string, KebabInfo>();

function toKebabCssProp(prop: string): KebabInfo {
    let cached = kebabCache.get(prop);
    if (cached !== undefined) {
        return cached;
    }
    const kebab = prop
        .replace(/([a-z0-9])([A-Z])|([A-Z])/g, (_m, a: string | undefined, b: string | undefined, c: string | undefined) => (
            a
                ? `${a}-${b}`
                : `-${c}`
        ))
        .toLowerCase();
    const needsPrefix
        = kebab.startsWith("transform")
            || kebab.startsWith("transition")
            || kebab.startsWith("animation");
    cached = needsPrefix
        ? {
                kebab,
                prefixed: QUTE_VENDOR_PREFIXES.map(p => `-${p}-${kebab}`),
            }
        : { kebab, prefixed: null };
    if (kebabCache.size < 512) {
        kebabCache.set(prop, cached);
    }
    return cached;
}

function writeStyleProp(outObj: Record<string, string>, rawProp: string, rawVal: unknown): void {
    if (rawVal == null) return;
    const valStr
        = typeof rawVal === "number" && !QUTE_UNITLESS_PROPS.has(rawProp)
            ? `${rawVal}px`
            : String(rawVal);
    const info = toKebabCssProp(rawProp);
    outObj[info.kebab] = valStr;
    if (info.prefixed) {
        for (let i = 0; i < info.prefixed.length; i++) {
            outObj[info.prefixed[i]] = valStr;
        }
    }
}

function collectStyleArg(outObj: Record<string, string>, value: unknown): void {
    if (!value || typeof value === "boolean") return;
    const t = typeof value;
    if (t === "string") {
        const str = value as string;
        let start = 0;
        const len = str.length;
        while (start < len) {
            let end = str.indexOf(";", start);
            if (end === -1) end = len;
            const colon = str.indexOf(":", start);
            if (colon !== -1 && colon < end) {
                const k = str.slice(start, colon).trim();
                const v = str.slice(colon + 1, end).trim();
                if (k && v) {
                    writeStyleProp(outObj, k, v);
                }
            }
            start = end + 1;
        }
    }
    else if (t === "object") {
        if (Array.isArray(value)) {
            for (let i = 0; i < value.length; i++) {
                collectStyleArg(outObj, value[i]);
            }
        }
        else {
            const obj = value as Record<string, unknown>;
            for (const k in obj) {
                if (!hasOwn.call(obj, k)) continue;
                const v = obj[k];
                if (v != null) {
                    writeStyleProp(outObj, k, v);
                }
            }
        }
    }
}

export function buildQuteStyleString(...args: unknown[]): string {
    const obj = Object.create(null) as Record<string, string>;
    for (let i = 0; i < args.length; i++) {
        collectStyleArg(obj, args[i]);
    }
    let res = "";
    for (const k in obj) {
        const rawV = obj[k];
        const safeV = !rawV.includes("\"")
            ? rawV
            : rawV.replace(/"/g, "'");
        res = res
            ? `${res}; ${k}: ${safeV}`
            : `${k}: ${safeV}`;
    }
    return res;
}

function collectClassArg(parts: string[], value: unknown): void {
    if (!value || typeof value === "boolean") return;
    const t = typeof value;
    if (t === "string") {
        parts.push(value as string);
    }
    else if (Array.isArray(value)) {
        for (let i = 0; i < value.length; i++) {
            collectClassArg(parts, value[i]);
        }
    }
    else if (t === "object") {
        const obj = value as Record<string, unknown>;
        for (const k in obj) {
            if (hasOwn.call(obj, k) && obj[k]) {
                parts.push(k);
            }
        }
    }
}

export function buildQuteClassString(...args: unknown[]): string {
    let single = "";
    let parts: string[] | null = null;
    for (let i = 0; i < args.length; i++) {
        const v = args[i];
        if (!v || typeof v === "boolean") continue;
        if (typeof v === "string") {
            if (!parts) {
                if (!single) {
                    single = v;
                }
                else {
                    parts = [single, v];
                }
            }
            else {
                parts.push(v);
            }
        }
        else {
            if (!parts) {
                parts = single
                    ? [single]
                    : [];
            }
            collectClassArg(parts, v);
        }
    }
    return parts
        ? parts.join(" ")
        : single;
}

function isOnProp(key: string): boolean {
    if (typeof key !== "string" || key.length < 2) return false;
    const c0 = key.charCodeAt(0);
    const c1 = key.charCodeAt(1);
    return (c0 === 111 || c0 === 79) && (c1 === 110 || c1 === 78);
}

export function setQuteAttrFast(el: Element, key: string, val: unknown): void {
    if (key === "ref" || key === "on" || key === "children") return;
    if (isOnProp(key)) return;
    if (key === "class" || key === "className") {
        const cls = typeof val === "string"
            ? val
            : buildQuteClassString(val);
        if (cls) {
            if (typeof SVGElement !== "undefined" && el instanceof SVGElement) {
                el.setAttribute("class", cls);
            }
            else {
                (el as HTMLElement).className = cls;
            }
        }
    }
    else if (key === "style") {
        const st = typeof val === "string"
            ? val
            : buildQuteStyleString(val);
        if (st) {
            el.setAttribute("style", st);
        }
    }
    else if (typeof val === "boolean") {
        if (val) {
            el.toggleAttribute(key, true);
        }
        else {
            el.removeAttribute(key);
        }
    }
    else if (val !== null) {
        el.setAttribute(key, String(val));
    }
}

function mountQuteNodeFast(node: any, parent: ParentNode, exprCtx: unknown, out: Node[]): void {
    if (node == null) return;
    if (Array.isArray(node)) {
        for (let i = 0; i < node.length; i++) {
            mountQuteNodeFast(node[i], parent, exprCtx, out);
        }
        return;
    }
    if (typeof node === "object" && node.type === "jsx-descriptor") {
        const mounted = node.mount(parent, exprCtx) as Node[] | undefined;
        if (mounted) {
            for (let i = 0; i < mounted.length; i++) {
                out.push(mounted[i]);
            }
        }
        return;
    }
    const textNode = document.createTextNode(String(node));
    parent.append(textNode);
    out.push(textNode);
}

export function mountQuteRootFast(node: any, parent: ParentNode, exprCtx: unknown): Node[] {
    if (node == null) return [];
    if (typeof node === "object" && !Array.isArray(node) && node.type === "jsx-descriptor") {
        return node.mount(parent, exprCtx) as Node[];
    }
    if (!Array.isArray(node)) {
        const textNode = document.createTextNode(String(node));
        parent.append(textNode);
        return [textNode];
    }
    const out: Node[] = [];
    for (let i = 0; i < node.length; i++) {
        mountQuteNodeFast(node[i], parent, exprCtx, out);
    }
    return out;
}

export function createQuteNativeElFast(doc: Document, tag: string, parent: Element | null | undefined): Element {
    const parentNs = parent?.namespaceURI;
    const isSvgOrMathTag
        = tag === "svg" || tag === "math" || tag === "SVG" || tag === "MATH";
    if (!isSvgOrMathTag && parentNs !== QUTE_SVG_NS && parentNs !== QUTE_MATH_NS) {
        return doc.createElement(tag);
    }
    const lowerTag = String(tag).toLowerCase();
    if (lowerTag === "svg") return doc.createElementNS(QUTE_SVG_NS, tag);
    if (lowerTag === "math") return doc.createElementNS(QUTE_MATH_NS, tag);
    const parentTag = parent?.tagName
        ? parent.tagName.toLowerCase()
        : "";
    if (parentTag === "foreignobject") return doc.createElement(tag);
    if (parentNs === QUTE_SVG_NS) return doc.createElementNS(QUTE_SVG_NS, tag);
    if (parentNs === QUTE_MATH_NS) return doc.createElementNS(QUTE_MATH_NS, tag);
    return doc.createElement(tag);
}
