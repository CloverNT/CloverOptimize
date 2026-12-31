import type {
    CloverJsHook,
    JsHookBatchInlineSpec,
    JsHookOptions,
    JsHookPatchOp,
    JsHookTarget,
    JsHookTargetQuery,
} from "@clovernt/sdk";
import type { HookHandleLike, WarnLogger } from "./types";

interface PendingSlot {
    target: JsHookTargetQuery;
    detour: (this: any, orig: (...args: any[]) => any, ...args: any[]) => any;
    options?: JsHookOptions;
    real: HookHandleLike | null;
    wantDisabled: boolean;
}

export interface BatchedHookHandle extends HookHandleLike {
    readonly isBatchedSlot: true;
    detachWithoutNativeRemove: () => void;
}

export interface JsHookBatcher {
    readonly raw: CloverJsHook;
    inline: (
        target: JsHookTargetQuery,
        detour: (this: any, orig: (...args: any[]) => any, ...args: any[]) => any,
        options?: JsHookOptions,
    ) => BatchedHookHandle;
    inlineAll: (specs: readonly JsHookBatchInlineSpec[], options?: JsHookOptions) => BatchedHookHandle[];
    patch: (target: JsHookTarget, ops: readonly JsHookPatchOp[], options?: JsHookOptions) => HookHandleLike | null;
    commit: () => number;
    disposeAll: (handles: HookHandleLike[], useClearContext?: boolean) => void;
}

export function createJsHookBatcher(
    jsHook: CloverJsHook,
    log: WarnLogger,
    scopeTag: string,
): JsHookBatcher {
    const pending: PendingSlot[] = [];

    const inline: JsHookBatcher["inline"] = (target, detour, options) => {
        const slot: PendingSlot = {
            target,
            detour,
            options,
            real: null,
            wantDisabled: false,
        };
        pending.push(slot);
        return {
            isBatchedSlot: true,
            enable() {
                slot.wantDisabled = false;
                if (slot.real?.enable) return slot.real.enable();
                return true;
            },
            disable() {
                slot.wantDisabled = true;
                if (slot.real?.disable) return slot.real.disable();
                return true;
            },
            isEnabled() {
                if (slot.real?.isEnabled) return slot.real.isEnabled();
                return !slot.wantDisabled;
            },
            remove() {
                if (slot.real) {
                    slot.real.remove();
                    slot.real = null;
                }
            },
            detachWithoutNativeRemove() {
                slot.real = null;
            },
        };
    };

    const inlineAll: JsHookBatcher["inlineAll"] = (specs, defaultOptions) => {
        const out: BatchedHookHandle[] = [];
        for (const s of specs) {
            out.push(inline(s.target, s.detour, s.options ?? defaultOptions));
        }
        return out;
    };

    const patch: JsHookBatcher["patch"] = (target, ops, options) => {
        try {
            return jsHook.patch(target, ops, options);
        }
        catch (err) {
            const msg = String(err);
            const alreadyPatched
                = msg.includes("no call site matched DetourCallSite")
                    && (jsHook.status().activePatches || 0) > 0;
            if (!alreadyPatched) {
                log.warn(`[${scopeTag}] patch failed: ${msg}`);
            }
            return null;
        }
    };

    const commit = (): number => {
        if (pending.length === 0) return 0;
        let committed = 0;
        try {
            const installed = jsHook.inlineBatch(
                pending.map(s => ({
                    target: s.target,
                    detour: s.detour,
                    options: s.options,
                })),
            );
            for (let i = 0; i < installed.length && i < pending.length; i++) {
                const handle = installed[i] ?? null;
                pending[i].real = handle;
                if (handle) {
                    committed++;
                    if (pending[i].wantDisabled && handle.disable) {
                        try {
                            handle.disable();
                        }
                        catch {}
                    }
                }
            }
        }
        catch (err) {
            log.warn(`[${scopeTag}] inlineBatch fallback: ${String(err)}`);
            for (const s of pending) {
                try {
                    const handle = jsHook.inline(s.target, s.detour, s.options);
                    s.real = handle;
                    committed++;
                    if (s.wantDisabled && handle.disable) {
                        try {
                            handle.disable();
                        }
                        catch {}
                    }
                }
                catch (innerErr) {
                    log.warn(`[${scopeTag}] inline failed (${s.target.label ?? "?"}): ${String(innerErr)}`);
                }
            }
        }
        return committed;
    };

    const disposeAll = (handles: HookHandleLike[], useClearContext = false): void => {
        for (const h of handles) {
            try {
                if (useClearContext && "isBatchedSlot" in h && typeof (h as BatchedHookHandle).detachWithoutNativeRemove === "function") {
                    (h as BatchedHookHandle).detachWithoutNativeRemove();
                }
                else {
                    h.remove();
                }
            }
            catch {}
        }
        handles.length = 0;
    };

    return {
        raw: jsHook,
        inline,
        inlineAll,
        patch,
        commit,
        disposeAll,
    };
}
