import { readdirSync, readFileSync, statSync } from "node:fs";
import http from "node:http";
import { extname, join, resolve } from "node:path";
import process from "node:process";

const ROOT = resolve(process.cwd());
const SRC_DIR = join(ROOT, "src");

const NUMERIC_CHUNK_RE = /\*\d+(?:\.background)?\.js\*/g;
const MINIFIED_CALLEE_RE = /\bcallee\s*:\s*["'][a-zA-Z_$]{1,2}["']/g;
const ALLOWED_SHORT_API_NAMES = new Set(["id", "el", "on", "to", "pv"]);

const SCRIPT_GLOB_VALUES = {
    "SCRIPT_GLOB.APP": "*application.asar*",
    "SCRIPT_GLOB.BACKGROUND": "*.background.js*",
    "SCRIPT_GLOB.NODE_PLUGIN_BG": "*node-plugin.background.js*",
    "SCRIPT_GLOB.VENDORS_VUE": "*vendors-vue.js*",
    "SCRIPT_GLOB.BARRIER_FREE": "*barrier-free.js*",
    "SCRIPT_GLOB.APP_ENTRY": "*app.js*",
    "SCRIPT_GLOB.QQ_UTILS": "*commonNodeModule-tencent-qq-utils.js*",
    "SCRIPT_GLOB.QQ_CONTAINER": "*commonNodeModule-tencent-qq-container.js*",
    "SCRIPT_GLOB.BASE64_JS": "*commonNodeModule-base64-js.js*",
    "SCRIPT_GLOB.KIT_INDEX": "*commonKitComponent-kit-index*",
};

function walkFiles(dir, exts) {
    const out = [];
    for (const entry of readdirSync(dir)) {
        const full = join(dir, entry);
        const st = statSync(full);
        if (st.isDirectory()) {
            out.push(...walkFiles(full, exts));
        }
        else if (exts.includes(extname(full))) {
            out.push(full);
        }
    }
    return out;
}

function findCommentsInTs(source) {
    const found = [];
    let i = 0;
    const len = source.length;
    let line = 1;
    let state = "code";
    let quote = "";
    while (i < len) {
        const ch = source[i];
        const next = i + 1 < len ? source[i + 1] : "";
        if (ch === "\n") line++;
        if (state === "code") {
            if (ch === "\"" || ch === "'" || ch === "`") {
                state = "string";
                quote = ch;
                i++;
                continue;
            }
            if (ch === "/" && next === "/") {
                found.push({ line, kind: "line" });
                while (i < len && source[i] !== "\n") i++;
                continue;
            }
            if (ch === "/" && next === "*") {
                found.push({ line, kind: "block" });
                i += 2;
                while (i + 1 < len && !(source[i] === "*" && source[i + 1] === "/")) {
                    if (source[i] === "\n") line++;
                    i++;
                }
                i += 2;
                continue;
            }
            if (ch === "/") {
                const prevNonWs = source.slice(Math.max(0, i - 24), i).trimEnd();
                const last = prevNonWs[prevNonWs.length - 1] || "";
                if ("(=,[!&|?:;{}~+-*<>".includes(last) || prevNonWs.endsWith("return") || prevNonWs.endsWith("replace")) {
                    i++;
                    let inClass = false;
                    while (i < len && source[i] !== "\n") {
                        if (source[i] === "\\") {
                            i += 2;
                            continue;
                        }
                        if (source[i] === "[") inClass = true;
                        else if (source[i] === "]") inClass = false;
                        else if (source[i] === "/" && !inClass) {
                            i++;
                            break;
                        }
                        i++;
                    }
                    continue;
                }
            }
            i++;
        }
        else {
            if (ch === "\\") {
                i += 2;
                continue;
            }
            if (ch === quote) {
                state = "code";
                quote = "";
            }
            i++;
        }
    }
    return found;
}

function decodeJsStringLiteral(raw) {
    return raw.replace(/\\(?:x([0-9a-fA-F]{2})|u([0-9a-fA-F]{4})|(["'\\ntr0]))/g, (_m, hex2, hex4, esc) => {
        if (hex2) return String.fromCharCode(Number.parseInt(hex2, 16));
        if (hex4) return String.fromCharCode(Number.parseInt(hex4, 16));
        if (esc === "n") return "\n";
        if (esc === "t") return "\t";
        if (esc === "r") return "\r";
        if (esc === "0") return "\0";
        return esc;
    });
}

function extractTargetQueriesFromFile(filePath) {
    const src = readFileSync(filePath, "utf8");
    const queries = [];
    const labelRe = /label\s*:\s*["']([^"']+)["']/g;
    let m;
    while ((m = labelRe.exec(src)) !== null) {
        const openIdx = src.lastIndexOf("{", m.index);
        if (openIdx === -1) continue;
        let depth = 0;
        let closeIdx = -1;
        let inStr = null;
        for (let i = openIdx; i < src.length; i++) {
            const ch = src[i];
            if (inStr) {
                if (ch === "\\") {
                    i++;
                    continue;
                }
                if (ch === inStr) inStr = null;
                continue;
            }
            if (ch === "\"" || ch === "'" || ch === "`") {
                inStr = ch;
                continue;
            }
            if (ch === "{") depth++;
            else if (ch === "}") {
                depth--;
                if (depth === 0) {
                    closeIdx = i;
                    break;
                }
            }
        }
        if (closeIdx === -1) continue;
        const block = src.slice(openIdx, closeIdx + 1);
        if (!/\b(?:policy|arity|minArity|maxArity|hasStrings|readsProps|writesProps|callsMethods)\s*:/.test(block)) {
            continue;
        }
        queries.push({ file: filePath, label: m[1], block });
    }
    return queries;
}

function parseQueryBlockToObject(block) {
    let expr = block;
    for (const [k, v] of Object.entries(SCRIPT_GLOB_VALUES)) {
        expr = expr.replaceAll(k, JSON.stringify(v));
    }
    expr = expr.replace(/\bcontainerScript\b/g, JSON.stringify("*application.asar*"));
    expr = expr.replace(/\bhelperScript\b/g, JSON.stringify("*commonNodeModule-tencent-qq-container.js*"));
    expr = expr.replace(/\bscriptPattern\b/g, JSON.stringify("*application.asar*"));
    try {
        const FnCtor = globalThis.Function;
        return new FnCtor(`return (${expr});`)();
    }
    catch {
        return null;
    }
}

function checkStaticHygiene(tsFiles) {
    let errors = 0;
    let totalQueries = 0;

    for (const file of tsFiles) {
        const src = readFileSync(file, "utf8");
        const rel = file.slice(ROOT.length + 1);

        const chunkHits = src.match(NUMERIC_CHUNK_RE);
        if (chunkHits) {
            console.error(`[FAIL] Hardcoded webpack chunk number in ${rel}: ${chunkHits.join(", ")}`);
            errors++;
        }

        const calleeHits = src.match(MINIFIED_CALLEE_RE);
        if (calleeHits) {
            console.error(`[FAIL] Minified detourCall callee in ${rel}: ${calleeHits.join(", ")}`);
            errors++;
        }

        const comments = findCommentsInTs(src);
        if (comments.length > 0) {
            console.error(`[FAIL] Comments remain in ${rel}: lines ${comments.map(c => c.line).join(", ")}`);
            errors++;
        }

        const queries = extractTargetQueriesFromFile(file);
        totalQueries += queries.length;
        for (const q of queries) {
            if (!/\bscript\s*:/.test(q.block)) {
                console.error(`[FAIL] Query missing script guard (${q.label}) in ${rel}`);
                errors++;
            }
            const propArrayRe = /(?:readsProps|writesProps|callsMethods)\s*:\s*\[([^\]]*)\]/g;
            let pm;
            while ((pm = propArrayRe.exec(q.block)) !== null) {
                const strRe = /["']([^"']+)["']/g;
                let sm;
                while ((sm = strRe.exec(pm[1])) !== null) {
                    const tok = sm[1];
                    if (tok.length <= 2 && !ALLOWED_SHORT_API_NAMES.has(tok)) {
                        console.error(`[FAIL] Potential minified token "${tok}" in query ${q.label} (${rel})`);
                        errors++;
                    }
                }
            }
        }
    }

    console.log(`[StaticAudit] files=${tsFiles.length} queries=${totalQueries} errors=${errors}`);
    return errors;
}

function checkStaticCorpus(corpusDir, label, tsFiles) {
    let corpusText = "";
    const jsFiles = walkFiles(corpusDir, [".js"]);
    const hasBgFiles = jsFiles.some(f => f.endsWith(".background.js"));
    for (const f of jsFiles) {
        corpusText += `\n${readFileSync(f, "utf8")}`;
    }

    let checked = 0;
    let missing = 0;
    for (const file of tsFiles) {
        const queries = extractTargetQueriesFromFile(file);
        for (const q of queries) {
            const isBg = q.block.includes("SCRIPT_GLOB.BACKGROUND") || q.block.includes("SCRIPT_GLOB.NODE_PLUGIN_BG");
            if (isBg && !hasBgFiles) {
                continue;
            }
            const strArrRe = /hasStrings\s*:\s*\[([^\]]*)\]/;
            const sm = strArrRe.exec(q.block);
            if (!sm) continue;
            checked++;
            const literalRe = /"((?:[^"\\]|\\.)*)"|'((?:[^'\\]|\\.)*)'/g;
            let lm;
            const literals = [];
            while ((lm = literalRe.exec(sm[1])) !== null) {
                const raw = lm[1] ?? lm[2] ?? "";
                literals.push(decodeJsStringLiteral(raw));
            }
            const missingLits = literals.filter(s => {
                if (s.length < 4) return false;
                if (corpusText.includes(s)) return false;
                const hexEscaped = s.replace(/[\x00-\x1f]/g, c => `\\x${c.charCodeAt(0).toString(16).padStart(2, "0")}`);
                return !corpusText.includes(hexEscaped);
            });
            if (missingLits.length > 0) {
                console.warn(`[Corpus:${label}] ${q.label} missing strings: ${JSON.stringify(missingLits)}`);
                missing++;
            }
        }
    }
    console.log(`[Corpus:${label}] files=${jsFiles.length} checked=${checked} missing=${missing}`);
    return missing;
}

