#include "gl_compute_shader.hpp"
#include "engine/renderer/rhi/render_thread.hpp"

#include "engine/renderer/rhi/backends/opengl/gl_utils.hpp"
#include "engine/renderer/rhi/shader/glsl_preprocessor.hpp"

#include "engine/core/diagnostics/logger.hpp"

#include "engine/world/engine.hpp"

#include "engine/renderer/rhi/renderer_api.hpp"

#include <cstring>

namespace Shard::Engine::Rendering{

    void GLComputeShader::CompileErrors(unsigned int shader, const char* type)
    {
        GLint hasCompiled;
        char infoLog[1024];
        if (std::strcmp(type, "PROGRAM") != 0)
        {
            glGetShaderiv(shader, GL_COMPILE_STATUS, &hasCompiled);
            if (hasCompiled == GL_FALSE)
            {
                glGetShaderInfoLog(shader, 1024, NULL, infoLog);
                m_CompileFailed = true;
                DEBUG_ERROR("Couldn't compile shader : " + std::string(type) + "\n" + infoLog);
                return;
            }
        }
        else
        {
            glGetProgramiv(shader, GL_LINK_STATUS, &hasCompiled);
            if (hasCompiled == GL_FALSE)
            {
                glGetProgramInfoLog(shader, 1024, NULL, infoLog);
                m_CompileFailed = true;
                DEBUG_ERROR("Couldn't link shader : " + std::string(type) + "\n" + infoLog);
                return;
            }
        }
    }

    GLComputeShader::GLComputeShader(const Filesystem::Path &path, const std::vector<std::string>& defines, bool async)
    {
        m_Defines = defines;
        if (!path.Exists() || path.IsDirectory())
            return;

        m_FilePath = path.full;

        std::string computeCode = InjectGLSLDefines(ResolveGLSLIncludes(path), defines);
        const char* computeSource = computeCode.c_str();

        const bool parallel = async && GLAD_GL_KHR_parallel_shader_compile;
        if (parallel)
            glMaxShaderCompilerThreadsKHR(0xFFFFFFFFu);

        GLuint computeShader = glCreateShader(GL_COMPUTE_SHADER);
        glShaderSource(computeShader, 1, &computeSource, NULL);
        glCompileShader(computeShader);

        m_Program = glCreateProgram();
        glAttachShader(m_Program, computeShader);
        glLinkProgram(m_Program);

        m_PendingShader = computeShader;
        if (!parallel)
            Finish();
    }

    bool GLComputeShader::Poll()
    {
        if (m_PendingShader == 0)
            return IsValid();

        GLint done = GL_FALSE;
        glGetProgramiv(m_Program, GL_COMPLETION_STATUS_KHR, &done);
        if (done != GL_TRUE)
            return false;

        Finish();
        return IsValid();
    }

