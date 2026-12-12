// Shard C++ SDK : the wrappers inside a C++ plugin ("abi": "cpp"), one that is compiled against the engine's own headers. The engine hands such a
// plugin the same table as a C plugin (PluginContext::CHost), so what has no C++ counterpart in the engine is used through the SDK : colliders,
// undo entries, viewport tools, instance batches... From the engine side, one call does it :
//
//   #include "engine/plugins/sdk.hpp"
//   void OnLoad(PluginContext& ctx) override { Shard::Engine::Plugins::AttachSdk(ctx); }
//
// Then Shard::Collider::Heightfield(...), Shard::Editor(ShardPluginCtx(ctx.Owner())).PushUndo(...) and the rest work as in a C plugin.
#pragma once

#include <shard/cpp/detail.hpp>

namespace Shard {

    /// Points the wrappers of this library at the host. Call it in OnLoad, before any of them : it drops what an earlier load of the plugin kept.
    SHARD_SDK_LOCAL inline void Attach(const ShardHostApi* host, ShardPluginCtx ctx)
    {
        detail::KeptObjects().clear();
        detail::Host() = host;
        detail::PluginHandle() = ctx;
    }
}
