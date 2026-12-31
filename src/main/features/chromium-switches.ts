import type { CloverContext } from "@clovernt/sdk";

const REQUIRED_JS_FLAGS = [
    "--expose-gc",
    "--max-semi-space-size=8",
    "--flush-baseline-code",
    "--flush-bytecode",
] as const;

const REQUIRED_ENABLE_FEATURES = [
    "MemoryPurgeInBackground",
    "MemoryPurgeOnFreeze",
    "AggressiveParkableString",
    "PartitionAllocUseDenserDistribution",
    "PartitionAllocSortActiveSlotSpans",
    "PartitionAllocSortSmallerSlotSpanFreeLists",
    "PartitionAllocStraightenLargerSlotSpanFreeLists",
] as const;

const SWITCHES_WRAPPED_SYM = Symbol.for("cloverOptimize.cmdSwitchesWrapped");

export function mergeJsFlags(rawValue: unknown): string {
    const existing = String(rawValue ?? "")
        .trim()
        .split(/\s+/)
        .filter(Boolean);
    const existingKeys = new Set(existing.map(tok => tok.split("=")[0]));
    for (const flag of REQUIRED_JS_FLAGS) {
        const key = flag.split("=")[0];
        if (!existingKeys.has(key)) {
            existing.push(flag);
            existingKeys.add(key);
        }
    }
    return existing.join(" ");
}

export function mergeCsvFeatures(
    rawValue: unknown,
    required: readonly string[] = REQUIRED_ENABLE_FEATURES,
): string {
    const existing = String(rawValue ?? "")
        .split(",")
        .map(s => s.trim())
        .filter(Boolean);
    const existingNames = new Set(existing.map(tok => tok.split(":")[0]));
    for (const feat of required) {
        const name = feat.split(":")[0];
        if (!existingNames.has(name)) {
            existing.push(feat);
            existingNames.add(name);
        }
    }
    return existing.join(",");
}

export function applyChromiumMemSwitches(ctx: CloverContext): string[] {
    const applied: string[] = [];
    try {
        const app = ctx.electron?.app;
        if (!app || !app.commandLine) {
            return applied;
        }
        if (typeof app.isReady === "function" && app.isReady()) {
            return applied;
        }

        const cl = app.commandLine as typeof app.commandLine & Record<symbol, unknown>;
        const setIfMissing = (name: string, value?: string): void => {
            if (!cl.hasSwitch(name)) {
                if (value === undefined) {
                    cl.appendSwitch(name);
                    applied.push(name);
                }
                else {
                    cl.appendSwitch(name, value);
                    applied.push(`${name}=${value}`);
                }
            }
        };

        setIfMissing("disk-cache-size", "16777216");
        setIfMissing("media-cache-size", "16777216");
        setIfMissing("disable-gpu-process-for-dx12-info-collection");
        setIfMissing("enable-aggressive-domstorage-flushing");

        const curJsFlags = cl.hasSwitch("js-flags")
            ? String(cl.getSwitchValue("js-flags") || "")
            : "";
        const mergedJsFlags = mergeJsFlags(curJsFlags);
        if (mergedJsFlags !== curJsFlags.trim()) {
            cl.appendSwitch("js-flags", mergedJsFlags);
            applied.push(`js-flags=${mergedJsFlags}`);
        }

        const curFeatures = cl.hasSwitch("enable-features")
            ? String(cl.getSwitchValue("enable-features") || "")
            : "";
        const mergedFeatures = mergeCsvFeatures(curFeatures);
        if (mergedFeatures !== curFeatures.trim()) {
            cl.appendSwitch("enable-features", mergedFeatures);
            applied.push(`enable-features=${mergedFeatures}`);
        }

        if (typeof cl.appendSwitch === "function" && !cl[SWITCHES_WRAPPED_SYM]) {
            const origAppendSwitch = cl.appendSwitch.bind(cl);
            const wrappedAppendSwitch = function (sw: string, val?: string): void {
                if (sw === "js-flags" || sw === "--js-flags") {
                    origAppendSwitch(sw, mergeJsFlags(val));
                    return;
                }
                if (sw === "enable-features" || sw === "--enable-features") {
                    origAppendSwitch(sw, mergeCsvFeatures(val));
                    return;
                }
                origAppendSwitch(sw, val);
            };
            try {
                cl.appendSwitch = wrappedAppendSwitch;
                cl[SWITCHES_WRAPPED_SYM] = true;
            }
            catch {
                try {
                    Object.defineProperty(cl, "appendSwitch", {
                        value: wrappedAppendSwitch,
                        configurable: true,
                        writable: true,
                    });
                    Object.defineProperty(cl, SWITCHES_WRAPPED_SYM, {
                        value: true,
                        configurable: true,
                        enumerable: false,
                    });
                }
                catch {}
            }
        }

        if (typeof app.once === "function") {
            app.once("will-finish-launching", () => {
                try {
                    const liveJs = cl.hasSwitch("js-flags")
                        ? String(cl.getSwitchValue("js-flags") || "")
                        : "";
                    const nextJs = mergeJsFlags(liveJs);
                    if (nextJs !== liveJs.trim()) {
                        cl.appendSwitch("js-flags", nextJs);
                    }
                    const liveFeat = cl.hasSwitch("enable-features")
                        ? String(cl.getSwitchValue("enable-features") || "")
                        : "";
                    const nextFeat = mergeCsvFeatures(liveFeat);
                    if (nextFeat !== liveFeat.trim()) {
                        cl.appendSwitch("enable-features", nextFeat);
                    }
                }
                catch {}
            });
        }
    }
    catch (err) {
        ctx.logger.warn(`Chromium command-line switch setup failed: ${String(err)}`);
    }
    return applied;
}
