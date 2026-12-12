#pragma once

// The SDK's C++ wrappers (sdk/include/shard/cpp) for a C++ plugin. See shard/cpp/native.hpp. Include it in plugin code only.

#include <shard/cpp/native.hpp>

#include "engine/plugins/context.hpp"

namespace Shard::Engine::Plugins {

    // In OnLoad. False when this host has no C ABI (a bare context) : the wrappers must not be used then.
    inline bool AttachSdk(PluginContext& ctx)
    {
        const ShardHostApi* host = ctx.CHost();
        if (!host) return false;
        ::Shard::Attach(host, ShardPluginCtx(ctx.Owner()));
        return true;
    }
}
