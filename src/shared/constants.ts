export const PLUGIN_NAME = "CloverOptimize";
export const PLUGIN_VERSION = "0.1.0";

export const RENDERER_CONFIG_CACHE_KEY = "__cloverOptimize_jsConfig_v1";

export const SCRIPT_GLOB = {
    APP: "*application.asar*",
    BACKGROUND: "*.background.js*",
    NODE_PLUGIN_BG: "*node-plugin.background.js*",
    VENDORS_VUE: "*vendors-vue.js*",
    BARRIER_FREE: "*barrier-free.js*",
    APP_ENTRY: "*app.js*",
    QQ_UTILS: "*commonNodeModule-tencent-qq-utils.js*",
    QQ_CONTAINER: "*commonNodeModule-tencent-qq-container.js*",
    BASE64_JS: "*commonNodeModule-base64-js.js*",
    KIT_INDEX: "*commonKitComponent-kit-index*",
} as const;

export const NATIVE_BRIDGE_RPC = {
    STATUS: "status",
    RUNTIME_INFO: "runtimeInfo",
    CONFIG: "config",
    UPDATE_CONFIG: "updateConfig",
    RESET_CONFIG: "resetConfig",
    ALLOCATOR_STATS: "allocatorStats",
    VIPS_STATS: "vipsStats",
    SQLITE_STATS: "sqliteStats",
    LOGGER_STATS: "loggerStats",
    ENV_CACHE_STATS: "envCacheStats",
    SHIPLY_POLL_STATS: "shiplyPollStats",
    FGE_STATS: "fgeStats",
    OILPAN_STATS: "oilpanStats",
    SET_WRAPPER_LOG_LEVEL: "setWrapperLogLevel",
    TRIM_MEMORY: "trimMemory",
    HAS_VISIBLE_WINDOW: "hasVisibleWindow",
} as const;

export const JS_BRIDGE_RPC = {
    GET_CONFIG: "jsGetConfig",
    PATCH_CONFIG: "jsPatchConfig",
    RESET_CONFIG: "jsResetConfig",
    GET_MAIN_STATS: "jsGetMainStats",
    GET_RUNTIME_SNAPSHOT: "jsGetRuntimeSnapshot",
} as const;

export const JS_BRIDGE_STREAM = {
    CONFIG_CHANGED: "js-config-changed",
} as const;

export const LAZY_INJECT_SYM = Symbol.for("cloverOptimize.lazyInjectGetter");
