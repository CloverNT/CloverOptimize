import type { HookHandleLike, JsHookBatcher, RendererJsStats } from "../../../shared";
import { SCRIPT_GLOB } from "../../../shared";

const MAX_STR_CACHE = 256;
const MAX_SIG_CACHE = 128;
const hasOwn = Object.prototype.hasOwnProperty;

function identity<T>(x: T): T {
    return x;
}

export function installRecognizeTextCache(
    batcher: JsHookBatcher,
    stats: RendererJsStats,
): HookHandleLike[] {
    const strRegexCache = new Map<string, RegExp>();
    const objRegexCache = new WeakMap<object, RegExp>();
    const sigRegexCache = new Map<string, RegExp>();
    const regexIds = new WeakMap<RegExp, number>();
    const activeRegexes = new Set<RegExp>();
    let nextRegexId = 1;

    function getRegexId(re: RegExp): number {
        let id = regexIds.get(re);
        if (id === undefined) {
            id = nextRegexId++;
            regexIds.set(re, id);
        }
        return id;
    }

    function compilePatternObject(patObj: Record<string, unknown>): RegExp {
        let cached = objRegexCache.get(patObj);
        if (cached !== undefined) {
            stats.recognizeTextCacheHits++;
            return cached;
        }

        let sig = "";
        const parts: string[] = [];
        for (const k in patObj) {
            if (!hasOwn.call(patObj, k)) continue;
            const v = patObj[k];
            if (v instanceof RegExp) {
                sig += `${k}:R${getRegexId(v)}\0`;
            }
            else {
                sig += `${k}:S${String(v)}\0`;
            }
            parts.push(k);
        }
        cached = sigRegexCache.get(sig);
        if (cached !== undefined) {
            objRegexCache.set(patObj, cached);
            stats.recognizeTextCacheHits++;
            return cached;
        }

        let combined = "";
        for (let i = 0; i < parts.length; i++) {
            const k = parts[i];
            const v = patObj[k];
            const body = v instanceof RegExp
                ? v.source
                : String(v);
            if (i > 0) combined += "|";
            combined += `(?<${k}>${body})`;
        }
        const compiled = new RegExp(combined, "g");
        if (sigRegexCache.size >= MAX_SIG_CACHE) {
            sigRegexCache.clear();
        }
        sigRegexCache.set(sig, compiled);
        objRegexCache.set(patObj, compiled);
        return compiled;
    }

    function getCompiledRegex(pattern: unknown): RegExp | null {
        if (pattern instanceof RegExp) {
            return pattern;
        }
        if (typeof pattern === "string") {
            let re = strRegexCache.get(pattern);
            if (re !== undefined) {
                stats.recognizeTextCacheHits++;
                return re;
            }
            re = new RegExp(pattern, "g");
            if (strRegexCache.size >= MAX_STR_CACHE) {
                strRegexCache.clear();
            }
            strRegexCache.set(pattern, re);
            return re;
        }
        if (pattern && typeof pattern === "object") {
            return compilePatternObject(pattern as Record<string, unknown>);
        }
        return null;
    }

    return [
        batcher.inline(
            {
                label: "utils.recognizeText",
                script: SCRIPT_GLOB.QQ_UTILS,
                arity: 2,
                hasStrings: ["normal", "special"],
                callsMethods: ["exec", "substring", "push"],
                policy: "all",
            },
            (orig, input, pattern, mapper) => {
                if (typeof input !== "string") {
                    return orig(input, pattern, mapper);
                }
                if (input.length === 0) {
                    return [];
                }
                let re = getCompiledRegex(pattern);
                if (!re) {
                    return orig(input, pattern, mapper);
                }
                const mapFn = typeof mapper === "function"
                    ? mapper
                    : identity;

                const isCallerOwned = pattern instanceof RegExp;
                let borrowed = false;
                if (!isCallerOwned) {
                    if (activeRegexes.has(re)) {
                        re = new RegExp(re.source, re.flags);
                    }
                    else {
                        activeRegexes.add(re);
                        borrowed = true;
                        re.lastIndex = 0;
                    }
                }

                const out: unknown[] = [];
                try {
                    let cursor = 0;
                    let match = re.exec(input);
                    while (match !== null) {
                        const idx = match.index;
                        const matchedText = match[0];
                        if (idx > cursor) {
                            out.push(mapFn({
                                type: "normal",
                                text: input.substring(cursor, idx),
                            }));
                        }
                        cursor = idx + matchedText.length;
                        const groups = match.groups;
                        if (groups) {
                            for (const gKey in groups) {
                                const gVal = groups[gKey];
                                if (gVal) {
                                    out.push(mapFn({ type: gKey, text: gVal, matchIndex: idx }));
                                    break;
                                }
                            }
                        }
                        else {
                            out.push(mapFn({ type: "special", text: matchedText }));
                        }
                        if (matchedText.length === 0) {
                            re.lastIndex++;
                        }
                        match = re.exec(input);
                    }
                    if (cursor < input.length) {
                        out.push(mapFn({
                            type: "normal",
                            text: input.substring(cursor),
                        }));
                    }
                }
                finally {
                    if (borrowed) {
                        re.lastIndex = 0;
                        activeRegexes.delete(re);
                    }
                }
                return out;
            },
            { watchFutureScripts: true },
        ),
    ];
}
