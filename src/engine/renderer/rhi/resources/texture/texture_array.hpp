#pragma once

#include "engine/renderer/rhi/resources/texture/texture.hpp"

namespace Shard::Engine::Rendering {

    // A rectangle of one layer to fill. `pixels` holds height rows of width texels in the array's format (TextureArrayTexelBytes bytes each), `rowPitchBytes` apart
    // (0 : tightly packed). It is read during the call only.
    struct TextureLayerUpload
    {
        uint32_t layer = 0;
        uint32_t x = 0;
        uint32_t y = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        const void* pixels = nullptr;
        uint32_t rowPitchBytes = 0;
    };

    // Bytes one texel takes in the CPU data an array is uploaded from, 0 for a format the array cannot be uploaded to (depth, and the 3 channel formats that the GPU widens).
    uint32_t TextureArrayTexelBytes(const TextureSpecifications& specs);

    // Levels of the mip chain an array of these specifications has : the whole chain when specs.generateMips, else one. Depth arrays have no mips.
    uint32_t TextureArrayMipLevels(const TextureSpecifications& specs);

    // False when the rectangle does not fit the array or has no pixels, with the reason in `why` : shared by the backends so that they refuse the same things.
    bool ValidateLayerUpload(const TextureSpecifications& specs, uint32_t layerCount, const TextureLayerUpload& upload, const char** why);

    class Texture2DArray
    {
        public:

            virtual ~Texture2DArray() = default;

            // Fills rectangles of layers from the CPU : the page atlas of a streamed surface, a bank of masks. Many rectangles in one call cost one state change on the GPU,
            // so a frame's worth of tiles goes together. With specs.generateMips the mip chain is rebuilt once per call, from the layers as they are then. thread : graphics (the renderer's factories and BeforeFrame run there). False : nothing was uploaded, the log says why.
            virtual bool UpdateLayers(const TextureLayerUpload* uploads, size_t count) { (void)uploads; (void)count; return false; }

            virtual void Bind(uint32_t slot = 0) const = 0;

            // Level 0 of every layer as the image2DArray of `unit`, for a compute shader. False : the backend or the format has no load/store on arrays (only Vulkan has it).
            virtual bool BindImage(uint32_t unit, TextureAccess access) const { (void)unit; (void)access; return false; }

            uint32_t GetWidth() const { return m_Specifications.width; }
            uint32_t GetHeight() const { return m_Specifications.height; }
            uint32_t GetLayerCount() const { return m_Layers; }

            const TextureSpecifications& GetSpecification() const { return m_Specifications; }

            virtual uint32_t GetHandle() const = 0;

            virtual bool IsValid() const = 0;

            static std::shared_ptr<Texture2DArray> Create(const TextureSpecifications& specs, uint32_t layers);

        protected:
            TextureSpecifications m_Specifications;
            uint32_t m_Layers = 0;
    };
}
