import type { JsHookBatchInlineSpec } from "@clovernt/sdk";
import type { HookHandleLike, JsHookBatcher, MainJsStats } from "../../shared";
import { SCRIPT_GLOB } from "../../shared";

export function installMainTelemetryOptimize(
    batcher: JsHookBatcher,
    stats: MainJsStats,
): HookHandleLike[] {
    const specs: JsHookBatchInlineSpec[] = [
        {
            target: {
                label: "mainTelemetry.beaconReport",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 3,
                isAsync: true,
                hasStrings: ["pc", "pcqq"],
                readsProps: ["eventCache"],
                callsMethods: ["getPlatformStr", "sendReport", "resetInterval"],
                policy: "all",
            },
            async detour() {
                stats.mainTelemetryDrops++;
            },
        },
        {
            target: {
                label: "mainTelemetry.beaconSendReport",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 1,
                isAsync: true,
                hasStrings: ["https://otheve.beacon.qq.com/analytics/v2_upload", "0WEB04SGH543EALS"],
                policy: "all",
            },
            async detour() {
                stats.mainTelemetryDrops++;
            },
        },
        {
            target: {
                label: "mainTelemetry.beaconResetInterval",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 0,
                readsProps: ["timer", "eventCache"],
                hasNumbers: [300_000],
                callsMethods: ["clearInterval", "setInterval"],
                policy: "all",
            },
            detour() {
                if (this && this.timer) {
                    clearInterval(this.timer);
                    this.timer = undefined;
                }
            },
        },
        {
            target: {
                label: "mainTelemetry.aegisReportEvent",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 3,
                isAsync: true,
                hasStrings: ["_RATE", "_BadCase"],
                readsProps: ["AEGIS_COMMON_RATE", "BadCaseLog", "aegis"],
                callsMethods: ["isOffLine", "reportEvent"],
                policy: "all",
            },
            async detour() {
                stats.mainTelemetryDrops++;
            },
        },
        {
            target: {
                label: "mainTelemetry.aegisReportPV",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 1,
                isAsync: true,
                readsProps: ["PV_RATE", "aegis"],
                callsMethods: ["isOffLine", "pv"],
                policy: "all",
            },
            async detour() {
                stats.mainTelemetryDrops++;
            },
        },
        {
            target: {
                label: "mainTelemetry.aegisReportError",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 1,
                isAsync: true,
                readsProps: ["Error_RATE", "aegis"],
                callsMethods: ["isOffLine", "error"],
                policy: "all",
            },
            async detour() {
                stats.mainTelemetryDrops++;
            },
        },
        {
            target: {
                label: "mainTelemetry.aegisReportBadCase",
                script: SCRIPT_GLOB.BACKGROUND,
                arity: 2,
                isAsync: true,
                readsProps: ["BadCaseLog", "aegis", "badCaseCommonParams"],
                callsMethods: ["isOffLine", "reportEvent"],
                policy: "all",
            },
            async detour() {
                stats.mainTelemetryDrops++;
            },
        },
    ];

    return batcher.inlineAll(specs, { watchFutureScripts: true });
}
