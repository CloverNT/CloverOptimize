#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <CloverNT/API/Plugin/Plugin.hpp>

#include "CloverOptimize/Core/Config.hpp"
#include "CloverOptimize/Core/ModuleBase.hpp"
#include "CloverOptimize/Fge/FgeBitstreamMath.hpp"

namespace CloverOptimize::Fge {

struct FgeBitstreamStats {
    bool          attached{false};
    bool          readBitsHooked{false};
    bool          readVbrHooked{false};
    bool          refillHooked{false};
    bool          inlineFastRefill{false};
    std::uint64_t readBitsCalls{0};
    std::uint64_t readVbrCalls{0};
    std::uint64_t refillCalls{0};
    std::string   detail;
};

class FgeBitstreamOptimizer final : public Core::IOptimizationModule {
public:
    FgeBitstreamOptimizer()           = default;
    ~FgeBitstreamOptimizer() override = default;

    [[nodiscard]] auto name() const noexcept -> std::string_view override {
        return "FgeBitstream";
    }

    [[nodiscard]] auto description() const noexcept -> std::string_view override {
        return "FGESDK 位流读取器快速路径替换";
    }

    [[nodiscard]] auto initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                  const Core::OptimizeConfig&                    cfg,
                                  const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
            -> CloverNT::Expected<void> override;

    void onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                        const CloverNT::Event::DllLoadInfo&    info) override;

    [[nodiscard]] auto status() const -> Core::OptimizationStatus override;

    [[nodiscard]] auto fgeStats() const -> FgeBitstreamStats;

private:
    using ResourceHandle = std::shared_ptr<void>;

    template <class T>
    static auto hold(T&& resource) -> ResourceHandle {
        return std::make_shared<std::decay_t<T>>(std::forward<T>(resource));
    }

    auto attachToWrapper(const CloverNT::Plugin::PluginContext& ctx,
                         std::uintptr_t                         moduleBase,
                         std::size_t                            moduleSize,
                         std::string_view                       moduleName) -> bool;

    mutable std::mutex                      mMutex;
    Core::OptimizeConfig                    mConfig{};
    std::weak_ptr<CloverNT::Plugin::Plugin> mOwner;
    std::atomic<bool>                       mAttached{false};
    std::string                             mDetail;
    std::vector<ResourceHandle>             mResources;
};

}
