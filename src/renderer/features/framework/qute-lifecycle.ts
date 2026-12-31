import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";
import {
    buildQuteClassString,
    buildQuteStyleString,
    createQuteNativeElFast,
    mountQuteRootFast,
    setQuteAttrFast,
} from "./qute-dom";
import { createQuteRuntimeCache } from "./qute-method-cache";

const hasOwn = Object.prototype.hasOwnProperty;

export { buildQuteClassString, buildQuteStyleString } from "./qute-dom";

export function installQuteEngineOptimize(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const cache = createQuteRuntimeCache(stats);
    let quteHelperClass: any = null;
    const captureQuteHelper = (helper: any): void => {
        if (!quteHelperClass && helper && typeof helper.unassignRef === "function") {
            quteHelperClass = helper;
        }
    };
    let destroyDepth = 0;

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "qute.bindMethods",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                callsMethods: [
                    "Set",
                    "getPrototypeOf",
                    "getOwnPropertyNames",
                    "forEach",
                ],
                policy: "all",
            },
            detour(orig, instance) {
                if (!instance || typeof instance !== "object") {
                    return orig(instance);
                }
                const proto = Object.getPrototypeOf(instance);
                if (!proto || proto === Object.prototype) {
                    return;
                }
                if (!cache.hasTransformedProto(proto)) {
                    cache.ensureLazyProto(proto);
                }
                const lazyDescs = cache.collectLazyInjectDescs(proto);
                if (lazyDescs) {
                    Object.defineProperties(instance, lazyDescs);
                }
                stats.quteBindCached++;
            },
        },
        {
            target: {
                label: "qute.initProps",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                readsProps: ["constructor", "length"],
                callsMethods: ["forEach"],
                hasChildren: [
                    {
                        arity: 1,
                        readsProps: [
                            "props",
                            "propName",
                            "defaultValue",
                            "propertyKey",
                        ],
                        callsMethods: ["getOwnPropertyDescriptor"],
                    },
                ],
                policy: "all",
            },
            detour(orig, instance) {
                if (!instance || !instance.constructor) {
                    return orig(instance);
                }
                const defs = cache.getCtorPropDefs(instance.constructor);
                if (defs === undefined) {
                    return orig(instance);
                }
                stats.quteInitPropsFast++;
                if (!defs || defs.length === 0) {
                    return;
                }
                const props = instance.props;
                for (let i = 0; i < defs.length; i++) {
                    const d = defs[i];
                    const val = props && d.propName in props
                        ? props[d.propName]
                        : d.defaultValue;
                    try {
                        instance[d.propertyKey] = val;
                    }
                    catch {
                        Object.defineProperty(instance, d.propertyKey, {
                            value: val,
                            writable: true,
                            enumerable: true,
                            configurable: true,
                        });
                    }
                }
            },
        },
        {
            target: {
                label: "qute.cleanup",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                readsProps: [
                    "children",
                    "expressions",
                    "context",
                    "host",
                    "refs",
                    "events",
                ],
                callsMethods: ["forEach", "clear"],
                policy: "all",
            },
            detour(orig, opts) {
                captureQuteHelper(this);
                if (!opts || !opts.host) {
                    return orig(opts);
                }
                stats.quteCleanupFast++;
                const children = opts.children;
                const expressions = opts.expressions;
                const ctx = opts.context;
                const host = opts.host;
                const scope = ctx || host;

                if (expressions && expressions.size > 0) {
                    for (const exp of expressions) {
                        exp.destroy();
                        host.expressions.delete(exp);
                    }
                    expressions.clear();
                }
                if (children && children.size > 0) {
                    for (const ch of children) {
                        ch.destroy();
                        host.children.delete(ch);
                    }
                    children.clear();
                }
                if (scope.refs && scope.refs.size > 0) {
                    for (const key of scope.refs.keys()) {
                        this.unassignRef(key, host, ctx);
                    }
                    scope.refs.clear();
                }
                if (scope.events && scope.events.size > 0) {
                    const boundEvents = host.boundEvents;
                    const disposers = host.disposers;
                    const eventBindings = host.eventBindings;
                    for (const evId of scope.events) {
                        const list = boundEvents.get(evId);
                        if (list) {
                            for (let i = 0; i < list.length; i++) {
                                const fn = list[i];
                                fn();
                                if (disposers) disposers.delete(fn);
                            }
                            boundEvents.delete(evId);
                            host.events.delete(evId);
                            if (eventBindings) delete eventBindings[evId];
                        }
                    }
                    scope.events.clear();
                }
            },
        },
        {
            target: {
                label: "qute.applyEvents",
                script: SCRIPT_GLOB.APP,
                arity: 2,
                readsProps: ["eventBindings", "boundEvents"],
                callsMethods: ["entries", "flatMap", "filter", "set"],
                policy: "all",
            },
            detour(_orig, el, bindingId) {
                const bindings = this?.eventBindings?.[bindingId];
                if (!bindings || !el) {
                    return;
                }
                stats.quteApplyEventsFast++;
                const disposers = this.disposers;
                const unbindList: Array<() => void> = [];
                for (const rawKey in bindings) {
                    if (!hasOwn.call(bindings, rawKey)) continue;
                    const handler = bindings[rawKey];
                    if (!handler) continue;
                    const parsed = cache.parseEventKeyFast(rawKey);
                    const evName = parsed.eventName;
                    const opts = parsed.options;
                    if (Array.isArray(handler)) {
                        for (let i = 0; i < handler.length; i++) {
                            const fn = handler[i];
                            if (!fn) continue;
                            const wrapped = cache.wrapEventHandler(fn, parsed, this);
                            el.addEventListener(evName, wrapped, opts);
                            const off = (): void => {
                                el.removeEventListener(evName, wrapped, opts);
                            };
                            disposers.add(off);
                            unbindList.push(off);
                        }
                    }
                    else {
                        const wrapped = cache.wrapEventHandler(handler, parsed, this);
                        el.addEventListener(evName, wrapped, opts);
                        const off = (): void => {
                            el.removeEventListener(evName, wrapped, opts);
                        };
                        disposers.add(off);
                        unbindList.push(off);
                    }
                }
                this.boundEvents.set(bindingId, unbindList);
            },
        },
        {
            target: {
                label: "qute.fDestroy",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                callsMethods: ["beforeUnmount", "cleanup", "unmounted"],
                policy: "all",
            },
            detour(orig) {
                if (!this || !this.children || !this.expressions) {
                    return orig();
                }
                if (this.refs && this.refs.size > 0 && !quteHelperClass) {
                    return orig();
                }
                stats.quteDestroyFast++;
                this.beforeUnmount();
                const disposers = this.disposers;
                if (disposers && disposers.size > 0) {
                    for (const fn of disposers) {
                        fn();
                    }
                    disposers.clear();
                }
                if (this.boundEvents && this.boundEvents.size > 0) {
                    this.boundEvents.clear();
                }
                if (this.events && this.events.size > 0) {
                    this.events.clear();
                }
                const els = this.$el;
                const isOuter = destroyDepth === 0;
                if (isOuter && els && els.length > 0) {
                    for (let i = 0; i < els.length; i++) {
                        const node = els[i];
                        if (node?.parentNode) {
                            node.remove();
                        }
                    }
                }
                destroyDepth++;
                try {
                    const expressions = this.expressions;
                    if (expressions.size > 0) {
                        for (const exp of expressions) {
                            exp.destroy();
                        }
                        expressions.clear();
                    }
                    const children = this.children;
                    if (children.size > 0) {
                        for (const ch of children) {
                            ch.destroy();
                        }
                        children.clear();
                    }
                    if (this.refs && this.refs.size > 0 && quteHelperClass) {
                        for (const key of this.refs.keys()) {
                            quteHelperClass.unassignRef(key, this, undefined);
                        }
                        this.refs.clear();
                    }
                    if (!isOuter && els && els.length > 0) {
                        for (let i = 0; i < els.length; i++) {
                            const node = els[i];
                            if (node?.isConnected) {
                                node.remove();
                            }
                        }
                    }
                }
                finally {
                    destroyDepth--;
                }
                this.eventBindings = {};
                this.$slots = {};
                this.unmounted();
            },
        },
        {
            target: {
                label: "qute.fMount",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: ["template", "empty-"],
                writesProps: ["isMounted"],
                callsMethods: ["clear", "mounted"],
                policy: "all",
            },
            detour(orig, target, replace = false) {
                if (typeof document === "undefined" || !target) {
                    return orig(target, replace);
                }
                this.children.clear();
                const frag = document.createDocumentFragment();
                const nodes = mountQuteRootFast(this.render(), frag, undefined);
                if (nodes.length === 0) {
                    const comment = document.createComment(`empty-${this.id}`);
                    frag.append(comment);
                    nodes.push(comment);
                }
                this.$el = nodes;
                if (replace) {
                    target.replaceWith(frag);
                }
                else {
                    target.append(frag);
                }
                if (!replace) {
                    this.mounted();
                }
                this.isMounted = true;
                stats.quteFragMounts++;
                return nodes;
            },
        },
        {
            target: {
                label: "qute.iMount",
                script: SCRIPT_GLOB.APP,
                arity: 2,
                hasStrings: ["template", "empty-"],
                callsMethods: ["renderFn", "replaceWith"],
                policy: "all",
            },
            detour(orig, target, replace) {
                if (typeof document === "undefined" || !target) {
                    return orig(target, replace);
                }
                const frag = document.createDocumentFragment();
                const nodes = mountQuteRootFast(this.renderFn(), frag, this);
                if (nodes.length === 0) {
                    const comment = document.createComment(`empty-${this.id}`);
                    frag.append(comment);
                    nodes.push(comment);
                }
                this.$el = nodes;
                if (replace) {
                    target.replaceWith(frag);
                }
                else {
                    target.append(frag);
                }
                stats.quteFragMounts++;
                return nodes;
            },
        },
        {
            target: {
                label: "qute.renderNativeElement",
                script: SCRIPT_GLOB.APP,
                arity: 5,
                hasStrings: ["ref", "on", "xssWarningInnerHTML"],
                callsMethods: ["entries", "append"],
                policy: "all",
            },
            detour(orig, parent, tag, props, children, exprCtx) {
                if (typeof document === "undefined" || (props && typeof props.ref === "string")) {
                    return orig(parent, tag, props, children, exprCtx);
                }
                const doc = parent?.ownerDocument || document;
                const el = createQuteNativeElFast(doc, tag, parent);
                let hasInnerHtml = false;
                let rawHtml: unknown;
                if (props) {
                    for (const k in props) {
                        if (!hasOwn.call(props, k)) continue;
                        const v = props[k];
                        if (k === "on" && v) {
                            const evId = this.on(v);
                            this.applyEvents(el, evId);
                            this.events.add(evId);
                            if (exprCtx) exprCtx.events.add(evId);
                        }
                        else if (k === "xssWarningInnerHTML") {
                            hasInnerHtml = true;
                            rawHtml
                                = typeof v === "string"
                                    ? v
                                    : v && typeof v === "object" && "__html" in v
                                        ? v.__html
                                        : v == null
                                            ? null
                                            : String(v);
                        }
                        else {
                            setQuteAttrFast(el, k, v);
                        }
                    }
                }
                if (hasInnerHtml) {
                    el.innerHTML = rawHtml == null
                        ? ""
                        : String(rawHtml);
                }
                else if (children) {
                    for (let i = 0; i < children.length; i++) {
                        mountQuteRootFast(children[i], el, exprCtx);
                    }
                }
                parent.append(el);
                stats.quteNativeElFast++;
                return [el];
            },
        },
        {
            target: {
                label: "qute.styleO",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                hasStrings: [";", ":"],
                callsMethods: ["assign", "entries", "split"],
                policy: "all",
            },
            detour(_orig, ...args) {
                stats.quteStyleFast++;
                return buildQuteStyleString(...args);
            },
        },
        {
            target: {
                label: "qute.classHelper",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                hasStrings: [" "],
                callsMethods: ["entries", "filter", "join"],
                policy: "all",
            },
            detour(_orig, ...args) {
                stats.quteStyleFast++;
                return buildQuteClassString(...args);
            },
        },
        {
            target: {
                label: "qute.setAttrM",
                script: SCRIPT_GLOB.APP,
                arity: 3,
                hasStrings: [
                    "ref",
                    "on",
                    "children",
                    "className",
                    "style",
                ],
                callsMethods: ["setAttribute", "toggleAttribute"],
                policy: "all",
            },
            detour(_orig, el, key, val) {
                setQuteAttrFast(el, key, val);
            },
        },
    ];

    const handles: HookHandleLike[] = batcher.inlineAll(specs, { watchFutureScripts: true });
    handles.push({
        remove() {
            cache.restoreAll();
        },
    });
    return handles;
}
