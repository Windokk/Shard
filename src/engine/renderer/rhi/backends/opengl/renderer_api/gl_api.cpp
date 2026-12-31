#include "gl_api.hpp"
#include "engine/renderer/rhi/instance_bind.hpp"
#include "engine/renderer/rhi/render_thread.hpp"

#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/render_view.hpp"
#include "engine/renderer/rhi/material/material.hpp"

#include "engine/renderer/rhi/backends/opengl/gl_utils.hpp"
#include "engine/renderer/rhi/backends/opengl/material/gl_material.hpp"
#include "engine/renderer/rhi/backends/opengl/pipeline/gl_pipeline.hpp"
#include "engine/renderer/rhi/backends/opengl/pipeline/gl_compute_pipeline.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/backends/opengl/mesh/gl_mesh.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/envmap.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"


#include "engine/renderer/rhi/backends/opengl/shader/gl_shader.hpp"

#include "engine/world/engine.hpp"
#include "engine/core/diagnostics/profiler.hpp"

namespace Shard::Engine::Rendering{

    GLenum PrimitiveTopologyToGL(PrimitiveTopology topology)
    {
        switch (topology)
        {
            case PrimitiveTopology::Points:    return GL_POINTS;
            case PrimitiveTopology::Lines:     return GL_LINES;
            case PrimitiveTopology::LineStrip: return GL_LINE_STRIP;
            case PrimitiveTopology::Triangles: return GL_TRIANGLES;
            case PrimitiveTopology::TriangleStrip: return GL_TRIANGLE_STRIP;
            case PrimitiveTopology::TriangleFan: return GL_TRIANGLE_FAN;
        }

        return GL_TRIANGLES;
    }

