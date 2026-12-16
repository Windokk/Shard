#include "engine/renderer/rhi/backends/null/null_rhi.hpp"

#include <algorithm>
#include <cstring>

namespace Shard::Engine::Rendering::Null {

    uint32_t NextHandle()
    {
        static std::atomic<uint32_t> counter{0};
        return counter.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    void NullRendererAPI::ExecuteDrawCommand(const DrawCommand& command, const std::shared_ptr<RenderPass> pass)
    {
        (void)command;
        (void)pass;
        ++m_Draws;
    }

    void NullRendererAPI::ExecuteComputeDispatch(const std::shared_ptr<ComputePipeline> pipeline, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ)
    {
        (void)pipeline;
        (void)groupsX;
        (void)groupsY;
        (void)groupsZ;
        ++m_Dispatches;
    }

    void NullRendererAPI::ExecuteComputeDispatchIndirect(const std::shared_ptr<ComputePipeline> pipeline, uint32_t bufferHandle, uint32_t offset)
    {
        (void)pipeline;
        (void)bufferHandle;
        (void)offset;
        ++m_Dispatches;
    }

    NullShader::NullShader(const Filesystem::Path& vertexPath, const Filesystem::Path& fragmentPath, const Filesystem::Path& geometryPath, const std::vector<std::string>& defines)
    {
        m_Defines = defines;
        m_VertexFilePath = vertexPath.full;
        m_FragmentFilePath = fragmentPath.full;
        m_GeometryFilePath = geometryPath.full;
    }

    NullComputeShader::NullComputeShader(const Filesystem::Path& path, const std::vector<std::string>& defines)
    {
        m_Defines = defines;
        m_FilePath = path.full;
    }

    NullMaterial::NullMaterial(std::shared_ptr<Shader> shader, std::shared_ptr<Pipeline> pipeline, bool receivesShadows, Opacity opacity)
    {
        m_Shader = std::move(shader);
        m_Pipeline = std::move(pipeline);
        m_ReceivesShadows = receivesShadows;
        m_Opacity = opacity;

        if (m_Opacity == Opacity::Masked)
            m_ScalarParameters["masked"] = true;
    }

    std::optional<NumericValue> NullMaterial::GetScalarParameter(const std::string& name)
    {
        auto it = m_ScalarParameters.find(name);
        if (it == m_ScalarParameters.end())
            return std::nullopt;
        return it->second;
    }

    uint64_t NullMaterial::GetTextureParameter(const std::string& name) const
    {
        auto it = m_SamplersParameters.find(name);
        return it == m_SamplersParameters.end() ? 0 : it->second;
    }

    void NullMesh::Create(std::vector<uint8_t> vertices, std::vector<uint32_t> indices, const VertexLayout& layout)
    {
        const uint32_t stride = layout.GetStride();

        m_Submeshes.clear();
        m_Submeshes.push_back({0, indices.size(), stride ? vertices.size() / stride : 0});

        m_VertexCount = stride ? vertices.size() / stride : 0;
        m_VertexLayout = layout;
        m_BoundsMin = glm::vec3(std::numeric_limits<float>::max());
        m_BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());

        auto posIt = std::find_if(layout.GetElements().begin(), layout.GetElements().end(),
                                  [](const VertexElement& e) { return e.name == "aPos"; });
        if (posIt != layout.GetElements().end() && stride > 0)
        {
            for (size_t i = 0; i < m_VertexCount; ++i)
            {
                glm::vec3 position;
                std::memcpy(&position, vertices.data() + i * stride + posIt->offset, sizeof(glm::vec3));
                m_BoundsMin = glm::min(m_BoundsMin, position);
                m_BoundsMax = glm::max(m_BoundsMax, position);
            }
        }
        m_Submeshes[0].boundsMin = m_BoundsMin;
        m_Submeshes[0].boundsMax = m_BoundsMax;

        m_StoredVertices = std::move(vertices);
        m_StoredIndices = std::move(indices);
        m_IndexCount = m_StoredIndices.size();
    }

    void NullMesh::CreateFromFBX(const ufbx_mesh* ufbx_mesh, double scene_unit_meters, ufbx_material_list& ufbx_mats, ufbx_node* mesh_node, COL_RGBA vertexColor)
    {
        CreateFromData(BuildMeshCPUDataFromFBX(ufbx_mesh, scene_unit_meters, ufbx_mats, mesh_node, vertexColor));
    }

    void NullMesh::CreateFromData(const MeshCPUData& data)
    {
        m_Submeshes = data.submeshes;
        m_LightmapTiles = data.lightmapTiles;
        m_VertexLayout = data.layout;
        m_VertexCount = data.vertices.size() / (data.layout.GetStride() ? data.layout.GetStride() : 1);
        m_BoundsMin = data.boundsMin;
        m_BoundsMax = data.boundsMax;
        m_StoredVertices = data.vertices;
        m_StoredIndices = data.indices;
        m_IndexCount = m_StoredIndices.size();
    }

    bool NullMesh::ReadBackCPUData(MeshCPUCopy& out)
    {
        if (!IsResident())
            return false;
        out.vertices = m_StoredVertices;
        out.indices = m_StoredIndices;
        return true;
    }

    NullTexture2D::NullTexture2D(const TextureSpecifications& specs, const void* data)
        : m_Handle(NextHandle())
    {
        (void)data;
        m_Specifications = specs;
    }

