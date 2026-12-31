#include "instanced_scene.hpp"

#include "engine/renderer/rhi/backends/vulkan/vk_instanced_scene.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"

namespace Shard::Engine::Rendering {

    std::shared_ptr<InstancedScene> InstancedScene::Create()
    {
        RendererAPI* api = RendererAPI::Current();
        if (!api || api->GetAPI() != RendererAPI::API::Vulkan || !api->SupportsRayQuery())
            return nullptr;

        return std::make_shared<VKInstancedScene>();
    }

}
