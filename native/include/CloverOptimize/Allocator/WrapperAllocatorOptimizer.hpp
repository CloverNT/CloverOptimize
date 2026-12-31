#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <CloverNT/API/Plugin/Plugin.hpp>

#include "CloverOptimize/Allocator/WrapperResolver.hpp"
#include "CloverOptimize/Core/Config.hpp"
#include "CloverOptimize/Core/ModuleBase.hpp"

namespace CloverOptimize::Allocator {

struct AllocatorHookSummary {
    bool           attached{false};
    std::uintptr_t wrapperBase{0};
    std::size_t    wrapperSize{0};
    std::size_t    cppHooksInstalled{0};
    std::size_t    crtHooksInstalled{0};
    std::size_t    secondarySlotsPatched{0};
    std::size_t    tlsCallbackCount{0};
    std::string    detail;
};

class WrapperAllocatorOptimizer final : public Core::IOptimizationModule {
public:
    struct IHeldResource {
        virtual ~IHeldResource() = default;
        virtual void pin() noexcept = 0;
    };

    template <typename T>
    struct HeldResource final : IHeldResource {
        explicit HeldResource(T value) noexcept : resource(std::move(value)) {}
        void pin() noexcept override {
            (void) resource.pin();
        }
        T resource;
    };

    using ResourceHandle = std::unique_ptr<IHeldResource>;

    template <typename T>
    [[nodiscard]] static auto hold(T value) -> ResourceHandle {
        return std::make_unique<HeldResource<T>>(std::move(value));
    }

    WrapperAllocatorOptimizer()           = default;
    ~WrapperAllocatorOptimizer() override = default;

    [[nodiscard]] auto name() const noexcept -> std::string_view override {
        return "WrapperAllocator";
    }

    [[nodiscard]] auto description() const noexcept -> std::string_view override {
        return "Wrapper 进程堆分配器替换（mimalloc）";
    }

    [[nodiscard]] auto initialize(const CloverNT::Plugin::PluginContext&         ctx,
                                  const Core::OptimizeConfig&                    cfg,
                                  const std::weak_ptr<CloverNT::Plugin::Plugin>& owner)
            -> CloverNT::Expected<void> override;

    void onModuleLoaded(const CloverNT::Plugin::PluginContext& ctx,
                        const CloverNT::Event::DllLoadInfo&    info) override;

    [[nodiscard]] auto status() const -> Core::OptimizationStatus override;

    void trimMemory(bool force) override;

    [[nodiscard]] auto hookSummary() const -> AllocatorHookSummary;

private:
    auto attachToWrapper(const CloverNT::Plugin::PluginContext& ctx,
                         std::uintptr_t                         moduleBase,
                         std::size_t                            moduleSize,
                         std::string_view                       moduleName,
                         std::string_view                       modulePath) -> bool;

    mutable std::mutex                      mMutex;
    std::weak_ptr<CloverNT::Plugin::Plugin> mOwner;
    Core::OptimizeConfig                    mConfig{};
    std::atomic<bool>                       mAttached{false};
    AllocatorHookSummary                    mSummary{};
    std::vector<ResourceHandle>             mResources;
};

}