    void GLRendererAPI::SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glViewport(x, y, width, height);
    }

    void GLRendererAPI::SetClearColor(float r, float g, float b, float a)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glClearColor(r, g, b, a);
    }

    glm::vec4 GLRendererAPI::GetClearColor()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glm::vec4 color;
        glGetFloatv(GL_COLOR_CLEAR_VALUE, &color.x);
        return color;
    }

    void GLRendererAPI::ApplyDefaultState()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        // z in [0, w], as Vulkan : what a reversed depth buffer needs to be worth anything
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    }

    void GLRendererAPI::Clear(ClearBit clearBits, float depth)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        GLStateCache::Reset();
        m_LastDraw = LastDraw{};

        GLbitfield bits = 0;

        if ((uint32_t)clearBits & (uint32_t)ClearBit::Color)
            bits |= GL_COLOR_BUFFER_BIT;

        if ((uint32_t)clearBits & (uint32_t)ClearBit::Depth){
            glDepthMask(GL_TRUE);
            glClearDepth(depth);
            bits |= GL_DEPTH_BUFFER_BIT;
        }

        if ((uint32_t)clearBits & (uint32_t)ClearBit::Stencil)
            bits |= GL_STENCIL_BUFFER_BIT;

        glClear(bits);
    }

    void GLRendererAPI::BindTextureUnit(uint32_t binding, uint32_t handle)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        GLStateCache::BindTextureUnit(binding, handle);
    }

    void GLRendererAPI::InvalidateStateCache()
    {
        GLStateCache::Reset();
        m_LastDraw = LastDraw{};
    }

    void GLRendererAPI::SetDebugView(const DebugViewState& state)
    {
        m_DebugView = state;
        GLStateCache::SetForceLine(state.wireframeRaster);
    }

    std::string GLRendererAPI::GetDeviceVendor()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        const GLubyte* vendor = glGetString(GL_VENDOR);
        return vendor ? reinterpret_cast<const char*>(vendor) : "Unknown";
    }

    std::string GLRendererAPI::GetRendererName()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        const GLubyte* renderer = glGetString(GL_RENDERER);
        return renderer ? reinterpret_cast<const char*>(renderer) : "Unknown";
    }

    GpuMemory::Status GLRendererAPI::QueryGpuMemory()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();

        constexpr GLenum kNumExtensions = 0x821D;
        constexpr GLenum kTotalAvailableNVX = 0x9048;
        constexpr GLenum kCurrentAvailableNVX = 0x9049;
        GLint count = 0;
        glGetIntegerv(kNumExtensions, &count);
        GpuMemory::Status status;
        for (GLint i = 0; i < count; i++)
        {
            const GLubyte* name = glGetStringi(GL_EXTENSIONS, GLuint(i));
            if (name && std::string(reinterpret_cast<const char*>(name)) == "GL_NVX_gpu_memory_info")
            {
                GLint total = 0, available = 0;
                glGetIntegerv(kTotalAvailableNVX, &total);
                glGetIntegerv(kCurrentAvailableNVX, &available);
                if (total > 0)
                {
                    status.budgetBytes = uint64_t(total) * 1024;
                    status.usedBytes = uint64_t(total > available ? total - available : 0) * 1024;
                }
                break;
            }
        }
        while (glGetError() != GL_NO_ERROR) {}
        return status;
    }

    uint64_t GLRendererAPI::GetDedicatedVideoMemoryMB()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();

        // GL_NVX_gpu_memory_info : the only extension that gives the total (GL_ATI_meminfo gives the free part only)
        constexpr GLenum kNumExtensions = 0x821D;
        constexpr GLenum kDedicatedVidmemNVX = 0x9047;
        GLint count = 0;
        glGetIntegerv(kNumExtensions, &count);
        for (GLint i = 0; i < count; i++)
        {
            const GLubyte* name = glGetStringi(GL_EXTENSIONS, GLuint(i));
            if (name && std::string(reinterpret_cast<const char*>(name)) == "GL_NVX_gpu_memory_info")
            {
                GLint kilobytes = 0;
                glGetIntegerv(kDedicatedVidmemNVX, &kilobytes);
                while (glGetError() != GL_NO_ERROR) {}
                return kilobytes > 0 ? uint64_t(kilobytes) / 1024 : 0;
            }
        }
        while (glGetError() != GL_NO_ERROR) {}
        return 0;
    }

    std::string GLRendererAPI::GetDriverVersion()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        const GLubyte* version = glGetString(GL_VERSION);
        return version ? reinterpret_cast<const char*>(version) : "Unknown";
    }

    void GLRendererAPI::BindMesh(std::shared_ptr<Mesh> mesh)
    {
        std::shared_ptr<GLMesh> glMesh = std::static_pointer_cast<GLMesh>(mesh);
        assert(glMesh && glMesh->GetVAO() != 0 && "Invalid GLMesh");
        GLStateCache::BindVertexArray(glMesh->GetVAO());
    }

    void GLRendererAPI::BindPipeline(std::shared_ptr<Pipeline> pipeline)
    {
        std::shared_ptr<GLPipeline> glPipeline = std::static_pointer_cast<GLPipeline>(pipeline);
        glPipeline->Bind();
    }

    void GLRendererAPI::BindMaterial(std::shared_ptr<Material> mat, std::shared_ptr<Shader> shader)
    {
        std::shared_ptr<GLMaterial> glMat = std::static_pointer_cast<GLMaterial>(mat);
        glMat->Bind(shader);
    }

    void GLRendererAPI::BindPassData(const std::shared_ptr<RenderPass> pass, std::shared_ptr<Pipeline> pipeline)
    {
        std::shared_ptr<GLShader> glShader = std::static_pointer_cast<GLShader>(pipeline->GetSpecifications().shader);
        glShader->Bind();

        uint32_t textureSlot = 0;

        for (auto& [name, texture] : pass->customSamplers)
        {
            GLStateCache::BindTextureUnit(textureSlot, texture);

            glShader->SetInt(name, textureSlot);

            textureSlot++;
        }

        for (auto& [name, value] : pass->customUniforms)
        {
            std::visit([&](auto&& v)
            {
                using T = std::decay_t<decltype(v)>;

                if constexpr (std::is_same_v<T, bool>)
                    glShader->SetBool(name, v);

                else if constexpr (std::is_same_v<T, int>)
                    glShader->SetInt(name, v);

                else if constexpr (std::is_same_v<T, float>)
                    glShader->SetFloat(name, v);

                else if constexpr (std::is_same_v<T, glm::vec2>)
                    glShader->SetVec2(name, v);

                else if constexpr (std::is_same_v<T, glm::vec3>)
                    glShader->SetVec3(name, v);

                else if constexpr (std::is_same_v<T, glm::vec4>)
                    glShader->SetVec4(name, v);

                else if constexpr (std::is_same_v<T, glm::mat2>)
                    glShader->SetMat2(name, v);

                else if constexpr (std::is_same_v<T, glm::mat3>)
                    glShader->SetMat3(name, v);

                else if constexpr (std::is_same_v<T, glm::mat4>)
                    glShader->SetMat4(name, v);

            }, value);
        }
    }

    void GLRendererAPI::BindPassData(const std::shared_ptr<RenderPass> pass, std::shared_ptr<Material> material)
    {
        const auto& samplers = material->GetShader()->GetActiveSamplersMap();
        const auto& uniforms = material->GetShader()->GetActiveUniformsMap();

        for (auto& [name, texture] : pass->customSamplers){
            if (samplers.find(name) != samplers.end())
                material->SetTextureParameter(name, texture);
        }

        for (auto& [name, value] : pass->customUniforms){
            if (uniforms.find(name) != uniforms.end())
                material->SetScalarParameter(name, value);
        }
    }

    void GLRendererAPI::DrawIndexed(const std::shared_ptr<Pipeline> pipeline, uint32_t indexCount, uint32_t indexOffset, uint32_t instanceCount)
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::DrawElements);

        if(instanceCount > 1)
        {
            glDrawElementsInstanced(PrimitiveTopologyToGL(pipeline->GetSpecifications().topology), indexCount, GL_UNSIGNED_INT, (void*)(indexOffset * sizeof(uint32_t)), GLsizei(instanceCount));
            return;
        }

        glDrawElements(
            PrimitiveTopologyToGL(pipeline->GetSpecifications().topology),
            indexCount,
            GL_UNSIGNED_INT,
            (void*)(indexOffset * sizeof(uint32_t))
        );
    }

    void GLRendererAPI::DrawInstances(const DrawCommand& command, const std::shared_ptr<Pipeline>& pipeline)
    {
        Shader& shader = *pipeline->GetSpecifications().shader;
        if (!command.instances || !command.instances->buffer || command.instances->Count() == 0 || shader.GetActiveUniformsMap().count("uInstanceFirst") == 0)
            return;
        CulledInstances culled;
        const bool useCulled = m_Scene && m_Scene->GetCulledInstances(command, culled);
        if (!useCulled && command.instanceLod > 0)
            return;
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::DrawElements);
        command.instances->buffer->Bind(InstanceDraw::kBinding);
        if (useCulled)
            culled.visible->Bind(InstanceDraw::kVisibleBinding);
        shader.SetInt("uInstanceFirst", useCulled ? int(culled.firstVisible) : 0);
        shader.SetBool("uInstanceCulled", useCulled);
        if (m_Scene)
        {
            const InstanceFrame& frame = m_Scene->GetInstanceFrame();
            BindInstanceFrame(shader, frame);
            BindInstanceExtras(shader, *command.instances, command.instanceBillboard, frame.eye, glm::vec3(command.modelMatrix[3]));
        }

        // In an occlusion culled pass the arguments are the culling's (already bound), as in Vulkan : they carry the per instance culling's count over, and are
        // zero for what this phase must not draw. The instance culling's own arguments would draw every batch in both phases.
        if (m_IndirectBuffer != 0 && command.cullSlot >= 0)
        {
            glDrawElementsIndirect(PrimitiveTopologyToGL(pipeline->GetSpecifications().topology), GL_UNSIGNED_INT, (const void*)(uintptr_t(command.cullSlot) * 5 * sizeof(uint32_t)));
            return;
        }
        if (useCulled)
        {
            glBindBuffer(GL_DRAW_INDIRECT_BUFFER, culled.args->GetHandle());
            glDrawElementsIndirect(PrimitiveTopologyToGL(pipeline->GetSpecifications().topology), GL_UNSIGNED_INT, (const void*)(uintptr_t(culled.argsSlot) * 5 * sizeof(uint32_t)));
            glBindBuffer(GL_DRAW_INDIRECT_BUFFER, m_IndirectBuffer);
            return;
        }
        DrawIndexed(pipeline, command.indexCount, command.indexOffset, command.instances->Count());
    }

    void GLRendererAPI::SetIndirectDrawBuffer(uint32_t bufferHandle)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        m_IndirectBuffer = bufferHandle;
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, bufferHandle);
    }

    void GLRendererAPI::DrawIndexedIndirect(const std::shared_ptr<Pipeline> pipeline, uint32_t slot)
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::DrawElements);

        // One DrawElementsIndirectCommand (5 x 32-bit) per slot, written by the occlusion-culling compute pass.
        glDrawElementsIndirect(
            PrimitiveTopologyToGL(pipeline->GetSpecifications().topology),
            GL_UNSIGNED_INT,
            (const void*)(uintptr_t)((size_t)slot * 5 * sizeof(uint32_t))
        );
    }

    void GLRendererAPI::DrawSurface(const DrawCommand& command, const std::shared_ptr<Pipeline>& pipeline)
    {
        const SurfaceDraw& surface = *command.surface;
        const bool around = command.surfaceAround || (m_Scene && !m_Scene->IsMainView());
        // After the material : it binds every sampler of the shader, the page atlas too
        const uint32_t instances = BindSurfaceDraw(*this, surface, around ? surface.around : surface.view, *pipeline->GetSpecifications().shader);
        if (instances == 0)
            return;

        glDrawElementsInstanced(PrimitiveTopologyToGL(pipeline->GetSpecifications().topology), GLsizei(command.indexCount), GL_UNSIGNED_INT,
            (void*)(command.indexOffset * sizeof(uint32_t)), GLsizei(instances));
    }

    void GLRendererAPI::BindEmptyVertexArray()
    {
        if (m_EmptyVertexArray == 0)
            glGenVertexArrays(1, &m_EmptyVertexArray);
        GLStateCache::BindVertexArray(m_EmptyVertexArray);
    }

    void GLRendererAPI::DrawFullScreenTriangle()
    {
        BindEmptyVertexArray();
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    bool GLRendererAPI::IsDepthPrepassCandidate(const DrawCommand& command, const RenderPass& pass)
    {
        if (command.fullscreenTri || !command.material || !command.mesh || pass.overridePipeline)
            return false;
        if (command.material->GetOpacity() == Opacity::Translucent)
            return false;

        const std::shared_ptr<Pipeline>& pipeline = command.material->GetPipeline();
        if (!pipeline)
            return false;
        const PipelineSpecifications& specs = pipeline->GetSpecifications();
        if (!specs.depthTest || !specs.depthWrite || specs.blending || specs.polygonMode != PolygonMode::Fill || !specs.shader)
            return false;

        return specs.shader->SupportsDepthPrepass();
    }

    void GLRendererAPI::SetDepthSweep(DepthSweep sweep)
    {
        if (m_Sweep == DepthSweep::Prepass && sweep != DepthSweep::Prepass)
        {
            // The switch is a program uniform, reset it or it stays on for later draws.
            for (const std::shared_ptr<Shader>& shader : m_PrepassShaders)
            {
                std::static_pointer_cast<GLShader>(shader)->Bind();
                shader->SetBool("depthPrepass", false);
            }
            m_PrepassShaders.clear();
        }

        m_Sweep = sweep;

        switch (sweep)
        {
            case DepthSweep::None:
                GLStateCache::SetDepthMode(GLStateCache::DepthMode::Normal);
                GLStateCache::SetColorWrite(true);
                break;
            case DepthSweep::Prepass:
                GLStateCache::SetDepthMode(GLStateCache::DepthMode::Prepass);
                GLStateCache::SetColorWrite(false);
                break;
            case DepthSweep::Equal:
                GLStateCache::SetColorWrite(true);
                break;
        }

        InvalidateStateCache();
    }

    void GLRendererAPI::EnableDepthPrepassSwitch(const std::shared_ptr<Shader>& shader)
    {
        shader->SetBool("depthPrepass", true);
        if (std::find(m_PrepassShaders.begin(), m_PrepassShaders.end(), shader) == m_PrepassShaders.end())
            m_PrepassShaders.push_back(shader);
    }

    void GLRendererAPI::ExecuteDepthOnlyDraw(const DrawCommand& command)
    {
        if (command.mesh && !command.mesh->IsResident())
            return;

        std::shared_ptr<Pipeline> pipeline;
        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::StateBinding);

            BindMesh(command.mesh);

            pipeline = command.material->GetPipeline();
            if (command.skin)
                if (std::shared_ptr<Pipeline> skinned = pipeline->GetVariant("SKINNED"))
                    pipeline = skinned;
            if (command.surface)
                if (std::shared_ptr<Pipeline> tiled = pipeline->GetVariant("TILED_SURFACE"))
                    pipeline = tiled;
            if (command.instances)
                if (std::shared_ptr<Pipeline> instanced = pipeline->GetVariant("INSTANCED"))
                    pipeline = instanced;
            BindPipeline(pipeline);

            std::shared_ptr<Shader> shader = pipeline->GetSpecifications().shader;
            const GLuint program = std::static_pointer_cast<GLShader>(shader)->GetProgram();

            if (GLStateCache::NeedsPassGlobalsUpdate(program, GLStateCache::PassGlobalsKind::DepthSweep))
                EnableDepthPrepassSwitch(shader);
            // A program uniform : a masked material drawn before, in this sweep or in the last frame, may have left it on
            if (m_LastDraw.pipeline != pipeline.get() || m_LastDraw.material)
                shader->SetBool("masked", false);

            if (command.bindCameraState && GLStateCache::NeedsPassGlobalsUpdate(program, GLStateCache::PassGlobalsKind::Camera))
            {
                RenderView currentView;
                if (m_Scene->GetCurrentView(currentView))
                {
                    shader->SetMat4("uProjection", currentView.projection);
                    shader->SetMat4("uView", currentView.view);
                    shader->SetBool("uIsOrtho", currentView.orthographic);
                }
            }

            if (m_LastDraw.pipeline != pipeline.get() || m_LastDraw.modelMatrix != command.modelMatrix)
                shader->SetMat4("model", command.modelMatrix);
            if (command.skin)
                shader->SetInt("uBoneOffset", int(command.skin->gpuOffset));

            m_LastDraw.pass = nullptr;
            m_LastDraw.pipeline = pipeline.get();
            m_LastDraw.material = nullptr;
            m_LastDraw.modelMatrix = command.modelMatrix;
        }

        if (command.indexCount == 0)
            return;

        if (command.material)
            for (const auto& [binding, buffer] : command.material->GetStorageBuffers())
                buffer->Bind(binding);

        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::DrawElements);
        if (command.surface)
            DrawSurface(command, pipeline);
        else if (command.indirectArgs)
        {
            glBindBuffer(GL_DRAW_INDIRECT_BUFFER, command.indirectArgs->GetHandle());
            glDrawElementsIndirect(PrimitiveTopologyToGL(command.material->GetPipeline()->GetSpecifications().topology), GL_UNSIGNED_INT, (const void*)(uintptr_t)command.indirectOffset);
            glBindBuffer(GL_DRAW_INDIRECT_BUFFER, m_IndirectBuffer);
        }
        else if (command.instances)
            DrawInstances(command, pipeline);
        else if (m_IndirectBuffer != 0 && command.cullSlot >= 0)
            DrawIndexedIndirect(command.material->GetPipeline(), (uint32_t)command.cullSlot);
        else
            DrawIndexed(command.material->GetPipeline(), command.indexCount, command.indexOffset);
    }

    void GLRendererAPI::BindLightmap(const DrawCommand& command, const std::shared_ptr<Shader>& shader)
    {
        shader->SetBool("lightmapEnabled", command.lightmapHandle != 0);
        if (command.lightmapHandle != 0)
        {
            shader->SetUVec2("lightmapHandle", uint32_t(command.lightmapHandle & 0xFFFFFFFFu), uint32_t(command.lightmapHandle >> 32));
            shader->SetVec4("lightmapScaleOffset", command.lightmapScaleOffset);

            const LightmapTileHandles& tiles = command.lightmapTileHandles;
            shader->SetBool("lightmapTiled", tiles[0] != 0);
            if (tiles[0] != 0)
            {
                shader->SetUVec2("lightmapHandle1", uint32_t(tiles[0] & 0xFFFFFFFFu), uint32_t(tiles[0] >> 32));
                shader->SetUVec2("lightmapHandle2", uint32_t(tiles[1] & 0xFFFFFFFFu), uint32_t(tiles[1] >> 32));
                shader->SetUVec2("lightmapHandle3", uint32_t(tiles[2] & 0xFFFFFFFFu), uint32_t(tiles[2] >> 32));
            }
        }
    }

    void GLRendererAPI::ExecuteDrawCommand(const DrawCommand &command, const std::shared_ptr<RenderPass> pass)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        if (!command.fullscreenTri && command.mesh && !command.mesh->IsResident())
            return;
        // A masked material needs its textures and uniforms to know where its holes are : in the depth sweep too it takes the whole path below. Its program
        // there is the one made for that (SHARD_DEPTH_ONLY) or, for a shader that has none, the one of the shaded sweep
        const bool depthSweep = m_Sweep == DepthSweep::Prepass;
        if (depthSweep && command.material->GetOpacity() != Opacity::Masked)
        {
            ExecuteDepthOnlyDraw(command);
            return;
        }

        const bool depthEqual = m_Sweep == DepthSweep::Equal && IsDepthPrepassCandidate(command, *pass);
        if (m_Sweep == DepthSweep::Equal)
            GLStateCache::SetDepthMode(depthEqual ? GLStateCache::DepthMode::Equal : GLStateCache::DepthMode::Normal);

        std::shared_ptr<Pipeline> pipeline = nullptr;

        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::StateBinding);

            if(!command.fullscreenTri)
                BindMesh(command.mesh);

            if(pass->overridePipeline)
                pipeline = pass->customPipeline;
            else
            {
                pipeline = command.material->GetPipeline();

                const bool depthOnly = depthSweep && pipeline->GetSpecifications().shader->HasDepthOnlyVariant();
                const std::string variantName = depthOnly ? "SHARD_DEPTH_ONLY" : pass->shaderVariant;
                if(!variantName.empty())
                {
                    if(std::shared_ptr<Pipeline> variant = pipeline->GetVariant(variantName))
                        pipeline = variant;
                }
            }

            const bool alphaTest = pass->alphaTestMasked && !command.fullscreenTri && command.material && command.material->GetOpacity() == Opacity::Masked;
            if(alphaTest)
                if(std::shared_ptr<Pipeline> tested = pipeline->GetVariant("ALPHA_TEST"))
                    pipeline = tested;

            // A posed skinned mesh : the variant of the shader that skins the vertices from the bone palette
            if(command.skin)
                if(std::shared_ptr<Pipeline> skinned = pipeline->GetVariant("SKINNED"))
                    pipeline = skinned;
            // The tiles of a tiled surface are placed by the vertex shader
            if(command.surface)
                if(std::shared_ptr<Pipeline> tiled = pipeline->GetVariant("TILED_SURFACE"))
                    pipeline = tiled;
            if(command.instances && !command.fullscreenTri)
                if(std::shared_ptr<Pipeline> instanced = pipeline->GetVariant("INSTANCED"))
                    pipeline = instanced;
            BindPipeline(pipeline);

            if(!command.fullscreenTri && command.material && command.material->IsDoubleSided())
                GLStateCache::SetCullMode(false, GL_BACK);

            std::shared_ptr<GLShader> glShader = std::static_pointer_cast<GLShader>(pipeline->GetSpecifications().shader);
            GLuint program = glShader->GetProgram();

            const bool bindsMaterial = alphaTest || (pass->bindMaterials && !command.fullscreenTri && command.material);
            const Material* drawMaterial = pass->overridePipeline && !bindsMaterial ? nullptr : command.material.get();
            const bool sameAsLastDraw = !command.fullscreenTri
                && m_LastDraw.pass == pass.get()
                && m_LastDraw.pipeline == pipeline.get()
                && m_LastDraw.material == drawMaterial;

            if(!command.fullscreenTri)
            {
                if(sameAsLastDraw)
                {
                    if(command.modelMatrix != m_LastDraw.modelMatrix)
                        pipeline->GetSpecifications().shader->SetMat4("model", command.modelMatrix);
                    if(command.objectID != m_LastDraw.objectID)
                        pipeline->GetSpecifications().shader->SetInt("objID", command.objectID);
                    if(command.lightmapHandle != m_LastDraw.lightmapHandle || command.lightmapScaleOffset != m_LastDraw.lightmapScaleOffset || command.lightmapTileHandles != m_LastDraw.lightmapTileHandles)
                        BindLightmap(command, pipeline->GetSpecifications().shader);
                }
                else
                {
                    m_Scene->BindWorldState(*this, pipeline->GetSpecifications().shader, command.modelMatrix, command.objectID,
                        GLStateCache::NeedsPassGlobalsUpdate(program, GLStateCache::PassGlobalsKind::World));
                    BindLightmap(command, pipeline->GetSpecifications().shader);
                }

                m_LastDraw.pass = pass.get();
                m_LastDraw.pipeline = pipeline.get();
                m_LastDraw.material = drawMaterial;
                m_LastDraw.modelMatrix = command.modelMatrix;
                m_LastDraw.objectID = command.objectID;
                m_LastDraw.lightmapHandle = command.lightmapHandle;
                m_LastDraw.lightmapScaleOffset = command.lightmapScaleOffset;
                m_LastDraw.lightmapTileHandles = command.lightmapTileHandles;
            }
            else
            {
                m_LastDraw = LastDraw{};
            }

            if(command.skin)
                pipeline->GetSpecifications().shader->SetInt("uBoneOffset", int(command.skin->gpuOffset));

            if(pass->motionVectors && !command.fullscreenTri)
            {
                pipeline->GetSpecifications().shader->SetMat4("previousModel", command.hasPreviousModel ? command.previousModelMatrix : command.modelMatrix);
                if(command.skin)
                    pipeline->GetSpecifications().shader->SetInt("uPrevBoneOffset", int(command.skin->previousGpuOffset));
            }

            if(command.bindCameraState && GLStateCache::NeedsPassGlobalsUpdate(program, GLStateCache::PassGlobalsKind::Camera)){
                RenderView currentView;
                if (m_Scene->GetCurrentView(currentView)) {
                    pipeline->GetSpecifications().shader->SetMat4("uProjection", currentView.projection);
                    pipeline->GetSpecifications().shader->SetMat4("uView", currentView.view);
                    pipeline->GetSpecifications().shader->SetBool("uIsOrtho", currentView.orthographic);
                }
            }

            if(sameAsLastDraw){
            }
            else if(pass->overridePipeline){
                BindPassData(pass, pipeline);
                if(bindsMaterial)
                    BindMaterial(command.material, pipeline->GetSpecifications().shader);
            }
            else{
                m_Scene->BindMaterialScene(command.material, pipeline->GetSpecifications().shader);
                BindPassData(pass, command.material);
                BindMaterial(command.material, pipeline->GetSpecifications().shader);
            }

            // Where the depth sweep had a program of its own, it alone says which pixels of a masked material exist. This one may read another mip level :
            // testing the alpha again would leave pixels that nothing shades. The equal depth test keeps the holes of the material.
            if(depthEqual && !sameAsLastDraw && command.material->GetOpacity() == Opacity::Masked
                && command.material->GetPipeline()->GetSpecifications().shader->HasDepthOnlyVariant())
                pipeline->GetSpecifications().shader->SetBool("masked", false);

            if(depthSweep)
                EnableDepthPrepassSwitch(pipeline->GetSpecifications().shader);
        }

        if(command.material)
            for(const auto& [binding, buffer] : command.material->GetStorageBuffers())
                buffer->Bind(binding);

        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::DrawElements);
        if(command.fullscreenTri){
            if(command.proceduralVertexCount > 0)
            {
                if(command.indirectArgs)
                {
                    BindEmptyVertexArray();
                    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, command.indirectArgs->GetHandle());
                    glDrawArraysIndirect(GL_TRIANGLES, (const void*)(uintptr_t)command.indirectOffset);
                    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, m_IndirectBuffer);
                }
                else if(command.instanceCount > 0)
                {
                    BindEmptyVertexArray();
                    glDrawArraysInstanced(GL_TRIANGLES, 0, GLsizei(command.proceduralVertexCount), GLsizei(command.instanceCount));
                }
            }
            else
                DrawFullScreenTriangle();
        }
        else{
            if (command.indexCount == 0) return;

            if (command.surface)
                DrawSurface(command, pipeline);
            else if (command.indirectArgs)
            {
                glBindBuffer(GL_DRAW_INDIRECT_BUFFER, command.indirectArgs->GetHandle());
                glDrawElementsIndirect(PrimitiveTopologyToGL(pipeline->GetSpecifications().topology), GL_UNSIGNED_INT, (const void*)(uintptr_t)command.indirectOffset);
                glBindBuffer(GL_DRAW_INDIRECT_BUFFER, m_IndirectBuffer);
            }
            else if (command.instances)
                DrawInstances(command, pipeline);
            else if (m_IndirectBuffer != 0 && command.cullSlot >= 0)
                DrawIndexedIndirect(pipeline, (uint32_t)command.cullSlot);
            else
                DrawIndexed(pipeline, command.indexCount, command.indexOffset, command.instanceCount);
        }
    }

    void GLRendererAPI::ExecuteComputeDispatch(const std::shared_ptr<ComputePipeline> pipeline, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        const ComputeLimits& limits = GetComputeLimits();

        uint32_t requested[3] = { groupsX, groupsY, groupsZ };
        uint32_t clamped[3] = { groupsX, groupsY, groupsZ };

        for (int i = 0; i < 3; i++)
        {
            if (limits.maxWorkGroupCount[i] > 0 && requested[i] > limits.maxWorkGroupCount[i])
                clamped[i] = limits.maxWorkGroupCount[i];
        }

        if (clamped[0] != requested[0] || clamped[1] != requested[1] || clamped[2] != requested[2])
        {
            DEBUG_WARNING("Compute dispatch (" + std::to_string(requested[0]) + ", " + std::to_string(requested[1]) + ", " + std::to_string(requested[2]) +
                ") exceeds GL_MAX_COMPUTE_WORK_GROUP_COUNT (" + std::to_string(limits.maxWorkGroupCount[0]) + ", " + std::to_string(limits.maxWorkGroupCount[1]) + ", " + std::to_string(limits.maxWorkGroupCount[2]) +
                "), clamping to fit the driver's limits.");
        }

        std::shared_ptr<GLComputePipeline> glPipeline = std::static_pointer_cast<GLComputePipeline>(pipeline);
        if (!pipeline->GetSpecifications().shader || !pipeline->GetSpecifications().shader->Poll())
            return;
        glPipeline->Bind();
        glDispatchCompute(clamped[0], clamped[1], clamped[2]);
    }

    void GLRendererAPI::ExecuteComputeDispatchIndirect(const std::shared_ptr<ComputePipeline> pipeline, uint32_t bufferHandle, uint32_t offset)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        if (!pipeline || bufferHandle == 0)
            return;

        std::shared_ptr<GLComputePipeline> glPipeline = std::static_pointer_cast<GLComputePipeline>(pipeline);
        if (!pipeline->GetSpecifications().shader || !pipeline->GetSpecifications().shader->Poll())
            return;
        glPipeline->Bind();
        glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, bufferHandle);
        glDispatchComputeIndirect(static_cast<GLintptr>(offset));
        glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    }

    const ComputeLimits& GLRendererAPI::GetComputeLimits()
    {
        if (!m_ComputeLimitsQueried && !RenderThread::Get().IsGraphicsThread())
            RenderThread::Get().Invoke([this] { GetComputeLimits(); });
        if (m_ComputeLimitsQueried)
            return m_ComputeLimits;

        GLint value = 0;

        for (int i = 0; i < 3; i++)
        {
            GLint indexedValue = 0;

            glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, i, &indexedValue);
            m_ComputeLimits.maxWorkGroupCount[i] = static_cast<uint32_t>(indexedValue);

            glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, i, &indexedValue);
            m_ComputeLimits.maxWorkGroupSize[i] = static_cast<uint32_t>(indexedValue);
        }

        glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &value);
        m_ComputeLimits.maxWorkGroupInvocations = static_cast<uint32_t>(value);

        glGetIntegerv(GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, &value);
        m_ComputeLimits.maxSharedMemorySize = static_cast<uint32_t>(value);

        m_ComputeLimitsQueried = true;

        return m_ComputeLimits;
    }

    void GLRendererAPI::PushDebugGroup(const char* name)
    {
        if (GLAD_GL_VERSION_4_3 || GLAD_GL_KHR_debug)
            glPushDebugGroup(GL_DEBUG_SOURCE_APPLICATION, 0, -1, name);
    }

    void GLRendererAPI::PopDebugGroup()
    {
        if (GLAD_GL_VERSION_4_3 || GLAD_GL_KHR_debug)
            glPopDebugGroup();
    }

    void GLRendererAPI::WaitForGPU()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glFinish();
    }

    void GLRendererAPI::MemoryBarrier(MemoryBarrierBit barriers)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        GLbitfield bits = 0;

        if (barriers == MemoryBarrierBit::All)
        {
            bits = GL_ALL_BARRIER_BITS;
        }
        else
        {
            if ((uint32_t)barriers & (uint32_t)MemoryBarrierBit::ShaderStorage)
                bits |= GL_SHADER_STORAGE_BARRIER_BIT;

            if ((uint32_t)barriers & (uint32_t)MemoryBarrierBit::ImageAccess)
                bits |= GL_SHADER_IMAGE_ACCESS_BARRIER_BIT;

            if ((uint32_t)barriers & (uint32_t)MemoryBarrierBit::TextureFetch)
                bits |= GL_TEXTURE_FETCH_BARRIER_BIT;

            if ((uint32_t)barriers & (uint32_t)MemoryBarrierBit::BufferUpdate)
                bits |= GL_BUFFER_UPDATE_BARRIER_BIT;

            if ((uint32_t)barriers & (uint32_t)MemoryBarrierBit::VertexAttribArray)
                bits |= GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT;

            if ((uint32_t)barriers & (uint32_t)MemoryBarrierBit::TextureUpdate)
                bits |= GL_TEXTURE_UPDATE_BARRIER_BIT;

            if ((uint32_t)barriers & (uint32_t)MemoryBarrierBit::Command)
                bits |= GL_COMMAND_BARRIER_BIT;
        }

        if (bits != 0)
            glMemoryBarrier(bits);
    }

    void GLRendererAPI::ToggleMultisampling(const bool on)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        if(on)
            glEnable(GL_MULTISAMPLE);
        else
            glDisable(GL_MULTISAMPLE);
    }
}

namespace Shard::Engine::Rendering{

    bool GLRendererAPI::SupportsBindlessTextures()
    {
        return GLAD_GL_ARB_bindless_texture != 0;
    }

    bool GLRendererAPI::SupportsBlockCompression()
    {
        // BC7 is BPTC (core 4.2), BC4/BC5 are RGTC (core 3.0). glTexStorage2D needs 4.2 as well.
        return GLAD_GL_VERSION_4_2 || (GLAD_GL_ARB_texture_compression_bptc && GLAD_GL_ARB_texture_storage);
    }

    GpuProfiler* GLRendererAPI::GetGpuProfiler()
    {
        if (!m_GpuProfiler)
            m_GpuProfiler = std::make_unique<GLGpuProfiler>();
        return m_GpuProfiler.get();
    }
}
