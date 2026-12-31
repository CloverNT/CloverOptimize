#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "CloverOptimize/Core/ModuleBase.hpp"

namespace CloverOptimize::Oilpan {

struct OilpanPoolStats {
    bool          enabled{false};
    bool          active{false};
    bool          mainPatched{false};
    std::string   resolveStatus;
    std::uint32_t machine{0};
    std::uint64_t site0Rva{0};
    std::uint32_t freeMemoryHandlingOffset{0};
    std::uint32_t engineBGuardCount{0};
    std::uint32_t decommitFlagDefault{0};
    std::uint32_t renderersLoaded{0};
    std::uint32_t renderersPatched{0};
    std::uint32_t renderersAlreadyPatched{0};
    std::uint32_t renderersNotAffected{0};
    std::uint32_t renderersSkippedDisabled{0};
    std::uint32_t renderersFailed{0};
    std::string   detail;
};

class OilpanPoolOptimizer final : public Core::IOptimizationModule {
public:
    OilpanPoolOptimizer();
    ~OilpanPoolOptimizer() override;

    [[nodiscard]] auto name() const noexcept -> std::string_view override {
        return "OilpanPool";
    }

    [[nodiscard]] auto description() const noexcept -> std::string_view override {
        return "V8 Oilpan 页面池 VirtualFree(MEM_DECOMMIT) 回收恢复";
    }

    [[nodiscard]] auto initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                  const Core::OptimizeConfig&                    cfg,
                                  const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
            -> CloverNT::Expected<void> override;

    void onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                        const CloverNT::Event::DllLoadInfo&    info) override;

    [[nodiscard]] auto status() const -> Core::OptimizationStatus override;

    [[nodiscard]] auto oilpanStats() const -> OilpanPoolStats;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

}
