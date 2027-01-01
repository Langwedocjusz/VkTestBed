#include "Buffer.h"
#include "Pch.h"

#include "Vassert.h"
#include "VkEnums.h"
#include "VkUtils.h"

#include "volk.h"

#include <cstring>

Buffer::Buffer(VulkanContext &ctx, const Buffer::Info &info)
    : Size(info.Size)
    , mCtx(ctx)
{
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size  = info.Size;
    bufferInfo.usage = info.Usage;
    // Hardcoded for now:
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocCreateInfo = {};
    allocCreateInfo.usage                   = VMA_MEMORY_USAGE_AUTO;
    allocCreateInfo.flags                   = info.Flags;

    vmaCreateBuffer(ctx.Allocator, &bufferInfo, &allocCreateInfo, &Handle, &Allocation, &AllocInfo);

    vkutils::SetDebugName(ctx, VK_OBJECT_TYPE_BUFFER, Handle, info.Name);

    // If usage flags include device address - retrieve it:
    if (info.Usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
    {
        VkBufferDeviceAddressInfo addressInfo{
            .sType  = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .pNext  = nullptr,
            .buffer = Handle,
        };
    
        Address = vkGetBufferDeviceAddress(mCtx.Device, &addressInfo);
    }
}

Buffer::~Buffer()
{
    vmaDestroyBuffer(mCtx.Allocator, Handle, Allocation);
}

Buffer::Buffer(Buffer &&other) noexcept
    : Handle(other.Handle)
    , Size(other.Size)
    , Allocation(other.Allocation)
    , AllocInfo(other.AllocInfo)
    , Address(other.Address)
    , mCtx(other.mCtx)
{
    other.Handle     = {};
    other.Size       = {};
    other.Allocation = {};
    other.AllocInfo  = {};
    other.Address    = {};
}

Buffer &Buffer::operator=(Buffer &&other) noexcept
{
    if (this != &other)
    {
        std::swap(Handle, other.Handle);
        std::swap(Size, other.Size);
        std::swap(Allocation, other.Allocation);
        std::swap(AllocInfo, other.AllocInfo);
        std::swap(Address, other.Address);
    }
    return *this;
}

void Buffer::Upload(const void *data, VkDeviceSize size)
{
    vmaCopyMemoryToAllocation(mCtx.Allocator, data, Allocation, 0, size);
}

void Buffer::UploadMapped(const void *data, VkDeviceSize size)
{
    std::memcpy(AllocInfo.pMappedData, data, size);
}

void Buffer::CopyContents(VkCommandBuffer cmd, const Buffer &src, Buffer &dst, size_t size, size_t offset)
{
    VkBufferCopy copyRegion{};
    copyRegion.srcOffset = 0;
    copyRegion.dstOffset = offset;
    copyRegion.size      = size;

    vkCmdCopyBuffer(cmd, src.Handle, dst.Handle, 1, &copyRegion);
}

Buffer Buffer::MakeStaging(VulkanContext &ctx, const Buffer::ThinInfo &info)
{
    using namespace vkenum::buffer_usage;
    using namespace vkenum::alloc_create;

    Info fullInfo{
        // NOTE: String copy
        .Name  = info.Name,
        .Size  = info.Size,
        .Usage = TransferSrc,
        .Flags = HostAccessSequentialWrite | Mapped,
    };

    return Buffer{ctx, fullInfo};
}

Buffer Buffer::MakeMappedUniform(VulkanContext &ctx, const Buffer::ThinInfo &info)
{
    using namespace vkenum::buffer_usage;
    using namespace vkenum::alloc_create;

    Info fullInfo{
        // NOTE: String copy
        .Name  = info.Name,
        .Size  = info.Size,
        .Usage = UniformBuffer,
        .Flags = HostAccessSequentialWrite | Mapped,
    };

    return Buffer{ctx, fullInfo};
}

Buffer Buffer::MakeTransferDST(VulkanContext &ctx, const Info &info, const void *data)
{
    vassert(info.Usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    Buffer ret = Buffer{ctx, info};

    ThinInfo stagingInfo{
        .Name = info.Name + "Staging",
        .Size = info.Size,
    };
    Buffer stagingBuffer = Buffer::MakeStaging(ctx, stagingInfo);

    stagingBuffer.Upload(data, info.Size);

    // TODO: this should probably be done on transfer queue
    // if available:
    ctx.ImmediateSubmitGraphics([&](VkCommandBuffer cmd) { Buffer::CopyContents(cmd, stagingBuffer, ret, info.Size); });

    return ret;
}

Buffer Buffer::MakeVertex(VulkanContext &ctx, const std::string &name, const OpaqueBuffer &buf)
{
    using namespace vkenum::buffer_usage;

    Info info{
        .Name  = name,
        .Size  = buf.Size,
        .Usage = VertexBuffer | TransferDst,
    };

    return MakeTransferDST(ctx, info, buf.Data);
}

Buffer Buffer::MakeVertexStorage(VulkanContext &ctx, const std::string &name, const OpaqueBuffer &buf)
{
    using namespace vkenum::buffer_usage;

    Info info{
        .Name  = name,
        .Size  = buf.Size,
        .Usage = StorageBuffer | ShaderDeviceAddress | TransferDst,
    };

    return MakeTransferDST(ctx, info, buf.Data);
}

Buffer Buffer::MakeIndex(VulkanContext &ctx, const std::string &name, const OpaqueBuffer &buf)
{
    using namespace vkenum::buffer_usage;

    Info info{
        .Name  = name,
        .Size  = buf.Size,
        .Usage = IndexBuffer | TransferDst,
    };

    return MakeTransferDST(ctx, info, buf.Data);
}

Buffer Buffer::MakeIndex(VulkanContext &ctx, const std::string &name, size_t size)
{
    using namespace vkenum::buffer_usage;

    Info info{
        .Name  = name,
        .Size  = size,
        .Usage = IndexBuffer | TransferDst,
    };

    return Buffer{ctx, info};
}