    NullTexture2D::NullTexture2D(const TextureSpecifications& specs, const CompressedImage& image, uint32_t firstMip)
        : m_Handle(NextHandle())
    {
        firstMip = std::min<uint32_t>(firstMip, image.mips.empty() ? 0u : uint32_t(image.mips.size()) - 1);
        m_Specifications = specs;
        m_Specifications.width = std::max(1u, image.width >> firstMip);
        m_Specifications.height = std::max(1u, image.height >> firstMip);
        switch (image.format)
        {
            case BlockFormat::BC4: m_Specifications.internalFormat = TextureInternalFormat::RED; break;
            case BlockFormat::BC5: m_Specifications.internalFormat = TextureInternalFormat::RG; break;
            case BlockFormat::BC7: m_Specifications.internalFormat = TextureInternalFormat::RGBA; break;
        }
    }

    void NullTexture2D::ReadPixels(void* outData, size_t bufferSize, uint32_t world) const
    {
        (void)world;
        if (outData && bufferSize)
            std::memset(outData, 0, bufferSize);
    }

    bool NullTexture2D::SwapContents(Texture2D& other)
    {
        NullTexture2D* theOther = dynamic_cast<NullTexture2D*>(&other);
        if (!theOther)
            return false;
        std::swap(m_Handle, theOther->m_Handle);
        std::swap(m_Specifications, theOther->m_Specifications);
        return true;
    }

    NullEnvironmentMap::NullEnvironmentMap(const TextureSpecifications& infos)
    {
        m_Infos = infos;
        TextureSpecifications face = infos;
        face.width = std::max(1u, infos.width);
        face.height = std::max(1u, infos.height);
        m_Cubemap = std::make_shared<NullCubemap>(face);
        m_IrradianceMap = std::make_shared<NullCubemap>(face);
        m_PrefilterMap = std::make_shared<NullCubemap>(face);

        TextureSpecifications lut;
        lut.width = lut.height = 512;
        lut.internalFormat = TextureInternalFormat::RG16F;
        m_BrdfLUT = std::make_shared<NullTexture2D>(lut, nullptr);
    }

    std::shared_ptr<EnvironmentMap> NullEnvironmentMapGenerator::GenerateFromFiles(TextureSpecifications& specs, const std::vector<Filesystem::Path> imageFiles)
    {
        (void)imageFiles;
        return std::make_shared<NullEnvironmentMap>(specs);
    }

    std::shared_ptr<EnvironmentMap> NullEnvironmentMapGenerator::GenerateFromHDR(TextureSpecifications& specs, const Filesystem::Path hdrFile)
    {
        (void)hdrFile;
        return std::make_shared<NullEnvironmentMap>(specs);
    }

    void NullStorageBuffer::SetData(const void* data, uint32_t size)
    {
        m_Data.assign(size, 0);
        if (data && size)
            std::memcpy(m_Data.data(), data, size);
    }

    void NullStorageBuffer::SetSubData(const void* data, uint32_t size, uint32_t offset)
    {
        if (!data || size == 0 || uint64_t(offset) + size > m_Data.size())
            return;
        std::memcpy(m_Data.data() + offset, data, size);
    }

    void NullStorageBuffer::Fill(uint32_t value, uint32_t offset, uint32_t size)
    {
        if (offset > m_Data.size())
            return;
        if (size == kToEnd || uint64_t(offset) + size > m_Data.size())
            size = static_cast<uint32_t>(m_Data.size()) - offset;
        if ((offset % 4) != 0 || (size % 4) != 0)
            return;
        for (uint32_t i = 0; i < size; i += 4)
            std::memcpy(m_Data.data() + offset + i, &value, sizeof(value));
    }

    void NullStorageBuffer::CopyFrom(const StorageBuffer& source, uint32_t srcOffset, uint32_t dstOffset, uint32_t size)
    {
        if (size == 0 || uint64_t(srcOffset) + size > source.GetSize() || uint64_t(dstOffset) + size > m_Data.size())
            return;
        std::vector<uint8_t> bytes(size);
        source.GetData(bytes.data(), size, srcOffset);
        std::memcpy(m_Data.data() + dstOffset, bytes.data(), size);
    }

    uint32_t NullStorageBuffer::RequestReadback(uint32_t offset, uint32_t size)
    {
        if (size == 0 || uint64_t(offset) + size > m_Data.size())
            return 0;
        Readback readback;
        readback.ticket = m_NextTicket++;
        readback.bytes.assign(m_Data.begin() + offset, m_Data.begin() + offset + size);
        if (m_Readbacks.size() >= kMaxPendingReadbacks)
            m_Readbacks.erase(m_Readbacks.begin());
        m_Readbacks.push_back(std::move(readback));
        return m_Readbacks.back().ticket;
    }

    bool NullStorageBuffer::PollReadback(uint32_t ticket, void* out)
    {
        for (size_t i = 0; i < m_Readbacks.size(); i++)
        {
            if (m_Readbacks[i].ticket != ticket)
                continue;
            if (out)
                std::memcpy(out, m_Readbacks[i].bytes.data(), m_Readbacks[i].bytes.size());
            m_Readbacks.erase(m_Readbacks.begin() + i);
            return true;
        }
        return false;
    }

    void NullStorageBuffer::GetData(void* outData, uint32_t size, uint32_t offset) const
    {
        if (!outData || offset >= m_Data.size())
            return;
        const size_t count = std::min<size_t>(size, m_Data.size() - offset);
        std::memcpy(outData, m_Data.data() + offset, count);
    }

    NullFramebuffer::NullFramebuffer(const FramebufferSpecifications& specs)
    {
        m_Specifications = specs;
    }

    bool NullFramebuffer::ReadPixelsRGBA8(std::vector<uint8_t>& outPixels)
    {
        if (!m_Specifications.hasColor)
            return false;
        outPixels.assign(size_t(m_Specifications.width) * m_Specifications.height * 4, 0);
        return true;
    }
}
