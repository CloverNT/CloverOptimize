# CloverOptimize

面向 QQNT 运行时的 CloverCore 混合型性能与内存治理模块。采用 C++23 原生模块与 TypeScript 严格模式脚本分层实现，严格依赖 CloverCore 公开接口，零 CloverLoader 直接导入。

## 系统架构

### 原生模块（`native/`）

| 模块 | 目标对象 | 核心操作 |
| --- | --- | --- |
| `WrapperAllocator` | `wrapper.node` | 替换 C++ 运算符与 C 运行时基础堆为 Microsoft mimalloc v3.7.3；按需提交并周期去提交空闲页 |
| `SqliteOptimizer` | `wrapper.node` | 接管 SQLite 打开与执行路径；修复多实例 `SQLITE_BUSY` 崩溃；配置 WAL、`SYNCHRONOUS=NORMAL` 与页缓存配额 |
| `VipsCache` | `libvips` / `libglib-2.0` | 限制图像解码缓存内存、操作数、文件描述符与并发线程；收敛 GLib 空闲线程池 |
| `LoggerThrottle` | `wrapper.node` | 在序列化与 IPC 派发前短路低级别 `xlogger` 调用；跳过冗余群成员字符串格式化 |
| `QqntEnvCache` | `QQNT.dll` | 缓存高频 `getenv("V8_THREAD_CHECK")` 查询 |
| `ShiplyPoll` | `shiply-pcqq.node` / `shiply.dll` | 拉长轮询休眠时间片；限制 `ResHubOperationQueue` 工作线程数 |
| `FgeBitstream` | `wrapper.node` | 以内联快速路径替换高频位流解码函数 |
| `OilpanPoolDecommit` | `QQNT.dll` / `CloverOptimizeRenderer.dll` | 恢复 Windows V8 Oilpan 空闲页面 `MEM_DECOMMIT`；严格保持引擎 B 禁用 |

### 脚本模块（`src/`）

- **主进程（`src/main/`）**：注入 Chromium 内存预算命令行参数；禁用闲置窗口池与 ExApp 静默预热；基于 Win32 `EnumWindows` 回收无可见窗口的残留 ExApp 进程树；短路主进程 Beacon / Aegis 遥测；调度主进程空闲 V8 GC。
- **渲染进程（`src/renderer/`）**：优化虚拟列表滚动与 `transform` 合成滑块；注入 `contain: style` 并收敛全局毒性 CSS 选择器；按需挂载表情分页与频道 `<webview>`；预拦截外部 SVG `<use>` 至共享内联 `<defs>`；启用 Qute / Vue Options-API 惰性求值、无障碍事件委托、头像/日期/正则/贴纸缓存与辅助窗口泄漏修复。
- **跨版本挂钩规范**：禁止硬编码 webpack chunk 编号与混淆短标识符；通过语义特征与脚本路径守卫实现跨版本匹配。
- **设置面板**：通过 `ui.registerSettingsPage` 注册 `CloverOptimize` 配置页，提供运行时遥测、工作集修剪与全量原生/脚本参数调整。

## 目录布局

```text
CloverOptimize/
├── CMakeLists.txt
├── clover.json.in
├── package.json
├── tsconfig.json
├── tsup.config.ts
├── eslint.config.mjs
├── cmake/                      # 模块构建辅助、依赖拉取、产物组装
├── native/
│   ├── include/CloverOptimize/ # 原生头文件
│   ├── src/                    # 8 个原生优化模块、插件入口与渲染进程独立 DLL
│   └── tests/                  # 离线 PE/ELF/Mach-O 解析与混合堆自测
├── src/
│   ├── shared/                 # 常量、类型、配置规范、批量 JsHook 调度与共享特性
│   ├── main/                   # 主进程配置存储、Bridge RPC 与主进程特性
│   └── renderer/               # Bridge 客户端、设置页 UI 与 6 领域渲染特性
└── scripts/
    └── verify-jshook-queries.mjs
```

## 构建与校验

### 1. 构建脚本产物

执行以下命令完成依赖安装、静态检查、类型校验、挂钩特征审计与 ESM 打包：

```bash
pnpm install --frozen-lockfile
pnpm run lint
pnpm run typecheck
pnpm run verify:hooks
pnpm run build
```

产物输出至 `dist/CloverOptimize/main.js` 与 `dist/CloverOptimize/renderer.js`。

### 2. 构建原生模块并执行自测

先完成脚本打包，再配置并构建原生目标，由 CMake 统一组装 `build/dist/CloverOptimize/`。

Windows（Clang-CL + Ninja）：

```powershell
cmake -S . -B build -G Ninja `
  -D CLOVER_RUNTIME_MODE=desktop `
  -D CMAKE_BUILD_TYPE=Release `
  -D CMAKE_C_COMPILER=clang-cl `
  -D CMAKE_CXX_COMPILER=clang-cl `
  -D CLOVER_OPTIMIZE_BUILD_TESTS=ON

