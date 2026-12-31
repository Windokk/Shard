#include "engine/renderer/features/tiled_surface/tiled_surface_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <deque>
#include <unordered_set>

#include <glm/gtc/matrix_transform.hpp>

#include "engine/core/diagnostics/logger.hpp"
#include "engine/renderer/features/tiled_surface/tile_grid.hpp"
#include "engine/renderer/features/temporal/velocity_manager.hpp"
#include "engine/renderer/features/tiled_surface/tile_instance.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/texture/texture_array.hpp"
#include "engine/renderer/rhi/surface_draw.hpp"

namespace Shard::Engine::Rendering::TiledSurface {

    namespace {
        // A frame takes in at most this many pages, so that a burst of answers is spread over a few frames
        constexpr size_t kMaxUploadsPerFrame = 16;
        // The draw commands of surfaces are told apart from those of the world's components by this bit of their model id
        constexpr uint32_t kModelIdBase = 0x7F000000u;

        const std::vector<std::string>& ScenePasses()
        {
            static const std::vector<std::string> passes = { "ForwardPass", "SSAODepthNormalPass", VelocityManager::kPassName };
            return passes;
        }

        VertexLayout GridLayout()
        {
            return VertexLayout{
                { { "aPos", ShaderDataType::Vec3, 0, uint32_t(offsetof(GridVertex, position)) },
                  { "aTexCoord", ShaderDataType::Vec2, 1, uint32_t(offsetof(GridVertex, texCoord)) },
                  { "aNormal", ShaderDataType::Vec3, 2, uint32_t(offsetof(GridVertex, normal)) },
                  { "aColor", ShaderDataType::Vec4, 3, uint32_t(offsetof(GridVertex, color)) },
                  { "aTangent", ShaderDataType::Vec3, 4, uint32_t(offsetof(GridVertex, tangent)) },
                  { "aLightmapUV", ShaderDataType::Vec2, 5, uint32_t(offsetof(GridVertex, lightmapUV)) } },
                uint32_t(sizeof(GridVertex)) };
        }

        struct Bounds {
            DVec3 low{ 1e300 }, high{ -1e300 };

            void Add(const SelectedTile& tile, double skirt)
            {
                low = glm::min(low, tile.bounds.boxMin - DVec3(skirt));
                high = glm::max(high, tile.bounds.boxMax + DVec3(skirt));
            }
            bool Empty() const { return low.x > high.x; }
        };
    }

    // One surface. The owner's calls take m_Mutex ; the GPU objects and the commands belong to the graphics thread.
    class Surface {
    public:
        Surface(const TiledSurfaceDesc& desc, uint32_t serial)
            : m_Desc(desc), m_Cache(desc.pageCapacity), m_LayerRange(desc.pageCapacity, PageHeightRange{ desc.heightOffset, desc.heightScale }),
              m_LayerWrites(desc.pageCapacity, 0),
              m_MinHeight(std::min(desc.heightOffset, desc.heightOffset + desc.heightScale)),
              m_MaxHeight(std::max(desc.heightOffset, desc.heightOffset + desc.heightScale)), m_ModelId(kModelIdBase + serial) {}

