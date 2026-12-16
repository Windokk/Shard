#include "gl_storage_buffer.hpp"
#include "engine/renderer/rhi/render_thread.hpp"
#include "engine/renderer/rhi/gpu_memory.hpp"

#include "engine/renderer/rhi/backends/opengl/gl_utils.hpp"

namespace Shard::Engine::Rendering{

    GLStorageBuffer::GLStorageBuffer(uint32_t size) : m_Size(size)
    {
        glGenBuffers(1, &m_Buffer);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_Buffer);
        glBufferData(GL_SHADER_STORAGE_BUFFER, size, nullptr, GL_DYNAMIC_DRAW);
        GpuMemory::Add(GpuMemory::Kind::Buffer, int64_t(size));
    }

    GLStorageBuffer::~GLStorageBuffer()
    {
        GpuMemory::Add(GpuMemory::Kind::Buffer, -int64_t(m_Size));
        const GLuint buffer = m_Buffer;
        std::vector<Readback> readbacks = std::move(m_Readbacks);
        RenderThread::Get().Post([buffer, readbacks] {
            glDeleteBuffers(1, &buffer);
            for (const Readback& readback : readbacks)
            {
                if (readback.fence)
                    glDeleteSync(static_cast<GLsync>(readback.fence));
                const GLuint staging = readback.staging;
                glDeleteBuffers(1, &staging);
            }
        });
    }

    void GLStorageBuffer::SetData(const void *data, uint32_t size)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_Buffer);

        if (size == m_Size)
        {
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, size, data);
        }
        else
        {
            glBufferData(GL_SHADER_STORAGE_BUFFER, size, data, GL_DYNAMIC_DRAW);
            GpuMemory::Add(GpuMemory::Kind::Buffer, int64_t(size) - int64_t(m_Size));
            m_Size = size;
        }
    }

    void GLStorageBuffer::SetSubData(const void* data, uint32_t size, uint32_t offset)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        if (!data || size == 0)
            return;
        if ((uint64_t)offset + (uint64_t)size > (uint64_t)m_Size)
        {
            DEBUG_ERROR("SetSubData range [" + std::to_string(offset) + ", " + std::to_string(uint64_t(offset) + size) + ") exceeds storage buffer size (" + std::to_string(m_Size) + ") - nothing was written.");
            return;
        }

        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_Buffer);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, offset, size, data);
    }

    void GLStorageBuffer::Fill(uint32_t value, uint32_t offset, uint32_t size)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        if (offset > m_Size)
            return;
        if (size == kToEnd || (uint64_t)offset + (uint64_t)size > (uint64_t)m_Size)
            size = m_Size - offset;
        if (size == 0 || (offset % 4) != 0 || (size % 4) != 0)
        {
            if (size != 0)
                DEBUG_ERROR("Fill needs an offset and a size that are multiples of 4 (" + std::to_string(offset) + ", " + std::to_string(size) + ") - nothing was written.");
            return;
        }

        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_Buffer);
        glClearBufferSubData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, offset, size, GL_RED_INTEGER, GL_UNSIGNED_INT, &value);
    }

    void GLStorageBuffer::CopyFrom(const StorageBuffer& source, uint32_t srcOffset, uint32_t dstOffset, uint32_t size)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        if (size == 0)
            return;
        if ((uint64_t)srcOffset + (uint64_t)size > (uint64_t)source.GetSize() || (uint64_t)dstOffset + (uint64_t)size > (uint64_t)m_Size)
        {
            DEBUG_ERROR("CopyFrom range exceeds a storage buffer (source " + std::to_string(source.GetSize()) + " bytes, destination " + std::to_string(m_Size) + " bytes) - nothing was copied.");
            return;
        }

        glBindBuffer(GL_COPY_READ_BUFFER, source.GetHandle());
        glBindBuffer(GL_COPY_WRITE_BUFFER, m_Buffer);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, srcOffset, dstOffset, size);
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    }

    uint32_t GLStorageBuffer::RequestReadback(uint32_t offset, uint32_t size)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        if (size == 0 || (uint64_t)offset + (uint64_t)size > (uint64_t)m_Size)
            return 0;

        Readback readback;
        readback.ticket = m_NextTicket++;
        readback.size = size;

        GLuint staging = 0;
        glGenBuffers(1, &staging);
        glBindBuffer(GL_COPY_WRITE_BUFFER, staging);
        glBufferData(GL_COPY_WRITE_BUFFER, size, nullptr, GL_STREAM_READ);
        glBindBuffer(GL_COPY_READ_BUFFER, m_Buffer);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, offset, 0, size);
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

        readback.staging = staging;
        readback.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        glFlush();

        if (m_Readbacks.size() >= kMaxPendingReadbacks)
        {
            ReleaseReadback(m_Readbacks.front());
            m_Readbacks.erase(m_Readbacks.begin());
        }
        m_Readbacks.push_back(readback);
        return readback.ticket;
    }

    bool GLStorageBuffer::PollReadback(uint32_t ticket, void* out)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        for (size_t i = 0; i < m_Readbacks.size(); i++)
        {
            Readback& readback = m_Readbacks[i];
            if (readback.ticket != ticket)
                continue;

            const GLenum status = glClientWaitSync(static_cast<GLsync>(readback.fence), 0, 0);
            if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
                return false;

            if (out)
            {
                glBindBuffer(GL_COPY_READ_BUFFER, readback.staging);
                glGetBufferSubData(GL_COPY_READ_BUFFER, 0, readback.size, out);
                glBindBuffer(GL_COPY_READ_BUFFER, 0);
            }

            ReleaseReadback(readback);
            m_Readbacks.erase(m_Readbacks.begin() + i);
            return true;
        }
        return false;
    }

    void GLStorageBuffer::ReleaseReadback(Readback& readback)
    {
        if (readback.fence)
            glDeleteSync(static_cast<GLsync>(readback.fence));
        const GLuint staging = readback.staging;
        glDeleteBuffers(1, &staging);
        readback.fence = nullptr;
        readback.staging = 0;
    }

    void GLStorageBuffer::GetData(void* outData, uint32_t size, uint32_t offset) const
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        if ((uint64_t)offset + (uint64_t)size > (uint64_t)m_Size)
        {
            DEBUG_ERROR("GetData range [" + std::to_string(offset) + ", " + std::to_string(offset + size) + ") exceeds storage buffer size (" + std::to_string(m_Size) + ") - buffer was not read back.");
            return;
        }

        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_Buffer);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, offset, size, outData);
    }

    void GLStorageBuffer::Bind(uint32_t binding)
    {
        SHARD_ASSERT_GRAPHICS_THREAD();
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, m_Buffer);
    }

}