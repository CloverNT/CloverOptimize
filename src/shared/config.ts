import type { DeepPartial } from "./types";

export interface MainJsConfig {
    chromiumSwitches: boolean;
    windowPool: boolean;
    exPreheat: boolean;
    exIdleReap: boolean;
    telemetry: boolean;
    mainIdleGc: boolean;
    diCache: boolean;
    loggerShortCircuit: boolean;
}

export interface RendererJsConfig {
    vlistScroll: boolean;
    cssContainment: boolean;
    emojiPanel: boolean;
    quteEngine: boolean;
    vueLazyInject: boolean;
    flatVueInject: boolean;
    barrierFree: boolean;
    svgSpriteInline: boolean;
    recentContact: boolean;
    msgItem: boolean;
    chatCacheCap: boolean;
    chatCacheMaxChats: number;
    avatarCache: boolean;
    fastDateFormat: boolean;
    recognizeTextCache: boolean;
    stickerDecryptCache: boolean;
    qqFaceCache: boolean;
    windowLeaks: boolean;
    miniProfileIdleCloseSec: number;
    idleGc: boolean;
    guildWebviewDefer: boolean;
    guildIdleUnloadSec: number;
    telemetry: boolean;
    diCache: boolean;
    loggerShortCircuit: boolean;
}

export interface JsOptimizeConfig {
    main: MainJsConfig;
    renderer: RendererJsConfig;
}

export const DEFAULT_JS_CONFIG: JsOptimizeConfig = {
    main: {
        chromiumSwitches: true,
        windowPool: true,
        exPreheat: true,
        exIdleReap: true,
        telemetry: true,
        mainIdleGc: true,
        diCache: true,
        loggerShortCircuit: true,
    },
    renderer: {
        vlistScroll: true,
        cssContainment: true,
        emojiPanel: true,
        quteEngine: true,
        vueLazyInject: true,
        flatVueInject: true,
        barrierFree: true,
        svgSpriteInline: true,
        recentContact: true,
        msgItem: true,
        chatCacheCap: true,
        chatCacheMaxChats: 4,
        avatarCache: true,
        fastDateFormat: true,
        recognizeTextCache: true,
        stickerDecryptCache: true,
        qqFaceCache: true,
        windowLeaks: true,
        miniProfileIdleCloseSec: 60,
        idleGc: true,
        guildWebviewDefer: true,
        guildIdleUnloadSec: 45,
        telemetry: true,
        diCache: true,
        loggerShortCircuit: true,
    },
};

function readBool(src: Record<string, unknown> | undefined, key: string, fallback: boolean): boolean {
    if (!src || !(key in src)) return fallback;
    return typeof src[key] === "boolean"
        ? src[key]
        : fallback;
}

function readClampedInt(
    src: Record<string, unknown> | undefined,
    key: string,
    fallback: number,
    min: number,
    max: number,
): number {
    if (!src || !(key in src)) return fallback;
    const raw = Number(src[key]);
    if (!Number.isFinite(raw)) return fallback;
    return Math.min(max, Math.max(min, Math.round(raw)));
}

function asRecord(value: unknown): Record<string, unknown> | undefined {
    return value && typeof value === "object" && !Array.isArray(value)
        ? (value as Record<string, unknown>)
        : undefined;
}

export function normalizeJsConfig(
    input?: DeepPartial<JsOptimizeConfig> | Record<string, unknown> | null,
    base: JsOptimizeConfig = DEFAULT_JS_CONFIG,
): JsOptimizeConfig {
    const root = asRecord(input);
    const rawMain = asRecord(root?.main);
    const rawRenderer = asRecord(root?.renderer);

    return {
        main: {
            chromiumSwitches: readBool(rawMain, "chromiumSwitches", base.main.chromiumSwitches),
            windowPool: readBool(rawMain, "windowPool", base.main.windowPool),
            exPreheat: readBool(rawMain, "exPreheat", base.main.exPreheat),
            exIdleReap: readBool(rawMain, "exIdleReap", base.main.exIdleReap),
            telemetry: readBool(rawMain, "telemetry", base.main.telemetry),
            mainIdleGc: readBool(rawMain, "mainIdleGc", base.main.mainIdleGc),
            diCache: readBool(rawMain, "diCache", base.main.diCache),
            loggerShortCircuit: readBool(rawMain, "loggerShortCircuit", base.main.loggerShortCircuit),
        },
        renderer: {
            vlistScroll: readBool(rawRenderer, "vlistScroll", base.renderer.vlistScroll),
            cssContainment: readBool(rawRenderer, "cssContainment", base.renderer.cssContainment),
            emojiPanel: readBool(rawRenderer, "emojiPanel", base.renderer.emojiPanel),
            quteEngine: readBool(rawRenderer, "quteEngine", base.renderer.quteEngine),
            vueLazyInject: readBool(rawRenderer, "vueLazyInject", base.renderer.vueLazyInject),
            flatVueInject: readBool(rawRenderer, "flatVueInject", base.renderer.flatVueInject),
            barrierFree: readBool(rawRenderer, "barrierFree", base.renderer.barrierFree),
            svgSpriteInline: readBool(rawRenderer, "svgSpriteInline", base.renderer.svgSpriteInline),
            recentContact: readBool(rawRenderer, "recentContact", base.renderer.recentContact),
            msgItem: readBool(rawRenderer, "msgItem", base.renderer.msgItem),
            chatCacheCap: readBool(rawRenderer, "chatCacheCap", base.renderer.chatCacheCap),
            chatCacheMaxChats: readClampedInt(rawRenderer, "chatCacheMaxChats", base.renderer.chatCacheMaxChats, 1, 30),
            avatarCache: readBool(rawRenderer, "avatarCache", base.renderer.avatarCache),
            fastDateFormat: readBool(rawRenderer, "fastDateFormat", base.renderer.fastDateFormat),
            recognizeTextCache: readBool(rawRenderer, "recognizeTextCache", base.renderer.recognizeTextCache),
            stickerDecryptCache: readBool(rawRenderer, "stickerDecryptCache", base.renderer.stickerDecryptCache),
            qqFaceCache: readBool(rawRenderer, "qqFaceCache", base.renderer.qqFaceCache),
            windowLeaks: readBool(rawRenderer, "windowLeaks", base.renderer.windowLeaks),
            miniProfileIdleCloseSec: readClampedInt(
                rawRenderer,
                "miniProfileIdleCloseSec",
                base.renderer.miniProfileIdleCloseSec,
                10,
                600,
            ),
            idleGc: readBool(rawRenderer, "idleGc", base.renderer.idleGc),
            guildWebviewDefer: readBool(rawRenderer, "guildWebviewDefer", base.renderer.guildWebviewDefer),
            guildIdleUnloadSec: readClampedInt(
                rawRenderer,
                "guildIdleUnloadSec",
                base.renderer.guildIdleUnloadSec,
                10,
                600,
            ),
            telemetry: readBool(rawRenderer, "telemetry", base.renderer.telemetry),
            diCache: readBool(rawRenderer, "diCache", base.renderer.diCache),
            loggerShortCircuit: readBool(rawRenderer, "loggerShortCircuit", base.renderer.loggerShortCircuit),
        },
    };
}
