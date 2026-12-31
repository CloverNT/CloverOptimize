import type {
    DeepPartial,
    FgeBitstreamStats,
    JsOptimizeConfig,
    LoggerOptimizerStats,
    MainJsStats,
    MainRuntimeSnapshot,
    MimallocStats,
    NativeOptimizeConfig,
    NativeOverviewSnapshot,
    OilpanPoolStats,
    OptimizationStatus,
    QqntEnvCacheStats,
    RuntimeInfo,
    ShiplyPollStats,
    SqliteOptimizerStats,
    VipsCacheStats,
} from "../shared";
import { bridge, log } from "clover:renderer";
import {
    JS_BRIDGE_RPC,
    JS_BRIDGE_STREAM,
    NATIVE_BRIDGE_RPC,
    PLUGIN_NAME,
} from "../shared";

export const rendererLog = log(PLUGIN_NAME);

const pluginBridge = bridge.plugin(PLUGIN_NAME);

async function safeCall<T>(method: string, fallback: T, ...args: unknown[]): Promise<T> {
    try {
        return await pluginBridge.call<T>(method, ...args);
    }
    catch {
        return fallback;
    }
}

export const cloverOptimizeApi = {
    getNativeConfig(): Promise<NativeOptimizeConfig> {
        return pluginBridge.call<NativeOptimizeConfig>(NATIVE_BRIDGE_RPC.CONFIG);
    },

    updateNativeConfig(next: NativeOptimizeConfig): Promise<NativeOptimizeConfig> {
        return pluginBridge.call<NativeOptimizeConfig>(NATIVE_BRIDGE_RPC.UPDATE_CONFIG, next);
    },

    resetNativeConfig(): Promise<NativeOptimizeConfig> {
        return pluginBridge.call<NativeOptimizeConfig>(NATIVE_BRIDGE_RPC.RESET_CONFIG);
    },

    trimMemory(force = true): Promise<boolean> {
        return pluginBridge.call<boolean>(NATIVE_BRIDGE_RPC.TRIM_MEMORY, force);
    },

    setWrapperLogLevel(level: number): Promise<boolean> {
        return pluginBridge.call<boolean>(NATIVE_BRIDGE_RPC.SET_WRAPPER_LOG_LEVEL, level);
    },

    async getNativeOverview(): Promise<NativeOverviewSnapshot> {
        const [
            runtimeInfo,
            statuses,
            allocator,
            vips,
            sqlite,
            logger,
            envCache,
            shiply,
            fge,
            oilpan,
        ] = await Promise.all([
            safeCall<RuntimeInfo | null>(NATIVE_BRIDGE_RPC.RUNTIME_INFO, null),
            safeCall<OptimizationStatus[]>(NATIVE_BRIDGE_RPC.STATUS, []),
            safeCall<MimallocStats | null>(NATIVE_BRIDGE_RPC.ALLOCATOR_STATS, null),
            safeCall<VipsCacheStats | null>(NATIVE_BRIDGE_RPC.VIPS_STATS, null),
            safeCall<SqliteOptimizerStats | null>(NATIVE_BRIDGE_RPC.SQLITE_STATS, null),
            safeCall<LoggerOptimizerStats | null>(NATIVE_BRIDGE_RPC.LOGGER_STATS, null),
            safeCall<QqntEnvCacheStats | null>(NATIVE_BRIDGE_RPC.ENV_CACHE_STATS, null),
            safeCall<ShiplyPollStats | null>(NATIVE_BRIDGE_RPC.SHIPLY_POLL_STATS, null),
            safeCall<FgeBitstreamStats | null>(NATIVE_BRIDGE_RPC.FGE_STATS, null),
            safeCall<OilpanPoolStats | null>(NATIVE_BRIDGE_RPC.OILPAN_STATS, null),
        ]);
        return {
            runtimeInfo,
            statuses,
            allocator,
            vips,
            sqlite,
            logger,
            envCache,
            shiply,
            fge,
            oilpan,
        };
    },

    getJsConfig(): Promise<JsOptimizeConfig> {
        return pluginBridge.call<JsOptimizeConfig>(JS_BRIDGE_RPC.GET_CONFIG);
    },

    patchJsConfig(partial: DeepPartial<JsOptimizeConfig>): Promise<JsOptimizeConfig> {
        return pluginBridge.call<JsOptimizeConfig>(JS_BRIDGE_RPC.PATCH_CONFIG, partial);
    },

    resetJsConfig(): Promise<JsOptimizeConfig> {
        return pluginBridge.call<JsOptimizeConfig>(JS_BRIDGE_RPC.RESET_CONFIG);
    },

    getMainStats(): Promise<MainJsStats | null> {
        return safeCall<MainJsStats | null>(JS_BRIDGE_RPC.GET_MAIN_STATS, null);
    },

    getMainRuntimeSnapshot(): Promise<MainRuntimeSnapshot | null> {
        return safeCall<MainRuntimeSnapshot | null>(JS_BRIDGE_RPC.GET_RUNTIME_SNAPSHOT, null);
    },

    subscribeJsConfig(onChange: (cfg: JsOptimizeConfig) => void): Promise<() => void> {
        return pluginBridge.subscribe<JsOptimizeConfig>(JS_BRIDGE_STREAM.CONFIG_CHANGED, (batch) => {
            const latest = batch[batch.length - 1];
            if (latest) {
                onChange(latest);
            }
        });
    },
};
