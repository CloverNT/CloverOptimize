import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const WEEKDAYS_ZH = [
    "星期日",
    "星期一",
    "星期二",
    "星期三",
    "星期四",
    "星期五",
    "星期六",
] as const;
const PAD2: string[] = Array.from({ length: 60 }, (_, i) => (i < 10
    ? `0${i}`
    : String(i)));

const MAX_DATE_CACHE = 1024;
const msglistCache = new Map<number, string>();
const dateCache = new Map<number, string>();

let cachedDayEndMs = 0;
let cachedTodayStartMs = 0;
let cachedYesterdayStartMs = 0;
let cachedYear = 0;

function ensureDayBoundaries(nowMs: number): void {
    if (nowMs < cachedDayEndMs && nowMs >= cachedTodayStartMs) {
        return;
    }
    const now = new Date(nowMs);
    cachedYear = now.getFullYear();
    const todayStart = new Date(cachedYear, now.getMonth(), now.getDate()).getTime();
    cachedTodayStartMs = todayStart;
    cachedYesterdayStartMs = todayStart - 86_400_000;
    cachedDayEndMs = new Date(cachedYear, now.getMonth(), now.getDate() + 1).getTime();
    msglistCache.clear();
    dateCache.clear();
}

export function normalizeTimestampMs(raw: unknown): number {
    if (raw === null || raw === undefined || raw === "" || raw === 0 || raw === "0") {
        return 0;
    }
    const t = typeof raw;
    if (t === "number") {
        const num = raw as number;
        if (!Number.isFinite(num) || num <= 0) return 0;
        if (num >= 1e12 && num < 1e13) return num;
        if (num >= 1e9 && num < 1e10) return num * 1000;
        if (num >= 1e15 && num < 1e16) return Math.floor(num / 1000);
        const s = String(num);
        return s.length === 13
            ? num
            : s.length === 10
                ? num * 1000
                : s.length === 16
                    ? Number(s.slice(0, 13))
                    : 0;
    }
    if (t === "string") {
        const s = raw as string;
        const len = s.length;
        if (len === 13) return Number(s) || 0;
        if (len === 10) return (Number(s) || 0) * 1000;
        if (len === 16) return Number(s.slice(0, 13)) || 0;
        return 0;
    }
    if (raw instanceof Date) {
        const ms = raw.getTime();
        return Number.isFinite(ms)
            ? ms
            : 0;
    }
    return -1;
}

export function formatDateFast(ms: number, withTime: boolean, isMsglist: boolean, nowMs = Date.now()): string {
    ensureDayBoundaries(nowMs);
    const sixDaysAgoMs = nowMs - 6 * 86_400_000;
    const minuteBucket = Math.floor(ms / 60_000);
    const nearEdge = ms > sixDaysAgoMs - 120_000 && ms < sixDaysAgoMs + 120_000;
    const cache = isMsglist ? msglistCache : dateCache;
    const cacheKey = nearEdge
        ? 0
        : minuteBucket * 2 + (withTime ? 1 : 0);

    if (cacheKey !== 0) {
        const hit = cache.get(cacheKey);
        if (hit !== undefined) {
            return hit;
        }
    }

    const dt = new Date(ms);
    const hhmm = `${PAD2[dt.getHours()]}:${PAD2[dt.getMinutes()]}`;
    let out: string;

    if (ms >= cachedTodayStartMs && ms < cachedDayEndMs) {
        out = hhmm;
    }
    else if (ms >= cachedYesterdayStartMs && ms < cachedTodayStartMs) {
        out = isMsglist
            ? `昨天${hhmm}`
            : withTime
                ? `昨天 ${hhmm}`
                : "昨天";
    }
    else if (ms > sixDaysAgoMs && ms < nowMs) {
        const wd = WEEKDAYS_ZH[dt.getDay()];
        out = withTime
            ? `${wd} ${hhmm}`
            : wd;
    }
    else {
        const y = dt.getFullYear();
        const mm = PAD2[dt.getMonth() + 1];
        const dd = PAD2[dt.getDate()];
        const base = isMsglist && y === cachedYear
            ? `${mm}/${dd}`
            : `${y}/${mm}/${dd}`;
        out = withTime
            ? `${base} ${hhmm}`
            : base;
    }

    if (cacheKey !== 0) {
        if (cache.size >= MAX_DATE_CACHE) {
            cache.clear();
        }
        cache.set(cacheKey, out);
    }
    return out;
}

export function installFastDateFormat(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const modeByOrig = new WeakMap<(...args: any[]) => any, boolean | null>();

    function classifyDateFn(orig: (...args: any[]) => any): boolean | null {
        const cached = modeByOrig.get(orig);
        if (cached !== undefined) {
            return cached;
        }
        let detected: boolean | null = null;
        try {
            const now = Date.now();
            ensureDayBoundaries(now);
            const probeTs = cachedYesterdayStartMs + 12 * 3_600_000;
            const sample = orig(probeTs, true);
            if (typeof sample === "string") {
                if (sample.startsWith("昨天 ")) {
                    detected = false;
                }
                else if (sample.startsWith("昨天")) {
                    detected = true;
                }
            }
        }
        catch {}
        modeByOrig.set(orig, detected);
        return detected;
    }

    return [
        batcher.inline(
            {
                label: "date.formatDateUnified",
                script: SCRIPT_GLOB.QQ_UTILS,
                arity: 1,
                callsMethods: ["includes", "format"],
                hasNumbers: [0],
                policy: "all",
            },
            (orig, raw, withTime = true) => {
                const isMsglist = classifyDateFn(orig);
                if (isMsglist === null) {
                    return orig(raw, withTime);
                }
                const ms = normalizeTimestampMs(raw);
                if (ms === 0) {
                    stats.fastDateHits++;
                    return "";
                }
                if (ms < 0) {
                    return orig(raw, withTime);
                }
                stats.fastDateHits++;
                return formatDateFast(ms, Boolean(withTime), isMsglist, Date.now());
            },
            { watchFutureScripts: true },
        ),
    ];
}
