import type { HookHandleLike, RendererJsStats } from "../../../shared";

export function installRendererIdleGc(stats: RendererJsStats): HookHandleLike[] {
    if (typeof document === "undefined" || typeof window === "undefined") {
        return [];
    }

    const winGc = (window as unknown as { gc?: () => void }).gc;
    if (typeof winGc !== "function") {
        return [];
    }

    let hiddenGcTimer: ReturnType<typeof setTimeout> | null = null;
    let bootGcTimer: ReturnType<typeof setTimeout> | null = null;
    let bootGcIdleId: number | null = null;
    let fgIdleInterval: ReturnType<typeof setInterval> | null = null;
    let fgIdleCbId: number | null = null;
    let lastUserActivityAt = Date.now();
    let lastRendererGcAt = 0;

    const markUserActive = (): void => {
        lastUserActivityAt = Date.now();
    };

    const runRendererGcWithCooldown = (): void => {
        const now = Date.now();
        if (now - lastRendererGcAt < 60_000) return;
        lastRendererGcAt = now;
        try {
            winGc();
            stats.idleGcRuns++;
        }
        catch {}
    };

    document.addEventListener("pointerdown", markUserActive, { passive: true, capture: true });
    document.addEventListener("keydown", markUserActive, { passive: true, capture: true });

    bootGcTimer = setTimeout(() => {
        bootGcTimer = null;
        const runBootGc = (): void => {
            bootGcIdleId = null;
            runRendererGcWithCooldown();
        };
        if (typeof requestIdleCallback === "function") {
            bootGcIdleId = requestIdleCallback(runBootGc, { timeout: 5000 });
        }
        else {
            runBootGc();
        }
    }, 20_000);

    fgIdleInterval = setInterval(() => {
        if (document.hidden) return;
        const now = Date.now();
        if (now - lastUserActivityAt < 45_000 || now - lastRendererGcAt < 60_000) return;
        const runFgGc = (): void => {
            fgIdleCbId = null;
            if (document.hidden || Date.now() - lastUserActivityAt < 45_000) return;
            runRendererGcWithCooldown();
        };
        if (typeof requestIdleCallback === "function") {
            if (fgIdleCbId !== null && typeof cancelIdleCallback === "function") {
                cancelIdleCallback(fgIdleCbId);
            }
            fgIdleCbId = requestIdleCallback(runFgGc, { timeout: 5000 });
        }
        else {
            runFgGc();
        }
    }, 180_000);

    const onVisibilityChange = (): void => {
        if (hiddenGcTimer !== null) {
            clearTimeout(hiddenGcTimer);
            hiddenGcTimer = null;
        }
        if (document.hidden) {
            hiddenGcTimer = setTimeout(() => {
                hiddenGcTimer = null;
                if (!document.hidden) return;
                runRendererGcWithCooldown();
            }, 5000);
        }
        else {
            lastUserActivityAt = Date.now();
        }
    };
    document.addEventListener("visibilitychange", onVisibilityChange);

    return [
        {
            remove() {
                document.removeEventListener("visibilitychange", onVisibilityChange);
                document.removeEventListener("pointerdown", markUserActive, { capture: true });
                document.removeEventListener("keydown", markUserActive, { capture: true });
                if (hiddenGcTimer !== null) {
                    clearTimeout(hiddenGcTimer);
                    hiddenGcTimer = null;
                }
                if (bootGcTimer !== null) {
                    clearTimeout(bootGcTimer);
                    bootGcTimer = null;
                }
                if (bootGcIdleId !== null && typeof cancelIdleCallback === "function") {
                    cancelIdleCallback(bootGcIdleId);
                    bootGcIdleId = null;
                }
                if (fgIdleInterval !== null) {
                    clearInterval(fgIdleInterval);
                    fgIdleInterval = null;
                }
                if (fgIdleCbId !== null && typeof cancelIdleCallback === "function") {
                    cancelIdleCallback(fgIdleCbId);
                    fgIdleCbId = null;
                }
            },
        },
    ];
}
