import type {
    DeepPartial,
    JsOptimizeConfig,
    MainRuntimeSnapshot,
    NativeOptimizeConfig,
    NativeOverviewSnapshot,
    OptimizationStatus,
    RendererJsStats,
    SqliteDurabilityMode,
} from "../../shared";
import { ui } from "clover:renderer";
import {
    DEFAULT_JS_CONFIG,
    normalizeJsConfig,
    PLUGIN_NAME,
    PLUGIN_VERSION,
} from "../../shared";
import { cloverOptimizeApi, rendererLog } from "../bridge-client";
import {
    createAlert,
    createButton,
    createGroup,
    createGroupAction,
    createNumberRow,
    createRow,
    createSelectRow,
    createTag,
    createToggleRow,
    createValueRow,
} from "./components";

function formatMiB(bytes: number | undefined): string {
    if (!bytes || !Number.isFinite(bytes)) return "0.0 MiB";
    return `${(bytes / (1024 * 1024)).toFixed(1)} MiB`;
}

function findStatus(statuses: OptimizationStatus[], name: string): OptimizationStatus | undefined {
    return statuses.find(s => s.name === name);
}

function statusTag(st: OptimizationStatus | undefined): HTMLElement {
    if (!st) return createTag("未加载", "grey");
    if (!st.enabled) return createTag("已禁用", "grey");
    return createTag(st.active ? "已激活" : "待附着", st.active ? "ok" : "warn");
}

