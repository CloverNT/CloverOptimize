import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { JsHookBatcher } from "../jshook-batch";
import type { HookHandleLike, SharedHookStats } from "../types";

export interface LoggerShortCircuitOptions {
    scriptPattern: string;
    stats: SharedHookStats;
}

function forwardArgs(orig: (...args: any[]) => any, receiver: unknown, argsObj: IArguments): unknown {
    const n = argsObj.length;
    if (n <= 1) return orig.call(receiver);
    if (n === 2) return orig.call(receiver, argsObj[1]);
    if (n === 3) return orig.call(receiver, argsObj[1], argsObj[2]);
    if (n === 4) return orig.call(receiver, argsObj[1], argsObj[2], argsObj[3]);
    const forward: unknown[] = [];
    for (let i = 1; i < n; i++) {
        forward.push(argsObj[i]);
    }
    return orig.apply(receiver, forward);
}

export function installLoggerShortCircuit(
    batcher: JsHookBatcher,
    options: LoggerShortCircuitOptions,
): HookHandleLike[] {
    const { scriptPattern, stats } = options;

    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "logger.info",
                script: scriptPattern,
                arity: 0,
                readsProps: ["tag", "id", "INFO", "ENABLE_INFO"],
                callsMethods: ["write", "format"],
                policy: "all",
            },
            detour(orig) {
                const ctor = this?.constructor as { ENABLE_INFO?: boolean } | undefined;
                if (ctor && ctor.ENABLE_INFO === false) {
                    stats.logInfoDrops++;
                    return;
                }
                return forwardArgs(orig, this, arguments);
            },
        },
        {
            target: {
                label: "logger.debug",
                script: scriptPattern,
                arity: 0,
                readsProps: ["tag", "id", "DEBUG", "ENABLE_DEBUG"],
                callsMethods: ["write"],
                policy: "all",
            },
            detour(orig) {
                const ctor = this?.constructor as { ENABLE_DEBUG?: boolean } | undefined;
                if (ctor && ctor.ENABLE_DEBUG === false) {
                    stats.logDebugDrops++;
                    return;
                }
                return forwardArgs(orig, this, arguments);
            },
        },
        {
            target: {
                label: "logger.verbose",
                script: scriptPattern,
                arity: 0,
                readsProps: [
                    "tag",
                    "id",
                    "VERBOSE",
                    "ENABLE_VERBOSE",
                ],
                callsMethods: ["write", "format"],
                policy: "all",
            },
            detour(orig) {
                const ctor = this?.constructor as { ENABLE_VERBOSE?: boolean } | undefined;
                if (ctor && ctor.ENABLE_VERBOSE === false) {
                    stats.logVerboseDrops++;
                    return;
                }
                return forwardArgs(orig, this, arguments);
            },
        },
    ];

    return batcher.inlineAll(specs, { watchFutureScripts: true });
}
