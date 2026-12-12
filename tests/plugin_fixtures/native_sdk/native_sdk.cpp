// A C++ plugin that uses the SDK's wrappers for what the engine's own headers do not offer a plugin : height field colliders and the editor's undo.
#include <optional>
#include <vector>

#include <shard/cpp/editor.hpp>
#include <shard/cpp/physics.hpp>

#include "engine/plugins/plugin.hpp"
#include "engine/plugins/sdk.hpp"

using namespace Shard::Engine::Plugins;

namespace {
    bool gAttached = false;
    ShardPluginCtx gContext = 0;
    std::optional<Shard::Collider> gTile;
    int gValue = 0;
}

class NativeSdkPlugin final : public IModule {
public:
    ModuleKind Kind() const override { return ModuleKind::Code; }

    void OnLoad(PluginContext& ctx) override
    {
        gAttached = AttachSdk(ctx);
        gContext = ShardPluginCtx(ctx.Owner());
    }

    void OnUnload(PluginContext&) override { gTile.reset(); }
};

extern "C" {
    SHARD_PLUGIN_EXPORT int native_sdk_attached() { return gAttached ? 1 : 0; }

    // 16 cells of 2 m, flat at `height`, centred on the origin
    SHARD_PLUGIN_EXPORT int native_sdk_make_tile(float height)
    {
        const std::vector<float> heights(17 * 17, height);
        gTile = Shard::Collider::Heightfield(heights.data(), 17, 2.0f);
        return *gTile ? 1 : 0;
    }

    // The height of the ground under (x, z), or `missing`
    SHARD_PLUGIN_EXPORT double native_sdk_ground(double x, double z, double missing)
    {
        const auto hit = Shard::Physics::RaycastWorld({ x, 100.0, z }, { 0.0f, -1.0f, 0.0f }, 200.0f);
        return hit ? hit->point.y : missing;
    }

    SHARD_PLUGIN_EXPORT int native_sdk_value() { return gValue; }

    SHARD_PLUGIN_EXPORT int native_sdk_edit(int value)
    {
        const int before = gValue;
        gValue = value;
        return Shard::Editor(gContext).PushUndo("Set value", [before] { gValue = before; }, [value] { gValue = value; }) ? 1 : 0;
    }
}

SHARD_PLUGIN(NativeSdkPlugin)