cmake --build build
ctest --test-dir build --output-on-failure
```

Linux / macOS（Clang + Ninja）：

```bash
cmake -S . -B build -G Ninja \
  -D CLOVER_RUNTIME_MODE=desktop \
  -D CMAKE_BUILD_TYPE=Release \
  -D CMAKE_C_COMPILER=clang \
  -D CMAKE_CXX_COMPILER=clang++ \
  -D CLOVER_OPTIMIZE_BUILD_TESTS=ON

cmake --build build
ctest --test-dir build --output-on-failure
```

### 3. 跨版本挂钩审计

针对离线反编译语料或运行中 CDP 实例执行验证：

```bash
node scripts/verify-jshook-queries.mjs --corpus v1=<dir1> --corpus v2=<dir2> --live
```

## 部署

将 `build/dist/CloverOptimize/` 整体复制至 CloverNT 插件目录并重启 QQNT：

- Windows：`CloverOptimize.dll`、`CloverOptimizeRenderer.dll`、`main.js`、`renderer.js`、`clover.json`
- Linux：`CloverOptimize.so`、`main.js`、`renderer.js`、`clover.json`
- macOS：`CloverOptimize.dylib`、`main.js`、`renderer.js`、`clover.json`

## 配置项

原生配置持久化于 `<config_dir>/CloverOptimize/`；脚本配置经主进程 `ConfigStore` 持久化并通过流同步至渲染进程。优先在 QQNT 设置页 `CloverOptimize` 中修改。

### 原生核心参数

| 字段 | 默认值 | 生效方式 | 说明 |
| --- | --- | --- | --- |
| `enableWrapperAllocator` | `true` | 重启进程 | 启用 `wrapper.node` mimalloc 堆替换 |
| `mimallocPurgeDelayMs` | `250` | 重启进程 | 空闲内存段去提交等待毫秒数 |
| `mimallocPurgeDecommits` | `true` | 重启进程 | 空闲回收时向操作系统归还物理页 |
| `idleTrimIntervalSec` | `45` | 热生效 | 周期堆回收与工作集修剪间隔秒数；`0` 禁用 |
| `enableSqliteOptimizer` | `true` | 重启进程 | 启用 SQLite 多实例锁修复与缓存调优 |
| `sqliteDurabilityMode` | `"wal_normal"` | 重启进程 | 事务同步模式：`wal_normal` / `strict_full` / `off` |
| `sqliteBusyTimeoutMs` | `15000` | 重启进程 | `sqlite3_busy_timeout` 等待毫秒数 |
| `enableVipsCacheLimit` | `true` | 重启进程 | 限制 libvips 缓存配额与 GLib 线程池 |
| `vipsMaxMemMb` | `16` | 重启进程 | libvips 缓存内存上限（MiB） |
| `enableLoggerThrottle` | `true` | 重启进程 | 启用 QQXlog 原生日志前置过滤 |
| `wrapperMinLogLevel` | `3` | 热生效 | 最低日志输出级别（`0` Verbose 至 `6` None） |
| `enableQqntEnvCache` | `true` | 重启进程 | 启用 `V8_THREAD_CHECK` 环境变量缓存 |
| `enableShiplyPollThrottle` | `true` | 重启进程 | 启用 Shiply 轮询节流与线程数限制 |
| `enableFgeBitstreamAccel` | `true` | 重启进程 | 启用 FGESDK 位流读取快速路径 |
| `enableOilpanPoolDecommit` | `true` | 重启进程 | 启用 Windows V8 Oilpan 页面去提交 |

## Bridge 接口

所有接口注册于 `CloverOptimize` 命名空间：

- **原生 RPC**：`status`、`runtimeInfo`、`config`、`updateConfig`、`resetConfig`、`allocatorStats`、`vipsStats`、`sqliteStats`、`loggerStats`、`envCacheStats`、`shiplyPollStats`、`fgeStats`、`oilpanStats`、`setWrapperLogLevel`、`trimMemory`、`hasVisibleWindow`
- **脚本 RPC / Stream**：`jsGetConfig`、`jsPatchConfig`、`jsResetConfig`、`jsGetMainStats`、`jsGetRuntimeSnapshot`、`js-config-changed`

## 持续集成

[build.yml](.github/workflows/build.yml) 定义三阶段 CI 流水线：

1. 运行 `js` 作业：执行 ESLint、TypeScript 检查、JsHook 静态审计、`tsup` 打包与 ESM 校验。
2. 运行 6 平台 `build` 矩阵（Windows/Linux/macOS × x64/ARM64）：下载脚本产物、构建原生模块、运行 `ctest`、校验导出/导入表并打包。
3. 推送 `v*` 标签时运行 `release` 作业：生成各平台 `.zip` 归档与 `SHA256SUMS.txt` 并发布 GitHub Release。