function httpGetJson(url) {
    return new Promise((resolvePromise, reject) => {
        http.get(url, res => {
            let body = "";
            res.setEncoding("utf8");
            res.on("data", chunk => {
                body += chunk;
            });
            res.on("end", () => {
                try {
                    resolvePromise(JSON.parse(body));
                }
                catch (err) {
                    reject(err);
                }
            });
        }).on("error", reject);
    });
}

async function runLiveCdpCheck(tsFiles) {
    const targets = await httpGetJson("http://127.0.0.1:9222/json/list");
    const mainWin = targets.find(t => t.type === "page" && String(t.url || "").includes("#/main"));
    if (!mainWin || !mainWin.webSocketDebuggerUrl) {
        console.warn("[LiveCDP] No #/main window found on 127.0.0.1:9222");
        return 0;
    }

    const rendererQueries = [];
    for (const file of tsFiles) {
        if (file.includes("\\main\\") || file.includes("/main/")) continue;
        for (const q of extractTargetQueriesFromFile(file)) {
            const parsed = parseQueryBlockToObject(q.block);
            if (parsed) {
                rendererQueries.push(parsed);
            }
        }
    }

    const ws = new WebSocket(mainWin.webSocketDebuggerUrl);
    await new Promise((res, rej) => {
        ws.addEventListener("open", () => res());
        ws.addEventListener("error", rej);
    });

    const sendCdp = (method, params = {}) =>
        new Promise((res, rej) => {
            const id = Math.floor(Math.random() * 1e9);
            const onMsg = ev => {
                const msg = JSON.parse(String(ev.data));
                if (msg.id === id) {
                    ws.removeEventListener("message", onMsg);
                    if (msg.error) rej(new Error(msg.error.message));
                    else res(msg.result);
                }
            };
            ws.addEventListener("message", onMsg);
            ws.send(JSON.stringify({ id, method, params }));
        });

    const evalExpr = `(() => {
        const hook = window.__cloverntNativeJsHook__;
        if (!hook || typeof hook.search !== "function") return { ok: false, reason: "no native jsHook" };
        const qs = ${JSON.stringify(rendererQueries)};
        const t0 = performance.now();
        const rows = qs.map(q => {
            try {
                const hits = hook.search(q) || [];
                const scripts = [...new Set(hits.map(h => String(h.scriptName || h.script || "").split(/[\\/]/).pop()))];
                return { label: q.label, count: hits.length, scripts: scripts.slice(0, 5) };
            } catch (e) {
                return { label: q.label, count: -1, error: String(e) };
            }
        });
        return { ok: true, elapsedMs: +(performance.now() - t0).toFixed(1), rows };
    })()`;

    const res = await sendCdp("Runtime.evaluate", { expression: evalExpr, returnByValue: true });
    ws.close();

    const val = res?.result?.value;
    if (!val?.ok) {
        console.warn(`[LiveCDP] evaluation failed: ${JSON.stringify(val)}`);
        return 0;
    }

    let anomalies = 0;
    let matched = 0;
    let deferred = 0;
    for (const r of val.rows) {
        if (r.count < 0) {
            console.error(`[LiveCDP][ERR] ${r.label}: ${r.error}`);
            anomalies++;
        }
        else if (r.count === 0) {
            deferred++;
        }
        else {
            matched++;
            if (r.count > 6) {
                console.warn(`[LiveCDP][BROAD] ${r.label}: count=${r.count} scripts=${r.scripts.join(",")}`);
                anomalies++;
            }
        }
    }
    console.log(`[LiveCDP] queries=${val.rows.length} matched=${matched} lazyUnloaded=${deferred} anomalies=${anomalies} elapsed=${val.elapsedMs}ms`);
    for (const r of val.rows) {
        if (r.count === 0) {
            console.log(`  [lazy/0] ${r.label}`);
        }
        else if (r.count > 1) {
            console.log(`  [multi] ${r.label}: count=${r.count} scripts=${r.scripts.join(",")}`);
        }
    }
    return anomalies;
}

async function main() {
    const tsFiles = walkFiles(SRC_DIR, [".ts"]);
    let failures = checkStaticHygiene(tsFiles);

    const args = process.argv.slice(2);
    const corpusArgs = [];
    for (let i = 0; i < args.length; i++) {
        if (args[i] === "--corpus" && args[i + 1]) {
            const pair = args[++i];
            const eq = pair.indexOf("=");
            if (eq > 0) {
                corpusArgs.push({ label: pair.slice(0, eq), dir: pair.slice(eq + 1) });
            }
        }
    }

    for (const c of corpusArgs) {
        failures += checkStaticCorpus(c.dir, c.label, tsFiles);
    }

    if (args.includes("--live")) {
        try {
            failures += await runLiveCdpCheck(tsFiles);
        }
        catch (err) {
            console.warn(`[LiveCDP] skipped: ${String(err)}`);
        }
    }

    if (failures > 0) {
        process.exitCode = 1;
    }
}

void main();