        // ---- the owner, any thread
        std::vector<TileRequest> TakeRequests(size_t maxCount)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return m_Closed ? std::vector<TileRequest>() : m_Cache.TakeRequests(maxCount);
        }
        bool SupplyPage(const TileId& id, std::vector<uint16_t> heights, std::vector<std::vector<uint8_t>> channels, std::optional<PageHeightRange> range)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            const size_t samples = size_t(m_Desc.pageSize) * m_Desc.pageSize;
            if (m_Closed || heights.size() != samples || channels.size() != m_Desc.channels.size())
                return false;
            for (size_t i = 0; i < channels.size(); ++i)
                if (channels[i].size() != samples * BytesPerSample(m_Desc.channels[i]))
                    return false;
            if (range && !(std::isfinite(range->offset) && std::isfinite(range->scale) && std::isfinite(range->offset + range->scale)))
                return false;
            const PageHeightRange heightRange = range.value_or(PageHeightRange{ m_Desc.heightOffset, m_Desc.heightScale });
            m_Arrived.push_back({ id, std::move(heights), std::move(channels), heightRange });
            return true;
        }
        void FailPage(const TileId& id) { std::lock_guard<std::mutex> lock(m_Mutex); m_Cache.Fail(id); }   // nothing on screen changes
        void CancelPage(const TileId& id) { std::lock_guard<std::mutex> lock(m_Mutex); m_Cache.Cancel(id); }
        void Invalidate(const TileId& id) { std::lock_guard<std::mutex> lock(m_Mutex); m_Cache.Invalidate(id); m_Stale = true; }
        void SetVisible(bool visible) { std::lock_guard<std::mutex> lock(m_Mutex); m_Visible = visible; }
        TiledSurfaceStats GetStats() const
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            TiledSurfaceStats stats = m_Stats;
            stats.pages = m_Cache.Stats();
            return stats;
        }
        // The owner let go. What it gave that may be code of its own (the topology, a callback) is released here, on its thread : it may be a plugin about to
        // unload. The GPU objects go at the next frame.
        void Close()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Closed = true;
            m_Desc.topology.reset();
            m_Desc.heightRange = nullptr;
            m_Arrived.clear();
        }

        // ---- the renderer, graphics thread
        // false : the surface is gone and can be dropped
        bool Sync(IRenderContext& renderer, const RenderSnapshot& snapshot, uint64_t frame)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            const bool usable = !m_Closed && snapshot.camera.valid && m_Visible;
            if (!usable || !CreateResources(renderer))
            {
                RemoveCommands(renderer);
                m_Stats.viewTiles = m_Stats.aroundTiles = 0;
                m_Stale = true;
                return !m_Closed;
            }

            // Before the new frame begins : the pages of the last one still count as in use, so a page that arrives never takes the place of one on screen
            const bool uploaded = UploadArrived();

            // Nothing moved and no page changed : the tiles of the last frame are still right. The cache's frame does not advance either, so its pages stay in use.
            const DVec3 origin = snapshot.renderOrigin.ToDVec3();
            const View current{ snapshot.camera.viewProjection, snapshot.camera.position, origin, snapshot.camera.height };
            if (uploaded || m_Stale || !(current == m_Selected) || m_Desc.heightRange)
            {
                m_Selected = current;
                m_Stale = false;
                Rebuild(snapshot.camera, origin, frame, uploaded);
            }

            // Frames of a new render pipeline or material routing place commands elsewhere : start over
            if (Material::GetRoutingRevision() != m_RoutingRevision)
            {
                RemoveCommands(renderer);
                m_RoutingRevision = Material::GetRoutingRevision();
            }
            // Submitted every frame : the bounds follow the tiles, and a render pipeline switch empties the passes
            renderer.AddOrUpdateCommands({ MakeCommand(m_ViewBounds, false) }, ScenePasses(), false);
            if (m_Desc.castShadows)
                renderer.AddOrUpdateCommands({ MakeCommand(m_AroundBounds, true) }, {}, true);
            m_HasCommands = true;
            return true;
        }

        // False : nothing of this surface is drawn
        bool TracedInto(TracedTiles& out)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            if (m_Closed || !m_HasCommands || !m_Draw || !m_Mesh)
                return false;

            out.draw = m_Draw.get();
            out.grid = m_Mesh;
            out.material = m_Desc.material;
            out.records.clear();
            out.shapes.clear();

            // The records hold the view's tiles, then those around. The view reaches beyond the shadow distance the latter stop at : what it has and they lack is added.
            std::unordered_set<TileId, TileIdHash> taken;
            const auto take = [&](const std::vector<SelectedTile>& tiles, size_t first) {
                for (size_t i = 0; i < tiles.size() && first + i < m_Records.size(); ++i)
                {
                    if (!taken.insert(tiles[i].id).second)
                        continue;
                    const TileInstance& record = m_Records[first + i];
                    out.records.push_back(record);
                    uint64_t shape = 1469598103934665603ULL;
                    const auto mix = [&shape](const void* data, size_t size) {
                        for (size_t b = 0; b < size; ++b)
                            shape = (shape ^ static_cast<const uint8_t*>(data)[b]) * 1099511628211ULL;
                    };
                    const uint64_t id = tiles[i].id.Key();
                    mix(&id, sizeof(id));
                    mix(record.pageScaleOffset, sizeof(record.pageScaleOffset));
                    mix(&record.pageLayer, sizeof(record.pageLayer));
                    mix(&record.skirt, sizeof(record.skirt));
                    mix(&record.heightOffset, sizeof(record.heightOffset));
                    mix(&record.heightScale, sizeof(record.heightScale));
                    if (record.pageLayer >= 0)
                        mix(&m_LayerWrites[size_t(record.pageLayer)], sizeof(uint32_t));
                    out.shapes.push_back(shape);
                }
            };
            take(m_AroundTiles, m_ViewTiles.size());
            take(m_ViewTiles, 0);
            return true;
        }

        // The renderer is going away : the GPU objects cannot wait for an owner that still holds the surface
        void Release(IRenderContext& renderer)
        {
            RemoveCommands(renderer);
            Close();
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Draw.reset();
            m_Mesh.reset();
            m_Desc.material.reset();
        }

        void RemoveCommands(IRenderContext& renderer)
        {
            if (!m_HasCommands || !m_Mesh)
                return;
            renderer.RemoveCommands({ MakeCommandID(m_Mesh->GetAssetID().GetAsInt(), m_ModelId, 0) }, ScenePasses(), true);
            m_HasCommands = false;
        }

    private:
        struct Arrived {
            TileId id;
            std::vector<uint16_t> heights;
            std::vector<std::vector<uint8_t>> channels;
            PageHeightRange range;
        };

        // What a selection depends on
        struct View {
            glm::mat4 viewProjection{ 0.0f };
            glm::vec3 position{ 0.0f };
            DVec3 origin{ 0.0 };
            int height = 0;

            bool operator==(const View& o) const { return viewProjection == o.viewProjection && position == o.position && origin == o.origin && height == o.height; }
        };

        // The tiles of this view, their records and the pages they read
        void Rebuild(const CameraProxy& camera, const DVec3& origin, uint64_t frame, bool pagesChanged)
        {
            m_Cache.BeginFrame(frame);
            // The root pages are never let go : whatever else is evicted, a tile always has an ancestor to fall back to
            for (uint32_t face = 0; face < m_Desc.topology->FaceCount(); ++face)
                m_Cache.Peek(TileId{ uint8_t(face), 0, 0, 0 });

            Select(camera, origin);
            m_Records.clear();
            m_ViewBounds = Append(m_ViewTiles, camera, origin, true);
            m_AroundBounds = Append(m_AroundTiles, camera, origin, false);
            m_Draw->view = { 0, uint32_t(m_ViewTiles.size()) };
            m_Draw->around = { uint32_t(m_ViewTiles.size()), uint32_t(m_AroundTiles.size()) };
            m_Draw->eye = camera.position;
            m_Stats.viewTiles = m_Draw->view.count;
            m_Stats.aroundTiles = m_Draw->around.count;
            Upload(pagesChanged);
        }

        bool CreateResources(IRenderContext& renderer)
        {
            if (m_Draw)
                return true;
            if (m_Failed)
                return false;

            const TileGrid grid = MakeTileGrid(m_Desc.gridQuads);
            std::vector<uint8_t> vertices(grid.vertices.size() * sizeof(GridVertex));
            std::memcpy(vertices.data(), grid.vertices.data(), vertices.size());
            m_Mesh = Mesh::Create();
            m_Mesh->Create(std::move(vertices), grid.indices, GridLayout());
            m_IndexCount = uint32_t(grid.indices.size());
            m_VertexCount = uint32_t(grid.vertices.size());

            auto draw = std::make_shared<SurfaceDraw>();
            draw->heights = CreateAtlas(renderer, TextureFormat::RED, TextureInternalFormat::R16);
            bool created = draw->heights != nullptr;
            for (size_t i = 0; i < m_Desc.channels.size() && created; ++i)
            {
                switch (m_Desc.channels[i])
                {
                    case ChannelFormat::R8:    draw->channels[i] = CreateAtlas(renderer, TextureFormat::RED, TextureInternalFormat::RED); break;
                    case ChannelFormat::RG8:   draw->channels[i] = CreateAtlas(renderer, TextureFormat::RG, TextureInternalFormat::RG); break;
                    case ChannelFormat::RGBA8: draw->channels[i] = CreateAtlas(renderer, TextureFormat::RGBA, TextureInternalFormat::RGBA8); break;
                    case ChannelFormat::R16:   draw->channels[i] = CreateAtlas(renderer, TextureFormat::RED, TextureInternalFormat::R16); break;
                }
                created = draw->channels[i] != nullptr;
            }
            if (!created)
            {
                DEBUG_ERROR("Tiled surface : could not create an atlas of ", m_Desc.pageCapacity, " pages of ", m_Desc.pageSize, " samples");
                m_Failed = true;
                return false;
            }
            draw->holeChannel = m_Desc.holeChannel;
            draw->page = glm::vec4(0.0f, 0.0f, float(m_Desc.pageSize), float(m_Desc.pageBorder));
            draw->gridQuads = float(m_Desc.gridQuads);
            m_Draw = std::move(draw);
            return true;
        }

        std::shared_ptr<Texture2DArray> CreateAtlas(IRenderContext& renderer, TextureFormat format, TextureInternalFormat internalFormat) const
        {
            TextureSpecifications specs;
            specs.width = m_Desc.pageSize;
            specs.height = m_Desc.pageSize;
            specs.format = format;
            specs.internalFormat = internalFormat;
            specs.generateMips = false;
            specs.minFilter = TextureFilter::Linear;
            specs.magFilter = TextureFilter::Linear;
            specs.wrapS = TextureWrap::ClampEdge;
            specs.wrapT = TextureWrap::ClampEdge;
            std::shared_ptr<Texture2DArray> atlas = renderer.CreateTextureArray(specs, m_Desc.pageCapacity);
            return atlas && atlas->IsValid() ? atlas : nullptr;
        }

        bool UploadArrived()
        {
            bool uploaded = false;
            for (size_t budget = kMaxUploadsPerFrame; budget > 0 && !m_Arrived.empty(); --budget)
            {
                Arrived& page = m_Arrived.front();
                const int32_t layer = m_Cache.Insert(page.id);
                if (layer < 0)
                    break;   // every page is on screen : it waits
                TextureLayerUpload region{ uint32_t(layer), 0, 0, m_Desc.pageSize, m_Desc.pageSize, page.heights.data(), 0 };
                bool complete = m_Draw->heights->UpdateLayers(&region, 1);
                for (size_t i = 0; i < page.channels.size(); ++i)
                {
                    region.pixels = page.channels[i].data();
                    complete = m_Draw->channels[i]->UpdateLayers(&region, 1) && complete;
                }
                if (!complete)
                    m_Cache.Invalidate(page.id);
                else
                {
                    m_LayerRange[layer] = page.range;
                    ++m_LayerWrites[size_t(layer)];
                    m_MinHeight = std::min({ m_MinHeight, page.range.offset, page.range.offset + page.range.scale });
                    m_MaxHeight = std::max({ m_MaxHeight, page.range.offset, page.range.offset + page.range.scale });
                }
                m_Arrived.pop_front();
                uploaded = true;
            }
            return uploaded;
        }

        void Select(const CameraProxy& camera, const DVec3& origin)
        {
            // Selection works in the topology's world space : the camera's matrices are relative to the render origin
            const Core::DMat4 viewProjection = Core::DMat4(camera.viewProjection) * glm::translate(Core::DMat4(1.0), -origin);

            m_Params = SelectionParams{};
            m_Params.maxScreenError = m_Desc.maxScreenError;
            m_Params.gridQuads = m_Desc.gridQuads;
            m_Params.maxLevel = m_Desc.maxLevel;
            m_Params.maxTiles = m_Desc.maxTiles;
            m_Params.minHeight = m_MinHeight;
            m_Params.maxHeight = m_MaxHeight;
            m_Params.heightRange = m_Desc.heightRange;

            SurfaceView view;
            view.eye = origin + DVec3(camera.position);
            view.frustum = ExtractFrustum(viewProjection, ClipDepth::ReversedZeroToOne);
            view.orthographic = camera.orthographic;
            view.projectionScale = 0.5 * double(std::max(camera.height, 1)) * std::abs(double(camera.projection[1][1]));
            m_ProjectionScale = view.projectionScale;
            SelectTiles(*m_Desc.topology, view, m_Params, m_ViewTiles);

            // What casts shadows into the view, or is seen by another view, may be behind the camera : the same levels, every direction
            SurfaceView around = view;
            around.frustum = EverywhereFrustum();
            SelectionParams params = m_Params;
            params.horizonCulling = false;
            params.maxDistance = m_Desc.shadowDistance;
            SelectTiles(*m_Desc.topology, around, params, m_AroundTiles);
        }

        // The records of `tiles`, at the end of m_Records. A tile the camera sees asks for its page, one only around it makes do with what is loaded.
        Bounds Append(const std::vector<SelectedTile>& tiles, const CameraProxy& camera, const DVec3& origin, bool request)
        {
            Bounds bounds;
            TileInstanceParams params;
            params.texturePeriod = m_Desc.texturePeriod;
            for (const SelectedTile& tile : tiles)
            {
                const TileBinding binding = request ? m_Cache.Bind(tile.id, float(tile.screenError)) : m_Cache.Peek(tile.id);
                params.parentRange = tile.id.level > 0 && !camera.orthographic
                    ? RefinementRange(*m_Desc.topology, tile.id.level - 1u, m_ProjectionScale, m_Params) : 0.0;
                // The range is the page's, which may be an ancestor's
                params.heightRange = binding.layer >= 0 ? m_LayerRange[size_t(binding.layer)] : PageHeightRange{};
                m_Records.push_back(MakeTileInstance(*m_Desc.topology, tile.id, binding, origin, params));
                bounds.Add(tile, m_Records.back().skirt);
            }
            if (!bounds.Empty())
            {
                bounds.low -= origin;
                bounds.high -= origin;
            }
            return bounds;
        }

        void Upload(bool pagesChanged)
        {
            const bool changed = m_Records.size() != m_Uploaded.size()
                || (!m_Records.empty() && std::memcmp(m_Records.data(), m_Uploaded.data(), m_Records.size() * sizeof(TileInstance)) != 0);
            const bool morphMoved = m_Draw->eye != m_UploadedEye;
            if (changed && !m_Records.empty())
            {
                const uint32_t bytes = uint32_t(m_Records.size() * sizeof(TileInstance));
                if (!m_Draw->instances || m_Draw->instances->GetSize() < bytes)
                {
                    uint32_t capacity = 64 * uint32_t(sizeof(TileInstance));
                    while (capacity < bytes)
                        capacity *= 2;
                    m_Draw->instances = StorageBuffer::Create(capacity);
                }
                m_Draw->instances->SetData(m_Records.data(), bytes);
            }
            if (changed)
                m_Uploaded = m_Records;
            if (changed || pagesChanged || morphMoved)
                ++m_Draw->revision;
            m_UploadedEye = m_Draw->eye;
        }

        DrawCommand MakeCommand(const Bounds& bounds, bool around) const
        {
            DrawCommand command{};
            command.indexCount = m_IndexCount;
            command.vertexCount = m_VertexCount;
            command.mesh = m_Mesh;
            command.material = m_Desc.material;
            command.modelMatrix = glm::mat4(1.0f);
            command.objectID = uint32_t(m_Desc.objectId);
            command.modelID = m_ModelId;
            command.surface = m_Draw;
            command.surfaceAround = around;
            if (!bounds.Empty())
            {
                command.boundsMin = glm::vec3(bounds.low);
                command.boundsMax = glm::vec3(bounds.high);
            }
            return command;
        }

        mutable std::mutex m_Mutex;
        TiledSurfaceDesc m_Desc;
        TilePageCache m_Cache;
        std::deque<Arrived> m_Arrived;
        std::vector<PageHeightRange> m_LayerRange;   // of the page in each layer of the atlas
        std::vector<uint32_t> m_LayerWrites;         // pages written into each layer
        float m_MinHeight, m_MaxHeight;              // what the tiles are culled within : it only widens
        TiledSurfaceStats m_Stats;
        bool m_Closed = false;
        bool m_Visible = true;
        bool m_Stale = true;          // the pages changed under the last selection
        View m_Selected;
        Bounds m_ViewBounds, m_AroundBounds;

        const uint32_t m_ModelId;
        std::shared_ptr<Mesh> m_Mesh;
        std::shared_ptr<SurfaceDraw> m_Draw;
        uint32_t m_IndexCount = 0;
        uint32_t m_VertexCount = 0;
        bool m_Failed = false;
        bool m_HasCommands = false;
        uint64_t m_RoutingRevision = 0;

        SelectionParams m_Params;
        double m_ProjectionScale = 1000.0;
        std::vector<SelectedTile> m_ViewTiles, m_AroundTiles;
        std::vector<TileInstance> m_Records, m_Uploaded;
        glm::vec3 m_UploadedEye{ 0.0f };
    };

    namespace {
        // What the owner holds : releasing it closes the surface, whoever else still has it
        class Handle final : public ITiledSurface {
        public:
            explicit Handle(std::shared_ptr<Surface> surface) : m_Surface(std::move(surface)) {}
            ~Handle() override { m_Surface->Close(); }

            std::vector<TileRequest> TakeRequests(size_t maxCount) override { return m_Surface->TakeRequests(maxCount); }
            bool SupplyPage(const TileId& id, std::vector<uint16_t> heights, std::vector<std::vector<uint8_t>> channels,
                            std::optional<PageHeightRange> range) override
            {
                return m_Surface->SupplyPage(id, std::move(heights), std::move(channels), range);
            }
            void FailPage(const TileId& id) override { m_Surface->FailPage(id); }
            void CancelPage(const TileId& id) override { m_Surface->CancelPage(id); }
            void Invalidate(const TileId& id) override { m_Surface->Invalidate(id); }
            void SetVisible(bool visible) override { m_Surface->SetVisible(visible); }
            TiledSurfaceStats GetStats() const override { return m_Surface->GetStats(); }

        private:
            std::shared_ptr<Surface> m_Surface;
        };
    }

    TiledSurfaceRenderer::TiledSurfaceRenderer() = default;
    TiledSurfaceRenderer::~TiledSurfaceRenderer() = default;

    std::shared_ptr<ITiledSurface> TiledSurfaceRenderer::Create(const TiledSurfaceDesc& desc)
    {
        const char* problem = ValidateDesc(desc);
        if (*problem)
        {
            DEBUG_ERROR("Cannot create a tiled surface : ", problem);
            return nullptr;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto surface = std::make_shared<Surface>(desc, ++m_Serial);
        m_Created.push_back(surface);
        return std::make_shared<Handle>(std::move(surface));
    }

    void TiledSurfaceRenderer::Sync(IRenderContext& renderer, const RenderSnapshot& snapshot)
    {
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Surfaces.insert(m_Surfaces.end(), m_Created.begin(), m_Created.end());
            m_Created.clear();
        }
        ++m_Frame;
        m_Surfaces.erase(std::remove_if(m_Surfaces.begin(), m_Surfaces.end(),
            [&](const std::shared_ptr<Surface>& surface) { return !surface->Sync(renderer, snapshot, m_Frame); }), m_Surfaces.end());
    }

    void TiledSurfaceRenderer::VisitTracedTiles(const std::function<void(const TracedTiles& tiles)>& visit)
    {
        TracedTiles tiles;
        for (const std::shared_ptr<Surface>& surface : m_Surfaces)
            if (surface->TracedInto(tiles))
                visit(tiles);
    }

    void TiledSurfaceRenderer::Shutdown(IRenderContext& renderer)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        for (const std::shared_ptr<Surface>& surface : m_Surfaces)
            surface->Release(renderer);
        for (const std::shared_ptr<Surface>& surface : m_Created)
            surface->Release(renderer);
        m_Surfaces.clear();
        m_Created.clear();
    }
}