    void GLComputeShader::Finish()
    {
        CompileErrors(m_PendingShader, "COMPUTE");
        CompileErrors(m_Program, "PROGRAM");

        glDeleteShader(m_PendingShader);
        m_PendingShader = 0;

        GLint localSize[3] = { 0, 0, 0 };
        glGetProgramiv(m_Program, GL_COMPUTE_WORK_GROUP_SIZE, localSize);
        m_LocalSize[0] = static_cast<uint32_t>(localSize[0]);
        m_LocalSize[1] = static_cast<uint32_t>(localSize[1]);
        m_LocalSize[2] = static_cast<uint32_t>(localSize[2]);

        ValidateLocalSize();

        GLint uniformCount;
        glGetProgramiv(m_Program, GL_ACTIVE_UNIFORMS, &uniformCount);

        GLint maxNameLength;
        glGetProgramiv(m_Program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &maxNameLength);

        std::vector<char> nameData(maxNameLength);

        for (GLint i = 0; i < uniformCount; ++i)
        {
            GLsizei length;
            GLint size;
            GLenum type;

            glGetActiveUniform(m_Program, i, maxNameLength, &length, &size, &type, nameData.data());

            std::string name(nameData.data(), length);

            if (name.rfind("gl_", 0) == 0)
                continue;

            if (auto pos = name.find("[0]"); pos != std::string::npos)
                name.resize(pos);

            GLint location = glGetUniformLocation(m_Program, name.c_str());

            ShaderDataType dataType = ShaderDataType::None;

            switch (type)
            {
                case GL_BOOL:        dataType = ShaderDataType::Bool; break;
                case GL_INT:         dataType = ShaderDataType::Int; break;
                case GL_FLOAT:       dataType = ShaderDataType::Float; break;
                case GL_FLOAT_VEC2:  dataType = ShaderDataType::Vec2; break;
                case GL_FLOAT_VEC3:  dataType = ShaderDataType::Vec3; break;
                case GL_FLOAT_VEC4:  dataType = ShaderDataType::Vec4; break;
                case GL_FLOAT_MAT2:  dataType = ShaderDataType::Mat2; break;
                case GL_FLOAT_MAT3:  dataType = ShaderDataType::Mat3; break;
                case GL_FLOAT_MAT4:  dataType = ShaderDataType::Mat4; break;

                case GL_UNSIGNED_INT:      dataType = ShaderDataType::UInt; break;
                case GL_UNSIGNED_INT_VEC2: dataType = ShaderDataType::UVec2; break;
            }

            if (dataType != ShaderDataType::None)
            {
                if (size > 1)
                {
                    for (int j = 0; j < size; j++)
                    {
                        std::string elementName = name + "[" + std::to_string(j) + "]";
                        GLint elementLocation = glGetUniformLocation(m_Program, elementName.c_str());

                        if (elementLocation == -1)
                            continue;

                        UniformInfo info{
                            elementName,
                            dataType,
                            elementLocation
                        };

                        m_ActiveUniforms.push_back(info);
                        m_ActiveUniformsMap.emplace(elementName, info);
                    }
                }
                else
                {
                    UniformInfo info{
                        name,
                        dataType,
                        location
                    };

                    m_ActiveUniforms.push_back(info);
                    m_ActiveUniformsMap.emplace(name, info);
                }
            }

            ShaderSamplerType samplerType = ShaderSamplerType::None;

            switch (type)
            {
                case GL_SAMPLER_1D:
                case GL_SAMPLER_1D_SHADOW:
                    samplerType = ShaderSamplerType::Texture1D; break;

                case GL_SAMPLER_2D:
                case GL_SAMPLER_2D_SHADOW:
                    samplerType = ShaderSamplerType::Texture2D; break;

                case GL_SAMPLER_3D:
                    samplerType = ShaderSamplerType::Texture3D; break;

                case GL_SAMPLER_CUBE:
                case GL_SAMPLER_CUBE_SHADOW:
                    samplerType = ShaderSamplerType::TextureCube; break;

                case GL_SAMPLER_1D_ARRAY:
                case GL_SAMPLER_1D_ARRAY_SHADOW:
                    samplerType = ShaderSamplerType::Texture1DArray; break;

                case GL_SAMPLER_2D_ARRAY:
                case GL_SAMPLER_2D_ARRAY_SHADOW:
                    samplerType = ShaderSamplerType::Texture2DArray; break;

                case GL_SAMPLER_CUBE_MAP_ARRAY:
                case GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW:
                    samplerType = ShaderSamplerType::TextureCubeArray; break;

                case GL_SAMPLER_2D_MULTISAMPLE:
                    samplerType = ShaderSamplerType::Texture2DMultisample; break;

                case GL_SAMPLER_2D_MULTISAMPLE_ARRAY:
                    samplerType = ShaderSamplerType::Texture2DMultisampleArray; break;
            }

            if (samplerType != ShaderSamplerType::None)
            {
                if (size > 1)
                {
                    for (int j = 0; j < size; j++)
                    {
                        std::string elementName = name + "[" + std::to_string(j) + "]";
                        GLint elementLocation = glGetUniformLocation(m_Program, elementName.c_str());

                        if (elementLocation == -1)
                            continue;

                        GLint binding = -1;
                        glGetUniformiv(m_Program, elementLocation, &binding);

                        SamplerInfo info{
                            elementName,
                            samplerType,
                            binding
                        };

                        m_ActiveSamplers.push_back(info);
                        m_ActiveSamplersMap.emplace(elementName, info);
                    }
                }
                else
                {
                    GLint binding = -1;
                    glGetUniformiv(m_Program, location, &binding);

                    SamplerInfo info{
                        name,
                        samplerType,
                        binding
                    };

                    m_ActiveSamplers.push_back(info);
                    m_ActiveSamplersMap.emplace(name, info);
                }
            }
        }
    }

    void GLComputeShader::ValidateLocalSize()
    {
        const ComputeLimits& limits = RendererAPI::Current()->GetComputeLimits();

        for (int i = 0; i < 3; i++)
        {
            if (limits.maxWorkGroupSize[i] > 0 && m_LocalSize[i] > limits.maxWorkGroupSize[i])
            {
                DEBUG_ERROR("Compute shader " + m_FilePath + " declares a local_size of (" +
                    std::to_string(m_LocalSize[0]) + ", " + std::to_string(m_LocalSize[1]) + ", " + std::to_string(m_LocalSize[2]) +
                    "), which exceeds GL_MAX_COMPUTE_WORK_GROUP_SIZE on this driver (" +
                    std::to_string(limits.maxWorkGroupSize[0]) + ", " + std::to_string(limits.maxWorkGroupSize[1]) + ", " + std::to_string(limits.maxWorkGroupSize[2]) + ").");
                break;
            }
        }

        uint64_t invocations = static_cast<uint64_t>(m_LocalSize[0]) * m_LocalSize[1] * m_LocalSize[2];

        if (limits.maxWorkGroupInvocations > 0 && invocations > limits.maxWorkGroupInvocations)
        {
            DEBUG_ERROR("Compute shader " + m_FilePath + " requires " + std::to_string(invocations) +
                " invocations per work group, which exceeds GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS on this driver (" +
                std::to_string(limits.maxWorkGroupInvocations) + ").");
        }
    }

