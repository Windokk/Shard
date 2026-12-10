#include "gl_mesh.hpp"
#include "engine/renderer/rhi/render_thread.hpp"
#include "engine/renderer/rhi/gpu_memory.hpp"

#include "engine/renderer/rhi/backends/opengl/gl_utils.hpp"

#include "engine/renderer/rhi/shader/shader.hpp"

#include <algorithm>

namespace Shard::Engine::Rendering{
    
    static GLenum ShaderDataTypeToOpenGL(ShaderDataType type)
    {
        switch(type)
        {
            case ShaderDataType::Bool:  
            case ShaderDataType::Int:   return GL_INT;

            case ShaderDataType::Float:
            case ShaderDataType::Vec2:
            case ShaderDataType::Vec3:
            case ShaderDataType::Vec4:
            case ShaderDataType::Mat2:
            case ShaderDataType::Mat3:
            case ShaderDataType::Mat4:
                return GL_FLOAT;

            default:
                return GL_FLOAT;
        }
    }

    void GLMesh::Create(std::vector<uint8_t> vertices, std::vector<uint32_t> indices, const VertexLayout& layout)
    {
        m_Vertices.clear();
        m_Submeshes.clear();
        m_Indices.clear();

        m_Vertices = vertices;
        m_Indices = indices;
        m_Submeshes.push_back({
            0,
            indices.size(),
            vertices.size() / layout.GetStride()
        });

        m_VertexCount = vertices.size() / layout.GetStride();

        m_VertexLayout = layout;

        m_BoundsMin = glm::vec3(std::numeric_limits<float>::max());
        m_BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());

        uint32_t stride = layout.GetStride();
        auto posIt = std::find_if(layout.GetElements().begin(), layout.GetElements().end(),
            [](const VertexElement& e) { return e.name == "aPos"; });

        if (posIt != layout.GetElements().end() && stride > 0)
        {
            uint32_t posOffset = posIt->offset;
            for (size_t i = 0; i < m_VertexCount; i++)
            {
                glm::vec3 pos;
                memcpy(&pos, vertices.data() + i * stride + posOffset, sizeof(glm::vec3));

                m_BoundsMin = glm::min(m_BoundsMin, pos);
                m_BoundsMax = glm::max(m_BoundsMax, pos);
            }
        }

        m_Submeshes[0].boundsMin = m_BoundsMin;
        m_Submeshes[0].boundsMax = m_BoundsMax;

        GenerateGLBuffers();
    }

    void GLMesh::CreateFromFBX(const ufbx_mesh *ufbx_mesh, double scene_unit_meters, ufbx_material_list &ufbx_mats, ufbx_node *mesh_node, COL_RGBA vertexColor)
    {
        CreateFromData(BuildMeshCPUDataFromFBX(ufbx_mesh, scene_unit_meters, ufbx_mats, mesh_node, vertexColor));
    }

    void GLMesh::CreateFromData(const MeshCPUData &data)
    {
        m_Vertices = data.vertices;
        m_Indices = data.indices;
        m_Submeshes = data.submeshes;
        m_LightmapTiles = data.lightmapTiles;
        m_VertexLayout = data.layout;
        m_VertexCount = data.vertices.size() / (data.layout.GetStride() ? data.layout.GetStride() : 1);
        m_BoundsMin = data.boundsMin;
        m_BoundsMax = data.boundsMax;

        GenerateGLBuffers();
    }

    GLMesh::~GLMesh()
    {
        GpuMemory::Add(GpuMemory::Kind::Mesh, -m_GpuBytes);
        const GLuint vao = m_VAO, vbo = m_VBO, ebo = m_EBO;
        RenderThread::Get().Post([vao, vbo, ebo] {
            glDeleteVertexArrays(1, &vao);
            glDeleteBuffers(1, &vbo);
            glDeleteBuffers(1, &ebo);
        });
    }

    void GLMesh::ReleaseBuffers()
    {
        GLStateCache::BindVertexArray(0);
        glDeleteVertexArrays(1, &m_VAO);
        glDeleteBuffers(1, &m_VBO);
        glDeleteBuffers(1, &m_EBO);
        m_VAO = m_VBO = m_EBO = 0;
        GpuMemory::Add(GpuMemory::Kind::Mesh, -m_GpuBytes);
        m_GpuBytes = 0;
    }

    void GLMesh::UploadBuffers(std::vector<uint8_t> vertices, std::vector<uint32_t> indices)
    {
        m_Vertices = std::move(vertices);
        m_Indices = std::move(indices);
        GLStateCache::BindVertexArray(0);
        GenerateGLBuffers();
    }

    void GLMesh::GenerateGLBuffers()
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(GenerateGLBuffers())

        GLint previousVAO = 0;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVAO);

        if (m_VAO)
        {
            glDeleteVertexArrays(1, &m_VAO);
            glDeleteBuffers(1, &m_VBO);
            glDeleteBuffers(1, &m_EBO);

            m_VAO = 0;
            m_VBO = 0;
            m_EBO = 0;
        }

        glGenVertexArrays(1, &m_VAO);
        glGenBuffers(1, &m_VBO);
        glGenBuffers(1, &m_EBO);

        glBindVertexArray(m_VAO);

        glBindBuffer(GL_ARRAY_BUFFER, m_VBO);
        glBufferData(
            GL_ARRAY_BUFFER,
            m_Vertices.size(),
            m_Vertices.data(),
            GL_STATIC_DRAW
        );

        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_EBO);
        glBufferData(
            GL_ELEMENT_ARRAY_BUFFER,
            m_Indices.size() * sizeof(uint32_t),
            m_Indices.data(),
            GL_STATIC_DRAW
        );

        const auto& elements = m_VertexLayout.GetElements();
        uint32_t stride = m_VertexLayout.GetStride();

        for (const auto& element : elements)
        {
            glEnableVertexAttribArray(element.location);

            GLenum glType = GL_FLOAT;

            glType = ShaderDataTypeToOpenGL(element.type);

            glVertexAttribPointer(
                element.location,
                ShaderDataTypeComponentCount(element.type),
                glType,
                GL_FALSE,
                stride,
                (const void*)(uintptr_t)element.offset
            );

        }

        glBindVertexArray(previousVAO);
        glBindBuffer(GL_ARRAY_BUFFER, 0);

        const int64_t bytes = int64_t(m_Vertices.size()) + int64_t(m_Indices.size() * sizeof(uint32_t));
        GpuMemory::Add(GpuMemory::Kind::Mesh, bytes - m_GpuBytes);
        m_GpuBytes = bytes;
        m_VertexBytes = m_Vertices.size();

        FinishCPUData();
    }

    bool GLMesh::ReadBackCPUData(MeshCPUCopy& out)
    {
        return OnGraphicsThread([&]() -> bool {
            if (!m_VBO || !m_EBO)
                return false;

            out.vertices.resize(m_VertexBytes);
            out.indices.resize(m_IndexCount);

            glBindBuffer(GL_COPY_READ_BUFFER, m_VBO);
            glGetBufferSubData(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(out.vertices.size()), out.vertices.data());
            glBindBuffer(GL_COPY_READ_BUFFER, m_EBO);
            glGetBufferSubData(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(out.indices.size() * sizeof(uint32_t)), out.indices.data());
            glBindBuffer(GL_COPY_READ_BUFFER, 0);
            return true;
        });
    }
}