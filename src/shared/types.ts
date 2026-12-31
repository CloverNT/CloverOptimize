export type DeepPartial<T> = T extends (...args: never[]) => unknown
    ? T
    : T extends readonly unknown[]
        ? T
        : T extends object
            ? { [K in keyof T]?: DeepPartial<T[K]> }
            : T;

export type SqliteDurabilityMode = "wal_normal" | "strict_full" | "off";

export interface NativeOptimizeConfig {
    enableWrapperAllocator: boolean;
    replaceCppAllocator: boolean;
    replaceCrtAllocator: boolean;
    mimallocPurgeDelayMs: number;
    mimallocPurgeDecommits: boolean;
    mimallocEagerCommit: boolean;
    mimallocPageCommitOnDemand: boolean;
    mimallocPageReclaimOnFree: boolean;
    mimallocPageFullRetain: number;
    mimallocArenaPurgeMult: number;
    mimallocGenericCollect: number;
    idleTrimIntervalSec: number;
    enableVipsCacheLimit: boolean;
    vipsMaxMemMb: number;
    vipsMaxOps: number;
    vipsMaxFiles: number;
    vipsMaxConcurrency: number;
    glibMaxUnusedThreads: number;
    glibMaxIdleTimeMs: number;
    enableSqliteOptimizer: boolean;
    sqliteFixMultiInstance: boolean;
    sqliteBusyTimeoutMs: number;
    sqliteDisableFullFsync: boolean;
    sqliteDurabilityMode: SqliteDurabilityMode;
    sqliteHotCacheKb: number;
    sqliteAuxCacheKb: number;
    enableLoggerThrottle: boolean;
    enableJsSendLogThrottle: boolean;
    enableNotifyMemberInfoLogSkip: boolean;
    wrapperMinLogLevel: number;
    enableQqntEnvCache: boolean;
    enableFgeBitstreamAccel: boolean;
    enableShiplyPollThrottle: boolean;
    shiplyPollSliceMs: number;
    shiplyMaxQueueThreads: number;
    enableOilpanPoolDecommit: boolean;
    patchMainProcessOilpan: boolean;
    verboseLogging: boolean;
}

export interface RuntimeInfo {
    mode: string;
    platform: string;
    qqVersion: string;
    buildId: string;
    pluginVersion: string;
}

export interface OptimizationStatus {
    name: string;
    description: string;
    enabled: boolean;
    active: boolean;
    summary: string;
}

export interface MimallocStats {
    version: number;
    elapsedMs: number;
    userMs: number;
    systemMs: number;
    currentRssBytes: number;
    peakRssBytes: number;
    currentCommitBytes: number;
    peakCommitBytes: number;
    pageFaults: number;
    purgeDelayMs: number;
    purgeDecommits: boolean;
    pageCommitOnDemand: boolean;
    pageReclaimOnFree: boolean;
    pageFullRetain: number;
    arenaPurgeMult: number;
    genericCollect: number;
}

export interface VipsCacheStats {
    attached: boolean;
    vipsInitialized: boolean;
    moduleName: string;
    configuredMaxMemBytes: number;
    configuredMaxOps: number;
    configuredMaxFiles: number;
    configuredMaxConcurrency: number;
    effectiveConcurrency: number;
    glibThreadPoolTuned: boolean;
    glibMaxUnusedThreads: number;
    glibMaxIdleTimeMs: number;
    trackedMemBytes: number;
    trackedMemHighwaterBytes: number;
    cachedOpsCount: number;
    trimDropCount: number;
}

export interface SqliteOptimizerStats {
    attached: boolean;
    hooksInstalled: number;
    connectionsOpened: number;
    activeConnections: number;
    multiInstanceRetries: number;
    fullFsyncRewrites: number;
    walNormalApplied: number;
    cacheSizeTuned: number;
    shrinkMemoryCalls: number;
    detail: string;
}

export interface LoggerOptimizerStats {
    attached: boolean;
    sendLogHooked: boolean;
    notifyMemberInfoHooked: boolean;
    minLevel: number;
    queriesIntercepted: number;
    sendLogShortCircuits: number;
    notifyMemberInfoSkips: number;
    detail: string;
}

export interface QqntEnvCacheStats {
    attached: boolean;
    moduleName: string;
    v8ThreadCheckCallsites: number;
    v8ThreadCheckCached: boolean;
    v8ThreadCheckSet: boolean;
    cacheHits: number;
    detail: string;
}

export interface ShiplyPollStats {
    attached: boolean;
    effectiveSliceMs: number;
    effectiveIterations: number;
    threadCapAttached: boolean;
    maxQueueThreads: number;
    threadsSaved: number;
    detail: string;
}

export interface FgeBitstreamStats {
    attached: boolean;
    readBitsHooked: boolean;
    readVbrHooked: boolean;
    refillHooked: boolean;
    inlineFastRefill: boolean;
    readBitsCalls: number;
    readVbrCalls: number;
    refillCalls: number;
    detail: string;
}

export interface OilpanPoolStats {
    enabled: boolean;
    active: boolean;
    mainPatched: boolean;
    resolveStatus: string;
    machine: number;
    site0Rva: number;
    freeMemoryHandlingOffset: number;
    engineBGuardCount: number;
    decommitFlagDefault: number;
    renderersLoaded: number;
    renderersPatched: number;
    renderersAlreadyPatched: number;
    renderersNotAffected: number;
    renderersSkippedDisabled: number;
    renderersFailed: number;
    detail: string;
}