    bool GLComputeShader::Reload()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        if (m_FilePath.empty())
            return false;

        if (m_PendingShader != 0)
            Finish();

        GLComputeShader fresh{ Filesystem::Path(m_FilePath), m_Defines };
        if (fresh.m_CompileFailed || fresh.m_Program == 0)
            return false;

        GLStateCache::BindProgram(0);

        std::swap(m_Program, fresh.m_Program);
        std::swap(m_LocalSize, fresh.m_LocalSize);
        std::swap(m_ActiveUniforms, fresh.m_ActiveUniforms);
        std::swap(m_ActiveUniformsMap, fresh.m_ActiveUniformsMap);
        std::swap(m_ActiveSamplers, fresh.m_ActiveSamplers);
        std::swap(m_ActiveSamplersMap, fresh.m_ActiveSamplersMap);
        std::swap(m_UnmappedLocations, fresh.m_UnmappedLocations);
        return true;
    }

    void GLComputeShader::Bind()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        GLStateCache::BindProgram(m_Program);
    }

    void GLComputeShader::Unbind()
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        GLStateCache::BindProgram(0);
    }

    std::vector<UniformInfo> GLComputeShader::GetActiveUniforms()
    {
        return m_ActiveUniforms;
    }

    std::vector<SamplerInfo> GLComputeShader::GetActiveSamplers()
    {
        return m_ActiveSamplers;
    }

    const std::unordered_map<std::string, UniformInfo>& GLComputeShader::GetActiveUniformsMap()
    {
        return m_ActiveUniformsMap;
    }

    const std::unordered_map<std::string, SamplerInfo>& GLComputeShader::GetActiveSamplersMap()
    {
        return m_ActiveSamplersMap;
    }

    int32_t GLComputeShader::GetUniformLocationCached(const std::string &name)
    {
        auto it = m_ActiveUniformsMap.find(name);
        if (it != m_ActiveUniformsMap.end())
            return it->second.location;

        if (name.empty() || name.back() != ']')
        {
            auto arrayIt = m_ActiveUniformsMap.find(name + "[0]");
            if (arrayIt != m_ActiveUniformsMap.end())
                return arrayIt->second.location;
        }

        auto [fallbackIt, inserted] = m_UnmappedLocations.try_emplace(name, -1);
        if (inserted)
            fallbackIt->second = glGetUniformLocation(m_Program, name.c_str());

        return fallbackIt->second;
    }

    void GLComputeShader::SetBool(const std::string &name, bool value)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glUniform1i(GetUniformLocationCached(name), (int)value);
    }

    void GLComputeShader::SetInt(const std::string &name, int value)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glUniform1i(GetUniformLocationCached(name), value);
    }

    void GLComputeShader::SetFloat(const std::string &name, float value)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glUniform1f(GetUniformLocationCached(name), value);
    }

    void GLComputeShader::SetVec2(const std::string &name, const glm::vec2 &value)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glUniform2fv(GetUniformLocationCached(name), 1, &value[0]);
    }

    void GLComputeShader::SetVec3(const std::string &name, const glm::vec3 &value)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glUniform3fv(GetUniformLocationCached(name), 1, &value[0]);
    }

    void GLComputeShader::SetVec4(const std::string &name, const glm::vec4 &value)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glUniform4fv(GetUniformLocationCached(name), 1, &value[0]);
    }

    void GLComputeShader::SetMat2(const std::string &name, const glm::mat2 &mat)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glUniformMatrix2fv(GetUniformLocationCached(name), 1, GL_FALSE, &mat[0][0]);
    }

    void GLComputeShader::SetMat3(const std::string &name, const glm::mat3 &mat)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glUniformMatrix3fv(GetUniformLocationCached(name), 1, GL_FALSE, &mat[0][0]);
    }

    void GLComputeShader::SetMat4(const std::string &name, const glm::mat4 &mat)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glUniformMatrix4fv(GetUniformLocationCached(name), 1, GL_FALSE, &mat[0][0]);
    }

    GLComputeShader::~GLComputeShader()
    {
        const uint32_t program = m_Program;
        RenderThread::Get().Post([program] { glDeleteProgram(program); });
    }

}
