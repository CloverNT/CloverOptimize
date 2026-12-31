import { mkdirSync, rmSync } from "node:fs";
import { defineConfig } from "tsup";

const outDir = "dist/CloverOptimize";

const runtimeExternals: (string | RegExp)[] = [
    "electron",
    "@clovernt/sdk",
    /^@clovernt\/sdk\//,
    /^clover:/,
];

mkdirSync(outDir, { recursive: true });
for (const stale of ["main.js", "renderer.js"]) {
    rmSync(`${outDir}/${stale}`, { recursive: true, force: true });
}

export default defineConfig([
    {
        entry: { main: "src/main.ts" },
        format: ["esm"],
        platform: "node",
        target: "node22",
        external: runtimeExternals,
        outDir,
        outExtension: () => ({ js: ".js" }),
        minify: false,
        clean: false,
    },
    {
        entry: { renderer: "src/renderer.ts" },
        format: ["esm"],
        platform: "browser",
        target: "es2022",
        external: runtimeExternals,
        outDir,
        outExtension: () => ({ js: ".js" }),
        minify: false,
        clean: false,
    },
]);