export interface SharedHookStats {
    diCacheHits: number;
    diEternalHits: number;
    diCacheMisses: number;
    diSimpleIdSkips: number;
    diServiceLazyInjectMemoized: number;
    diReactiveLazyUnlocked: number;
    diManualGetterMemoized: number;
    logInfoDrops: number;
    logDebugDrops: number;
    logVerboseDrops: number;
}

export interface MainJsStats extends SharedHookStats {
    chatPoolPreheatsSkipped: number;
    chatPoolOnDemandFallbacks: number;
    blankPoolPreheatsSkipped: number;
    speculativeWinPreheatsSkipped: number;
    exAppPreheatsSkipped: number;
    exAppsReaped: number;
    mainTelemetryDrops: number;
    mainGcRuns: number;
    mainGcSource: string;
    hooksInstalled: number;
    compilerHooked: boolean;
    trackedScripts: number;
}

export interface RendererJsStats extends SharedHookStats {
    bfDeepWatchDowngrades: number;
    bfReactiveStaticSkips: number;
    bfItemBindReuses: number;
    bfItemBindNew: number;
    bfListCoalesced: number;
    bfSetLabelFast: number;
    bfFocusDelegated: number;
    bfFocusDeferred: number;
    bfGetItemElListFast: number;
    quteBindCached: number;
    quteLazyProtoSetups: number;
    quteLazyMethodBinds: number;
    quteInitPropsFast: number;
    quteCleanupFast: number;
    quteDestroyFast: number;
    quteDoubleBindSkipped: number;
    quteApplyEventsFast: number;
    quteFragMounts: number;
    quteNativeElFast: number;
    quteStyleFast: number;
    flatInjectMounts: number;
    flatProvideMounts: number;
    lazyProvidesDeferred: number;
    lazyProvidesMaterialized: number;
    overriddenMsgSkips: number;
    stickerCacheHits: number;
    stickerCacheMisses: number;
    base64NativeFast: number;
    rcAbstractFast: number;
    rcAbstractKeyFast: number;
    rcSliceCacheHits: number;
    rcRangeNoopSkips: number;
    rcRangeLogSkips: number;
    vlistScrollCoalesced: number;
    vlistRangeNoopSkips: number;
    speculativePreloadsDeferred: number;
    fastDateHits: number;
    recognizeTextCacheHits: number;
    avatarLoadCacheHits: number;
    avatarLoadCacheMisses: number;
    avatarUrlCacheHits: number;
    guildWebviewDeferred: number;
    guildWebviewUnloaded: number;
    dtElDirectivesSkipped: number;
    telemetryDrops: number;
    vueLazyInjectClasses: number;
    vueLazyInjectEliminated: number;
    nonVueLazyInjectMemoized: number;
    vueMethodsLazyDeferred: number;
    vueComputedLazyDeferred: number;
    vueComputedMaterialized: number;
    qqFaceCacheHits: number;
    tooltipLazyActivations: number;
    tooltipFloatCardDeferred: number;
    emojiFaceTooltipBypassed: number;
    emojiCollTooltipBypassed: number;
    emojiLazyImgs: number;
    emojiImgSrcDeferred: number;
    imageCompLazyImgs: number;
    emojiCollectionDeferred: number;
    emojiQQFacesDeferred: number;
    emojiColsCacheHits: number;
    vlistKeFast: number;
    vlistOeCoalesced: number;
    vlistScrollBarCoalesced: number;
    vlistUpdateIdxScrollSkipped: number;
    vlistThumbAttached: number;
    vlistThumbGpuUpdates: number;
    honorKeyFast: number;
    arkFixHeightFast: number;
    findScrollViewHits: number;
    msgVisibleFast: number;
    nativeVlistMountFast: number;
    rcScrollIntoViewDeferred: number;
    toxicCssRulesScoped: number;
    navBodyMouseMoveEliminated: number;
    chatStoreCacheTrimmed: number;
    auxCssObserverFixed: number;
    miniProfileWinClosed: number;
    svgDocsEliminated: number;
    svgUseInlined: number;
    svgUsePreIntercepted: number;
    idleGcRuns: number;
    hooksInstalled: number;
    installMs: number;
    compilerHooked: boolean;
    trackedScripts: number;
}

export interface MainRuntimeSnapshot {
    coreVersion: string;
    qqVersion: string;
    mode: string;
    mainStats: MainJsStats;
}

export interface NativeOverviewSnapshot {
    runtimeInfo: RuntimeInfo | null;
    statuses: OptimizationStatus[];
    allocator: MimallocStats | null;
    vips: VipsCacheStats | null;
    sqlite: SqliteOptimizerStats | null;
    logger: LoggerOptimizerStats | null;
    envCache: QqntEnvCacheStats | null;
    shiply: ShiplyPollStats | null;
    fge: FgeBitstreamStats | null;
    oilpan: OilpanPoolStats | null;
}

export interface HookHandleLike {
    remove: () => void;
    enable?: () => boolean;
    disable?: () => boolean;
    isEnabled?: () => boolean;
}

export interface WarnLogger {
    warn: (message: string) => void;
    error?: (message: string) => void;
}
