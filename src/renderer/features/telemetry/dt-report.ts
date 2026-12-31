import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

export function installDtReportOptimize(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "dt.el.mounted",
                script: SCRIPT_GLOB.APP_ENTRY,
                arity: 3,
                isAsync: true,
                readsProps: ["eid", "show"],
                callsMethods: ["addEventListener", "set"],
                policy: "all",
            },
            detour() {
                stats.dtElDirectivesSkipped++;
            },
        },
        {
            target: {
                label: "dt.el.updated",
                script: SCRIPT_GLOB.APP_ENTRY,
                arity: 3,
                isAsync: true,
                hasStrings: ["[v-dt-el] setContext"],
                policy: "all",
            },
            detour() {
                stats.dtElDirectivesSkipped++;
            },
        },
        {
            target: {
                label: "dt.el.unmounted",
                script: SCRIPT_GLOB.APP_ENTRY,
                arity: 2,
                isAsync: true,
                readsProps: ["pgid", "eid", "show"],
                callsMethods: ["removeEventListener", "delete"],
                policy: "all",
            },
            detour() {},
        },
        {
            target: {
                label: "telemetry.beaconPreReport",
                script: SCRIPT_GLOB.APP,
                arity: 3,
                hasStrings: ["602", " no eventCode"],
                callsMethods: [
                    "isEventUpOnOff",
                    "isBlackEvent",
                    "isSampleEvent",
                    "onReport",
                    "reportError",
                ],
                policy: "all",
            },
            detour() {
                stats.telemetryDrops++;
            },
        },
        {
            target: {
                label: "telemetry.dtReportEvent",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: ["reportEvent, eventName: ", "eventName cannot be empty"],
                callsMethods: ["innerformatReport", "flushReport"],
                policy: "all",
            },
            detour() {
                stats.telemetryDrops++;
                return this;
            },
        },
        {
            target: {
                label: "telemetry.dtReportElement",
                script: SCRIPT_GLOB.APP,
                arity: 2,
                hasStrings: ["eventName can only be `dt_imp` and `dt_imp_end` or `dt_clck`"],
                callsMethods: ["fixPgid", "hasPage", "reportEvent"],
                policy: "all",
            },
            detour() {
                stats.telemetryDrops++;
                return this;
            },
        },
        {
            target: {
                label: "telemetry.dtReportPgOut",
                script: SCRIPT_GLOB.APP,
                arity: 4,
                hasStrings: ["reportPgOut pageInfo is invalid."],
                callsMethods: ["fixPgid", "getPage", "reportEvent"],
                policy: "all",
            },
            detour() {
                stats.telemetryDrops++;
                return this;
            },
        },
        {
            target: {
                label: "telemetry.dtReportPV",
                script: SCRIPT_GLOB.APP,
                arity: 1,
                hasStrings: ["dt_pg_isreturn"],
                callsMethods: ["fixPgid", "getPage", "reportEvent"],
                policy: "all",
            },
            detour() {
                stats.telemetryDrops++;
                return this;
            },
        },
        {
            target: {
                label: "telemetry.dtTraverseReport",
                script: SCRIPT_GLOB.APP,
                arity: 2,
                readsProps: ["observer"],
                callsMethods: ["getReportNode", "traverse"],
                policy: "all",
            },
            detour() {
                stats.telemetryDrops++;
            },
        },
        {
            target: {
                label: "telemetry.rcCollectSmoothness",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                isAsync: true,
                readsProps: ["smoothnessReportService", "SwitchAio"],
                callsMethods: ["collectWithScene"],
                policy: "all",
            },
            async detour() {
                stats.telemetryDrops++;
            },
        },
        {
            target: {
                label: "telemetry.rcLoadTianShu",
                script: SCRIPT_GLOB.APP,
                arity: 0,
                isAsync: true,
                readsProps: ["tianShuReportService", "TianShuReportService", "container"],
                writesProps: ["tianShuReportService"],
                policy: "all",
            },
            async detour() {
                stats.telemetryDrops++;
                return undefined;
            },
        },
    ];

    return batcher.inlineAll(specs, { watchFutureScripts: true });
}