export function registerCloverOptimizeSettingsPage(
    getRendererStats: () => RendererJsStats,
    persistRendererCache: (cfg: JsOptimizeConfig) => void,
): () => void {
    return ui.registerSettingsPage({
        id: `${PLUGIN_NAME}:settings`,
        plugin: PLUGIN_NAME,
        title: PLUGIN_NAME,
        description: "配置原生堆分配器、SQLite 持久性策略、libvips 配额、V8 Oilpan 去提交及运行时脚本挂钩。",
        placement: "panel",
        order: 15,
        async render(container) {
            let disposed = false;
            let nativeCfg: NativeOptimizeConfig | null = null;
            let jsCfg: JsOptimizeConfig = structuredClone(DEFAULT_JS_CONFIG);
            let nativeOverview: NativeOverviewSnapshot | null = null;
            let mainSnapshot: MainRuntimeSnapshot | null = null;
            let noticeText = "";
            let noticeTone: "warn" | "error" | undefined;

            const loadAll = async (): Promise<void> => {
                try {
                    const [nc, jc, overview, mainSnap] = await Promise.all([
                        cloverOptimizeApi.getNativeConfig().catch(() => null),
                        cloverOptimizeApi.getJsConfig().catch(() => jsCfg),
                        cloverOptimizeApi.getNativeOverview().catch(() => null),
                        cloverOptimizeApi.getMainRuntimeSnapshot().catch(() => null),
                    ]);
                    nativeCfg = nc;
                    jsCfg = normalizeJsConfig(jc);
                    persistRendererCache(jsCfg);
                    nativeOverview = overview;
                    mainSnapshot = mainSnap;
                }
                catch (err) {
                    rendererLog.warn(`Settings state query failed: ${String(err)}`);
                }
            };

            await loadAll();
            if (disposed) return;

            const applyNativePatch = async (
                partial: Partial<NativeOptimizeConfig>,
                requiresRestart = true,
            ): Promise<void> => {
                if (!nativeCfg) return;
                try {
                    const next: NativeOptimizeConfig = {
                        ...nativeCfg,
                        ...partial,
                    };
                    nativeCfg = await cloverOptimizeApi.updateNativeConfig(next);
                    if (requiresRestart) {
                        noticeText = "原生配置已写入磁盘；涉及模块初始化参数需重启进程后生效。";
                        noticeTone = "warn";
                    }
                    else {
                        noticeText = "原生配置已写入并热生效。";
                        noticeTone = undefined;
                    }
                    if (!disposed) renderContent();
                }
                catch (err) {
                    noticeText = `写入原生配置失败：${String(err)}`;
                    noticeTone = "error";
                    rendererLog.error(`updateNativeConfig failed: ${String(err)}`);
                    if (!disposed) renderContent();
                }
            };

            const applyJsPatch = async (
                partial: DeepPartial<JsOptimizeConfig>,
                scopeNote: string,
            ): Promise<void> => {
                try {
                    jsCfg = normalizeJsConfig(await cloverOptimizeApi.patchJsConfig(partial));
                    persistRendererCache(jsCfg);
                    noticeText = scopeNote;
                    noticeTone = "warn";
                    if (!disposed) renderContent();
                }
                catch (err) {
                    noticeText = `写入脚本配置失败：${String(err)}`;
                    noticeTone = "error";
                    rendererLog.error(`patchJsConfig failed: ${String(err)}`);
                    if (!disposed) renderContent();
                }
            };

            function renderContent(): void {
                const nodes: HTMLElement[] = [];
                const statuses = nativeOverview?.statuses ?? [];
                const activeCount = statuses.filter(s => s.active).length;
                const rt = nativeOverview?.runtimeInfo;
                const mi = nativeOverview?.allocator;
                const sql = nativeOverview?.sqlite;
                const vips = nativeOverview?.vips;
                const oilpan = nativeOverview?.oilpan;
                const rStats = getRendererStats();
                const mStats = mainSnapshot?.mainStats;

                if (noticeText) {
                    nodes.push(createAlert(noticeText, noticeTone));
                }

                const overviewRows: HTMLElement[] = [
                    createRow({
                        title: [
                            "进程环境",
                            createTag(`v${rt?.pluginVersion ?? PLUGIN_VERSION}`, "blue"),
                            createTag(rt?.platform ?? "unknown", "grey"),
                            createTag(rt?.mode ?? mainSnapshot?.mode ?? "desktop", "grey"),
                        ],
                        tip: rt
                            ? `QQNT ${rt.qqVersion} (Build ${rt.buildId}) / CloverCore ${mainSnapshot?.coreVersion ?? "-"}`
                            : `QQNT ${mainSnapshot?.qqVersion ?? "-"} / CloverCore ${mainSnapshot?.coreVersion ?? "-"}`,
                        tail: createTag(
                            statuses.length > 0
                                ? `${activeCount}/${statuses.length} 原生模块已激活`
                                : "原生模块未连接",
                            activeCount > 0
                                ? "ok"
                                : "warn",
                        ),
                    }),
                    createValueRow(
                        "mimalloc 堆统计",
                        mi && mi.version > 0
                            ? `RSS ${formatMiB(mi.currentRssBytes)} / 峰值 ${formatMiB(mi.peakRssBytes)} / 提交 ${formatMiB(mi.currentCommitBytes)} / 延迟 ${mi.purgeDelayMs} ms`
                            : "未初始化",
                    ),
                    createValueRow(
                        "SQLite 数据库引擎",
                        sql?.attached
                            ? `活跃连接 ${sql.activeConnections} / 累计 ${sql.connectionsOpened} / WAL 调优 ${sql.walNormalApplied} / 多实例重试 ${sql.multiInstanceRetries}`
                            : "等待 wrapper.node 加载",
                    ),
                    createValueRow(
                        "libvips 图像缓存",
                        vips?.attached
                            ? `追踪 ${formatMiB(vips.trackedMemBytes)} / 峰值 ${formatMiB(vips.trackedMemHighwaterBytes)} / 操作 ${vips.cachedOpsCount} / 并发 ${vips.effectiveConcurrency}`
                            : "等待 libvips 加载",
                    ),
                    createValueRow(
                        "V8 Oilpan 页面去提交",
                        oilpan
                            ? `主进程 ${oilpan.mainPatched ? "已修补" : "未修补"} / 渲染进程 ${oilpan.renderersPatched}/${oilpan.renderersLoaded} 已修补`
                            : "不可用",
                    ),
                    createValueRow(
                        "运行时脚本挂钩",
                        `主进程 ${mStats?.hooksInstalled ?? 0} 项 (GC ${mStats?.mainGcRuns ?? 0} 次) / 当前渲染进程 ${rStats.hooksInstalled} 项 (${rStats.installMs.toFixed(1)} ms)`,
                    ),
                ];

                nodes.push(
                    createGroup("运行时遥测", overviewRows, {
                        extra: [
                            createGroupAction("刷新", async () => {
                                await loadAll();
                                if (!disposed) renderContent();
                            }),
                            createGroupAction("修剪工作集", async () => {
                                try {
                                    await cloverOptimizeApi.trimMemory(true);
                                    await loadAll();
                                    ui.toast("已执行堆回收与工作集修剪。", "success");
                                    if (!disposed) renderContent();
                                }
                                catch (err) {
                                    ui.toast(`工作集修剪失败：${String(err)}`, "error");
                                }
                            }),
                        ],
                    }),
                );

                if (nativeCfg) {
                    const nc = nativeCfg;
                    const allocSt = findStatus(statuses, "WrapperAllocator");
                    const vipsSt = findStatus(statuses, "VipsCache");
                    const sqlSt = findStatus(statuses, "SqliteOptimizer");
                    const logSt = findStatus(statuses, "LoggerThrottle");
                    const envSt = findStatus(statuses, "QqntEnvCache");
                    const shiplySt = findStatus(statuses, "ShiplyPoll");
                    const fgeSt = findStatus(statuses, "FgeBitstream");
                    const oilpanSt = findStatus(statuses, "OilpanPoolDecommit");

                    nodes.push(
                        createGroup(
                            "原生堆与工作集（Native）",
                            [
                                createToggleRow(
                                    [
                                        "启用 Wrapper mimalloc 堆替换",
                                        statusTag(allocSt),
                                    ],
                                    allocSt?.summary || "以 mimalloc 替换 wrapper.node 的 C++ 运算符与 CRT 基础堆例程（需重启进程）。",
                                    nc.enableWrapperAllocator,
                                    v => void applyNativePatch({ enableWrapperAllocator: v }, true),
                                ),
                                createToggleRow(
                                    "替换 C++ 分配器（operator new/delete）",
                                    "接管 wrapper.node 内的 C++ 分配分发入口（需重启进程）。",
                                    nc.replaceCppAllocator,
                                    v => void applyNativePatch({ replaceCppAllocator: v }, true),
                                    !nc.enableWrapperAllocator,
                                ),
                                createToggleRow(
                                    "替换 CRT 基础堆（_malloc_base/_free_base）",
                                    "接管静态 UCRT 基础分配与释放例程（需重启进程）。",
                                    nc.replaceCrtAllocator,
                                    v => void applyNativePatch({ replaceCrtAllocator: v }, true),
                                    !nc.enableWrapperAllocator,
                                ),
                                createNumberRow(
                                    "页面回收延迟（ms）",
                                    "mimalloc 空闲内存段执行 MEM_DECOMMIT 前的等待时长（0~60000，需重启进程）。",
                                    nc.mimallocPurgeDelayMs,
                                    { min: 0, max: 60_000, step: 50 },
                                    v => void applyNativePatch({ mimallocPurgeDelayMs: v }, true),
                                    !nc.enableWrapperAllocator,
                                ),
                                createToggleRow(
                                    "空闲段去提交物理页（MEM_DECOMMIT）",
                                    "允许回收线程将空闲保留页归还操作系统提交配额（需重启进程）。",
                                    nc.mimallocPurgeDecommits,
                                    v => void applyNativePatch({ mimallocPurgeDecommits: v }, true),
                                    !nc.enableWrapperAllocator,
                                ),
                                createToggleRow(
                                    "按需提交页面（Page Commit On Demand）",
                                    "推迟物理页提交至首次写入，降低冷段常驻集（需重启进程）。",
                                    nc.mimallocPageCommitOnDemand,
                                    v => void applyNativePatch({ mimallocPageCommitOnDemand: v }, true),
                                    !nc.enableWrapperAllocator,
                                ),
                                createNumberRow(
                                    "空闲工作集修剪周期（s）",
                                    "后台周期调用堆回收与 EmptyWorkingSet；设为 0 禁用周期修剪（热生效）。",
                                    nc.idleTrimIntervalSec,
                                    { min: 0, max: 3600, step: 5 },
                                    v => void applyNativePatch({ idleTrimIntervalSec: v }, false),
                                ),
                            ],
                        ),
                    );

                    nodes.push(
                        createGroup(
                            "存储、图像与原生内核（Native）",
                            [
                                createToggleRow(
                                    [
                                        "SQLite 多实例修复与缓存调优",
                                        statusTag(sqlSt),
                                    ],
                                    sqlSt?.summary || "修复多实例 SQLITE_BUSY 锁冲突并应用 WAL/缓存页配额（需重启进程）。",
                                    nc.enableSqliteOptimizer,
                                    v => void applyNativePatch({ enableSqliteOptimizer: v }, true),
                                ),
                                createSelectRow<SqliteDurabilityMode>(
                                    "SQLite 持久性模式",
                                    "控制事务同步策略；WAL + NORMAL 可显著降低同步磁盘刷新阻塞（需重启进程）。",
                                    nc.sqliteDurabilityMode,
                                    [
                                        { value: "wal_normal", label: "WAL + SYNCHRONOUS=NORMAL（推荐）" },
                                        { value: "strict_full", label: "WAL + SYNCHRONOUS=FULL" },
                                        { value: "off", label: "保持宿主默认" },
                                    ],
                                    v => void applyNativePatch({ sqliteDurabilityMode: v }, true),
                                    !nc.enableSqliteOptimizer,
                                ),
                                createNumberRow(
                                    "SQLite 锁等待超时（ms）",
                                    "写入 sqlite3_busy_timeout 的最大锁竞争等待时长（0~120000，需重启进程）。",
                                    nc.sqliteBusyTimeoutMs,
                                    { min: 0, max: 120_000, step: 1000 },
                                    v => void applyNativePatch({ sqliteBusyTimeoutMs: v }, true),
                                    !nc.enableSqliteOptimizer,
                                ),
                                createNumberRow(
                                    "SQLite 热库缓存上限（KiB）",
                                    "为核心消息数据库设置的 PRAGMA cache_size 配额（256~65536，需重启进程）。",
                                    nc.sqliteHotCacheKb,
                                    { min: 256, max: 65_536, step: 256 },
                                    v => void applyNativePatch({ sqliteHotCacheKb: v }, true),
                                    !nc.enableSqliteOptimizer,
                                ),
                                createToggleRow(
                                    [
                                        "libvips 缓存配额与 GLib 线程池限制",
                                        statusTag(vipsSt),
                                    ],
                                    vipsSt?.summary || "限制图像解码缓存内存上限、操作数与后台工作线程数（需重启进程）。",
                                    nc.enableVipsCacheLimit,
                                    v => void applyNativePatch({ enableVipsCacheLimit: v }, true),
                                ),
                                createNumberRow(
                                    "libvips 缓存内存上限（MiB）",
                                    "传递给 vips_cache_set_max_mem 的内存上限（4~512，需重启进程）。",
                                    nc.vipsMaxMemMb,
                                    { min: 4, max: 512, step: 4 },
                                    v => void applyNativePatch({ vipsMaxMemMb: v }, true),
                                    !nc.enableVipsCacheLimit,
                                ),
                                createNumberRow(
                                    "libvips 最大并发线程数",
                                    "传递给 vips_concurrency_set 的解码工作线程配额（1~16，需重启进程）。",
                                    nc.vipsMaxConcurrency,
                                    { min: 1, max: 16, step: 1 },
                                    v => void applyNativePatch({ vipsMaxConcurrency: v }, true),
                                    !nc.enableVipsCacheLimit,
                                ),
                                createToggleRow(
                                    [
                                        "QQXlog 原生日志前置过滤",
                                        statusTag(logSt),
                                    ],
                                    logSt?.summary || "拦截低于阈值的原生日志与冗余群成员格式化调用（需重启进程）。",
                                    nc.enableLoggerThrottle,
                                    v => void applyNativePatch({ enableLoggerThrottle: v }, true),
                                ),
                                createSelectRow<string>(
                                    "QQXlog 最低输出级别",
                                    "低于所选级别的 xlogger 调用直接短路返回（热生效）。",
                                    String(nc.wrapperMinLogLevel),
                                    [
                                        { value: "0", label: "0 - Verbose" },
                                        { value: "1", label: "1 - Debug" },
                                        { value: "2", label: "2 - Info" },
                                        { value: "3", label: "3 - Warn（默认）" },
                                        { value: "4", label: "4 - Error" },
                                        { value: "5", label: "5 - Fatal" },
                                        { value: "6", label: "6 - None" },
                                    ],
                                    v => void applyNativePatch({
                                        wrapperMinLogLevel: Number(v),
                                    }, false),
                                    !nc.enableLoggerThrottle,
                                ),
                                createToggleRow(
                                    [
                                        "QQNT 环境变量读取缓存",
                                        statusTag(envSt),
                                    ],
                                    envSt?.summary || "缓存高频 getenv(V8_THREAD_CHECK) 系统调用结果（需重启进程）。",
                                    nc.enableQqntEnvCache,
                                    v => void applyNativePatch({ enableQqntEnvCache: v }, true),
                                ),
                                createToggleRow(
                                    [
                                        "Shiply 轮询节流与线程上限",
                                        statusTag(shiplySt),
                                    ],
                                    shiplySt?.summary || "拉长轮询休眠时间片并限制 ResHubOperationQueue 并发线程数（需重启进程）。",
                                    nc.enableShiplyPollThrottle,
                                    v => void applyNativePatch({ enableShiplyPollThrottle: v }, true),
                                ),
                                createToggleRow(
                                    [
                                        "FGESDK 位流解码快速路径",
                                        statusTag(fgeSt),
                                    ],
                                    fgeSt?.summary || "以内联快速路径替换高频位流解码函数（需重启进程）。",
                                    nc.enableFgeBitstreamAccel,
                                    v => void applyNativePatch({ enableFgeBitstreamAccel: v }, true),
                                ),
                                createToggleRow(
                                    [
                                        "V8 Oilpan 页面池去提交",
                                        statusTag(oilpanSt),
                                    ],
                                    oilpanSt?.summary || "对 Oilpan 释放后的空托管页执行操作系统级去提交（需重启进程）。",
                                    nc.enableOilpanPoolDecommit,
                                    v => void applyNativePatch({ enableOilpanPoolDecommit: v }, true),
                                ),
                            ],
                        ),
                    );
                }

                const mc = jsCfg.main;
                const mainNote = "主进程脚本配置已保存；重启进程后应用全部主进程变更。";
                nodes.push(
                    createGroup("主进程调度（Electron Main）", [
                        createToggleRow(
                            "Chromium 内存预算命令行标志",
                            "启动前合并磁盘/媒体缓存配额、PartitionAlloc 排序与 V8 字节码冲刷参数。",
                            mc.chromiumSwitches,
                            v => void applyJsPatch({
                                main: { chromiumSwitches: v },
                            }, mainNote),
                        ),
                        createToggleRow(
                            "禁用闲置窗口池预热",
                            "阻止隐藏聊天池、空白备用窗及扩展窗口预先创建，改为按需创建。",
                            mc.windowPool,
                            v => void applyJsPatch({
                                main: { windowPool: v },
                            }, mainNote),
                        ),
                        createToggleRow(
                            "禁用 ExApp 静默预热",
                            "拦截频道、腾讯文档与桌面宠物扩展子进程的后台预启动。",
                            mc.exPreheat,
                            v => void applyJsPatch({
                                main: { exPreheat: v },
                            }, mainNote),
                        ),
                        createToggleRow(
                            "回收闲置 ExApp 进程树",
                            "经 Win32 EnumWindows 校验无可见或最小化窗口超时后终止残留子进程。",
                            mc.exIdleReap,
                            v => void applyJsPatch({
                                main: { exIdleReap: v },
                            }, mainNote),
                        ),
                        createToggleRow(
                            "主进程空闲 V8 垃圾回收",
                            "窗口失焦及周期空闲时触发低频主进程 GC。",
                            mc.mainIdleGc,
                            v => void applyJsPatch({
                                main: { mainIdleGc: v },
                            }, mainNote),
                        ),
                        createToggleRow(
                            "拦截主进程 Beacon / Aegis 遥测",
                            "短路主进程统计上报定时器与日志负载构建。",
                            mc.telemetry,
                            v => void applyJsPatch({
                                main: { telemetry: v },
                            }, mainNote),
                        ),
                        createToggleRow(
                            "主进程 DI 容器单实例缓存",
                            "为 node-plugin.background 依赖注入容器启用 O(1) 常驻实例缓存。",
                            mc.diCache,
                            v => void applyJsPatch({
                                main: { diCache: v },
                            }, mainNote),
                        ),
                        createToggleRow(
                            "主进程 JS 日志短路",
                            "在参数序列化前丢弃已禁用的 info/debug/verbose 日志调用。",
                            mc.loggerShortCircuit,
                            v => void applyJsPatch({
                                main: { loggerShortCircuit: v },
                            }, mainNote),
                        ),
                    ]),
                );

                const rc = jsCfg.renderer;
                const rendererNote = "渲染进程脚本配置已保存；重新加载或新开窗口后生效。";
                nodes.push(
                    createGroup("渲染与交互管线（Renderer）", [
                        createToggleRow(
                            "虚拟列表滚动与合成滑块",
                            "合并布局测量、跳过同步 scrollTop 强制重排并经由 transform 更新滑块。",
                            rc.vlistScroll,
                            v => void applyJsPatch({
                                renderer: { vlistScroll: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "样式隔离与毒性选择器作用域",
                            "注入安全 contain: style 并将全局 :has() / [style*=] 规则收敛至局部作用域。",
                            rc.cssContainment,
                            v => void applyJsPatch({
                                renderer: { cssContainment: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "表情面板按需渲染与事件委托",
                            "延迟挂载非激活分页、复用单悬浮提示并按视口惰性加载图片。",
                            rc.emojiPanel,
                            v => void applyJsPatch({
                                renderer: { emojiPanel: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "Qute 渲染引擎惰性绑定与片段挂载",
                            "延迟原型方法绑定、缓存事件键解析并以 DocumentFragment 挂载节点。",
                            rc.quteEngine,
                            v => void applyJsPatch({
                                renderer: { quteEngine: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "Vue Options-API 惰性求值",
                            "延迟绑定组件方法与计算属性并直接记忆化 @LazyInject 单例属性。",
                            rc.vueLazyInject,
                            v => void applyJsPatch({
                                renderer: { vueLazyInject: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "Vue @Inject / @Provide 链扁平化",
                            "消除组件挂载期 O(N²) 代理展开并惰性实例化响应式提供引用。",
                            rc.flatVueInject,
                            v => void applyJsPatch({
                                renderer: { flatVueInject: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "无障碍指令批处理与焦点委托",
                            "将深度监听收敛至 deep: 2、按帧合并列表刷新并全局委托焦点样式。",
                            rc.barrierFree,
                            v => void applyJsPatch({
                                renderer: { barrierFree: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "外部 SVG 图标精灵内联",
                            "预拦截本地图标 <use> 引用至共享内联 <defs>，消除独立外部 SVG 文档。",
                            rc.svgSpriteInline,
                            v => void applyJsPatch({
                                renderer: { svgSpriteInline: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "最近联系人列表与预加载治理",
                            "记忆化列表切片与摘要键，推迟 AI 助手与 Markdown WASM 预加载。",
                            rc.recentContact,
                            v => void applyJsPatch({
                                renderer: { recentContact: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "消息项、Ark 与视口检测快速路径",
                            "短路常规消息代理展开，缓存荣誉徽章键与滚动容器查询。",
                            rc.msgItem,
                            v => void applyJsPatch({
                                renderer: { msgItem: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "限制会话消息内存缓存上限",
                            "约束 ChatStore 驻留内存的最近会话数量。",
                            rc.chatCacheCap,
                            v => void applyJsPatch({
                                renderer: { chatCacheCap: v },
                            }, rendererNote),
                        ),
                        createNumberRow(
                            "会话缓存保留上限（个）",
                            "超出此数量的旧会话缓存条目将被按 LRU 顺序淘汰（1~30）。",
                            rc.chatCacheMaxChats,
                            { min: 1, max: 30, step: 1 },
                            v => void applyJsPatch({
                                renderer: { chatCacheMaxChats: v },
                            }, rendererNote),
                            !rc.chatCacheCap,
                        ),
                        createToggleRow(
                            "头像已解码 URL 缓存",
                            "避免虚拟列表回收复用时重复构造 Image 管线与 URL 规范化。",
                            rc.avatarCache,
                            v => void applyJsPatch({
                                renderer: { avatarCache: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "无 dayjs 快速日期格式化",
                            "以本地零点整数运算与分钟桶缓存替代 dayjs 实例化开销。",
                            rc.fastDateFormat,
                            v => void applyJsPatch({
                                renderer: { fastDateFormat: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "文本识别复合正则缓存",
                            "按模式签名缓存 recognizeText 动态编译的全局正则表达式。",
                            rc.recognizeTextCache,
                            v => void applyJsPatch({
                                renderer: { recognizeTextCache: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "贴纸解密 LRU 与 V8 SIMD Base64",
                            "缓存已解密贴纸数据并启用 V8 原生 Uint8Array Base64 编解码。",
                            rc.stickerDecryptCache,
                            v => void applyJsPatch({
                                renderer: { stickerDecryptCache: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "QQFaceStore 字典与正则记忆化",
                            "缓存静态表情映射表与复合正则，随表情字典更新自动失效。",
                            rc.qqFaceCache,
                            v => void applyJsPatch({
                                renderer: { qqFaceCache: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "辅助窗口泄漏修复与资料卡自动关闭",
                            "以 WeakMap 修复辅助窗口样式表泄漏，并在超时后关闭隐藏资料卡窗口。",
                            rc.windowLeaks,
                            v => void applyJsPatch({
                                renderer: { windowLeaks: v },
                            }, rendererNote),
                        ),
                        createNumberRow(
                            "悬浮资料卡闲置关闭延迟（s）",
                            "独立迷你资料卡隐藏后等待关闭的秒数（10~600）。",
                            rc.miniProfileIdleCloseSec,
                            { min: 10, max: 600, step: 5 },
                            v => void applyJsPatch({
                                renderer: { miniProfileIdleCloseSec: v },
                            }, rendererNote),
                            !rc.windowLeaks,
                        ),
                        createToggleRow(
                            "频道 WebView 按需挂载与闲置卸载",
                            "延迟创建隐藏的 GuildMainWebview 进程，离开频道页超时后自动卸载。",
                            rc.guildWebviewDefer,
                            v => void applyJsPatch({
                                renderer: { guildWebviewDefer: v },
                            }, rendererNote),
                        ),
                        createNumberRow(
                            "频道 WebView 闲置卸载延迟（s）",
                            "切离频道页后自动释放 WebView 渲染进程的等待秒数（10~600）。",
                            rc.guildIdleUnloadSec,
                            { min: 10, max: 600, step: 5 },
                            v => void applyJsPatch({
                                renderer: { guildIdleUnloadSec: v },
                            }, rendererNote),
                            !rc.guildWebviewDefer,
                        ),
                        createToggleRow(
                            "渲染进程空闲 GC",
                            "在页面隐藏或用户静默期通过 requestIdleCallback 触发低频垃圾回收。",
                            rc.idleGc,
                            v => void applyJsPatch({
                                renderer: { idleGc: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "拦截渲染进程埋点与遥测",
                            "短路 v-dt-el 指令、Beacon Web SDK 与 Datong 统计上报。",
                            rc.telemetry,
                            v => void applyJsPatch({
                                renderer: { telemetry: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "渲染进程 DI 单例缓存",
                            "为 qq-container 与 @ReactiveModule 存储启用 O(1) 常驻实例缓存。",
                            rc.diCache,
                            v => void applyJsPatch({
                                renderer: { diCache: v },
                            }, rendererNote),
                        ),
                        createToggleRow(
                            "渲染进程 JS 日志短路",
                            "在格式化与 IPC 派发前拦截已禁用的低级别日志。",
                            rc.loggerShortCircuit,
                            v => void applyJsPatch({
                                renderer: { loggerShortCircuit: v },
                            }, rendererNote),
                        ),
                    ]),
                );

                const resetNativeBtn = createButton("重置原生配置", async () => {
                    try {
                        nativeCfg = await cloverOptimizeApi.resetNativeConfig();
                        noticeText = "原生模块配置已恢复默认值；重启进程后生效。";
                        noticeTone = "warn";
                        ui.toast("已重置原生配置。", "success");
                        if (!disposed) renderContent();
                    }
                    catch (err) {
                        ui.toast(`重置失败：${String(err)}`, "error");
                    }
                }, { disabled: !nativeCfg });

                const resetJsBtn = createButton("重置脚本配置", async () => {
                    try {
                        jsCfg = normalizeJsConfig(await cloverOptimizeApi.resetJsConfig());
                        persistRendererCache(jsCfg);
                        noticeText = "脚本配置已恢复默认值；重载窗口或重启进程后生效。";
                        noticeTone = "warn";
                        ui.toast("已重置脚本配置。", "success");
                        if (!disposed) renderContent();
                    }
                    catch (err) {
                        ui.toast(`重置失败：${String(err)}`, "error");
                    }
                });

                nodes.push(
                    createGroup("配置维护", [
                        createRow({
                            title: "恢复默认配置",
                            tip: "分别将原生 C++ 配置或主/渲染脚本配置重置为出厂默认值。",
                            tail: [resetNativeBtn, resetJsBtn],
                        }),
                    ]),
                );

                container.replaceChildren(...nodes);
            }

            renderContent();

            const unsubscribe = await cloverOptimizeApi.subscribeJsConfig((nextCfg) => {
                jsCfg = normalizeJsConfig(nextCfg);
                persistRendererCache(jsCfg);
                if (!disposed) {
                    renderContent();
                }
            }).catch(() => () => {});

            return () => {
                disposed = true;
                try {
                    unsubscribe();
                }
                catch {}
            };
        },
    });
}
