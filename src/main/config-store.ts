import type { CloverContext } from "@clovernt/sdk";
import type { DeepPartial, JsOptimizeConfig } from "../shared";
import {
    DEFAULT_JS_CONFIG,
    JS_BRIDGE_RPC,
    JS_BRIDGE_STREAM,
    normalizeJsConfig,
} from "../shared";

export type JsConfigListener = (next: JsOptimizeConfig, prev: JsOptimizeConfig) => void;

export class MainConfigStore {
    private readonly rawCfg: ReturnType<CloverContext["config"]>;
    private current: JsOptimizeConfig;
    private readonly listeners = new Set<JsConfigListener>();
    private readonly ctx: CloverContext;

    constructor(ctx: CloverContext) {
        this.ctx = ctx;
        this.rawCfg = ctx.config(DEFAULT_JS_CONFIG as unknown as Record<string, unknown>);
        this.current = normalizeJsConfig(this.rawCfg.all());
        this.rawCfg.patch(this.current as unknown as Record<string, unknown>);
        this.rawCfg.save();
        this.setupBridge();
    }

    private setupBridge(): void {
        this.ctx.bridge.createStream(JS_BRIDGE_STREAM.CONFIG_CHANGED, {
            exposure: "renderer",
            capacity: 32,
            maxBatchSize: 8,
            overflow: "coalesceLatest",
        });

        this.ctx.bridge.handle(
            JS_BRIDGE_RPC.GET_CONFIG,
            (): JsOptimizeConfig => this.get(),
            { exposure: "renderer" },
        );

        this.ctx.bridge.handle(
            JS_BRIDGE_RPC.PATCH_CONFIG,
            (partial: DeepPartial<JsOptimizeConfig>): JsOptimizeConfig => this.patch(partial),
            { exposure: "renderer" },
        );

        this.ctx.bridge.handle(
            JS_BRIDGE_RPC.RESET_CONFIG,
            (): JsOptimizeConfig => this.reset(),
            { exposure: "renderer" },
        );
    }

    get(): JsOptimizeConfig {
        return structuredClone(this.current);
    }

    patch(partial: DeepPartial<JsOptimizeConfig>): JsOptimizeConfig {
        const prev = this.current;
        const next = normalizeJsConfig(partial, prev);
        this.current = next;
        this.rawCfg.patch(next as unknown as Record<string, unknown>);
        this.rawCfg.save();
        this.notify(next, prev);
        return this.get();
    }

    reset(): JsOptimizeConfig {
        const prev = this.current;
        const next = structuredClone(DEFAULT_JS_CONFIG);
        this.current = next;
        this.rawCfg.patch(next as unknown as Record<string, unknown>);
        this.rawCfg.save();
        this.notify(next, prev);
        return this.get();
    }

    onChange(listener: JsConfigListener): () => void {
        this.listeners.add(listener);
        return () => {
            this.listeners.delete(listener);
        };
    }

    private notify(next: JsOptimizeConfig, prev: JsOptimizeConfig): void {
        try {
            this.ctx.bridge.pushStream(JS_BRIDGE_STREAM.CONFIG_CHANGED, structuredClone(next));
        }
        catch (err) {
            this.ctx.logger.warn(`Stream push failed (${JS_BRIDGE_STREAM.CONFIG_CHANGED}): ${String(err)}`);
        }

        for (const listener of this.listeners) {
            try {
                listener(structuredClone(next), structuredClone(prev));
            }
            catch (err) {
                this.ctx.logger.error(`Config listener threw: ${String(err)}`);
            }
        }
    }
}
