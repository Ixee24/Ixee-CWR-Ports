#include <PoseidonVK/TextureVK.hpp>
#include <PoseidonVK/TextBankVK.hpp>
#include <PoseidonVK/EngineVK.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/Graphics/Core/MipmapLayout.hpp>
#include <Poseidon/Graphics/Textures/PAADecoder.hpp>
#include <Poseidon/IO/FileServer.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include "../../../thirdparty/bcdec.h"
#include <algorithm>
#include <vector>
#include <cstring>

namespace Poseidon {

int SurfaceInfoVK::_nextId = 1;

int SurfaceInfoVK::CalculateSize(const TextureDescVK& desc, Poseidon::PacFormat format, int totalSize)
{
    if (totalSize > 0)
        return totalSize;
    int bpp = (format == PacFormat::PacDXT1) ? 4 : 
              (format == PacFormat::PacDXT5) ? 8 : 32;
    int size = 0;
    int w = desc.w;
    int h = desc.h;
    for (int i = 0; i < desc.nMipmaps; i++)
    {
        size += (w * h * bpp) / 8;
        if (w > 1) w /= 2;
        if (h > 1) h /= 2;
    }
    return size;
}

int SurfaceInfoVK::CreateSurface(const TextureDescVK& desc, Poseidon::PacFormat format, int totalSize)
{
    if (_image != VK_NULL_HANDLE)
        Free(true);
    _id = _nextId++;
    _w = desc.w;
    _h = desc.h;
    _nMipmaps = desc.nMipmaps;
    _format = format;
    _totalSize = CalculateSize(desc, format, totalSize);
    _usedSize = _totalSize;

    EngineVK* engine = static_cast<EngineVK*>(Poseidon::GEngine);
    TextBankVK* bank = static_cast<TextBankVK*>(engine->TextBank());
    
    return bank->CreateGPUSurface(*this, desc, format, totalSize);
}

void SurfaceInfoVK::Free(bool lastRef, int refValue)
{
    if (_id > 0)
    {
        if (EngineVK* engine = static_cast<EngineVK*>(Poseidon::GEngine))
            engine->_textureRegistry.erase(_id);
    }
    if (_image != VK_NULL_HANDLE)
    {
        EngineVK* engine = static_cast<EngineVK*>(Poseidon::GEngine);
        if (engine && engine->_vmaAllocator)
        {
            engine->DeferImageDestroy(_image, _imageView, _allocation);
        }
        _image = VK_NULL_HANDLE;
        _imageView = VK_NULL_HANDLE;
        _allocation = VK_NULL_HANDLE;
    }
}

void EngineVK::DeferImageDestroy(VkImage image, VkImageView view, VmaAllocation alloc)
{
    if (_device == VK_NULL_HANDLE || !_vmaAllocator)
        return;
    _deferredImageDestroys[_currentFrame].push_back({image, view, alloc});
}

void EngineVK::DeferUploadDestroy(VkCommandBuffer cb, VkBuffer buffer, VmaAllocation alloc)
{
    if (_device == VK_NULL_HANDLE || !_vmaAllocator)
        return;
    _deferredUploadDestroys[_currentFrame].push_back({cb, buffer, alloc});
}

void EngineVK::FlushDeferredImageDestroys(int frameSlot)
{
    auto& list = _deferredImageDestroys[frameSlot];
    for (const auto& d : list)
    {
        if (d.view != VK_NULL_HANDLE)
            vkDestroyImageView(_device, d.view, nullptr);
        if (d.image != VK_NULL_HANDLE && _vmaAllocator)
            vmaDestroyImage(_vmaAllocator, d.image, d.alloc);
    }
    list.clear();

    auto& ulist = _deferredUploadDestroys[frameSlot];
    for (const auto& u : ulist)
    {
        if (u.cb != VK_NULL_HANDLE && _commandPool != VK_NULL_HANDLE)
            vkFreeCommandBuffers(_device, _commandPool, 1, &u.cb);
        if (u.buffer != VK_NULL_HANDLE && _vmaAllocator)
            vmaDestroyBuffer(_vmaAllocator, u.buffer, u.alloc);
    }
    ulist.clear();
}

TextureVK::TextureVK()
    : _iFactor(0), _isDetail(false), _useDetail(false), _initialized(false), _maxSize(4096),
      _nMipmaps(0), _alphaClass(-1), _largestUsed(-1), _smallLoaded(-1), _levelLoaded(-1),
      _levelNeededThisFrame(-1), _levelNeededLastFrame(-1), _inUse(0), _cache(nullptr)
{
}

TextureVK::~TextureVK()
{
    ReleaseMemory();
}

static bool IsVkFormatSampledSupported(VkPhysicalDevice dev, VkFormat fmt)
{
    if (dev == VK_NULL_HANDLE)
        return true;
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(dev, fmt, &props);
    const VkFormatFeatureFlags req = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    return (props.optimalTilingFeatures & req) == req;
}

static VkFormat ResolveNativeVkFormat(PacFormat dFormat)
{
    if (dFormat == PacFormat::PacARGB1555)
        return VK_FORMAT_A1R5G5B5_UNORM_PACK16;
    if (dFormat == PacFormat::PacRGB565)
        return VK_FORMAT_R5G6B5_UNORM_PACK16;
    if (dFormat == PacFormat::PacARGB4444)
        return VK_FORMAT_R8G8B8A8_UNORM; // Vulkan has no standard A4R4G4B4; decoded to RGBA8.
    if (dFormat == PacFormat::PacAI88)
        return VK_FORMAT_R8G8_UNORM;
    return VK_FORMAT_B8G8R8A8_UNORM; // PacARGB8888
}

static void ConvertPacked16ToRGBA8(PacFormat fmt, const uint16_t* src, uint8_t* dst, int pixels)
{
    for (int i = 0; i < pixels; ++i)
    {
        const uint16_t p = src[i];
        uint8_t r = 0, g = 0, b = 0, a = 255;
        if (fmt == PacFormat::PacARGB1555)
        {
            a = (p & 0x8000u) ? 255 : 0;
            r = static_cast<uint8_t>(((p >> 10) & 0x1Fu) * 255u / 31u);
            g = static_cast<uint8_t>(((p >> 5) & 0x1Fu) * 255u / 31u);
            b = static_cast<uint8_t>((p & 0x1Fu) * 255u / 31u);
        }
        else if (fmt == PacFormat::PacRGB565)
        {
            r = static_cast<uint8_t>(((p >> 11) & 0x1Fu) * 255u / 31u);
            g = static_cast<uint8_t>(((p >> 5) & 0x3Fu) * 255u / 63u);
            b = static_cast<uint8_t>((p & 0x1Fu) * 255u / 31u);
        }
        else // PacARGB4444
        {
            a = static_cast<uint8_t>(((p >> 12) & 0xFu) * 17u);
            r = static_cast<uint8_t>(((p >> 8) & 0xFu) * 17u);
            g = static_cast<uint8_t>(((p >> 4) & 0xFu) * 17u);
            b = static_cast<uint8_t>((p & 0xFu) * 17u);
        }
        dst[i * 4 + 0] = r;
        dst[i * 4 + 1] = g;
        dst[i * 4 + 2] = b;
        dst[i * 4 + 3] = a;
    }
}

void TextureVK::InitDesc(TextureDescVK& desc, int levelMin, bool enableDXT)
{
    desc.w = _mipmaps[levelMin]._w;
    desc.h = _mipmaps[levelMin]._h;
    desc.nMipmaps = std::max(1, _nMipmaps - levelMin);
    
    PacFormat dFormat = _mipmaps[levelMin].DstFormat();
    const bool isDXT = (dFormat >= PacFormat::PacDXT1 && dFormat <= PacFormat::PacDXT5);
    EngineVK* engine = static_cast<EngineVK*>(Poseidon::GEngine);
    const bool allowBC = enableDXT && (!engine || engine->SupportsBC());
    desc.compressed = allowBC && isDXT;

    if (desc.compressed)
    {
        if (dFormat == PacFormat::PacDXT1)
            desc.format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        else if (dFormat == PacFormat::PacDXT2 || dFormat == PacFormat::PacDXT3)
            desc.format = VK_FORMAT_BC2_UNORM_BLOCK;
        else
            desc.format = VK_FORMAT_BC3_UNORM_BLOCK;
    }
    else if (isDXT)
    {
        // Software-decoded via bcdec to RGBA8 when hardware BC compression is unavailable.
        desc.format = VK_FORMAT_R8G8B8A8_UNORM;
    }
    else
    {
        const VkFormat nativeFmt = ResolveNativeVkFormat(dFormat);
        const bool isPacked16 = (dFormat == PacFormat::PacARGB1555 || dFormat == PacFormat::PacRGB565);
        if (dFormat == PacFormat::PacARGB4444 ||
            (isPacked16 && engine && !IsVkFormatSampledSupported(engine->_physicalDevice, nativeFmt)))
            desc.format = VK_FORMAT_R8G8B8A8_UNORM;
        else
            desc.format = nativeFmt;
    }
}

int TextureVK::LoadLevels(int levelMin)
{
    if (levelMin < 0)
        return 0;
    if (levelMin >= _nMipmaps)
        levelMin = _nMipmaps - 1;
    if (levelMin < 0)
        return -1;

   LOG_INFO(Graphics, "[TextureVK::LoadLevels] Name: {} | Requested levelMin: {} | Current _levelLoaded: {}", 
            GetName() ? static_cast<const char*>(GetName()) : "Unknown", levelMin, _levelLoaded);
    if (_levelLoaded >= 0 && _levelLoaded <= levelMin)
        return 0;
        
    TextureDescVK desc;
    InitDesc(desc, levelMin, true);
    
    _surface.CreateSurface(desc, _src->GetFormat(), TotalSize(levelMin));
    EngineVK* engine = static_cast<EngineVK*>(Poseidon::GEngine);
    if (engine)
    {
        engine->_textureRegistry[_surface.GetCreationID()] = this;
    }
    int ret = UploadToGPU(_surface, levelMin);
    
    _levelLoaded = levelMin;
    _initialized = true;
    
    return ret;
}

int TextureVK::UploadToGPU(SurfaceInfoVK& surface, int levelMin)
{
    if (!_src)
    {
        LOG_ERROR(Graphics, "No texture source for upload");
        return -1;
    }

    VkImage image = surface.GetImage();
    if (image == VK_NULL_HANDLE)
        return -1;

    EngineVK* engine = static_cast<EngineVK*>(Poseidon::GEngine);
    VkDevice device = engine->_device;
    VkQueue queue = engine->_graphicsQueue;
    VkCommandPool pool = engine->_commandPool;
    VmaAllocator allocator = engine->_vmaAllocator;

    PacFormat sharedFmt = _mipmaps[levelMin].DstFormat();
    const bool decodeDXT = (sharedFmt >= PacFormat::PacDXT1 && sharedFmt <= PacFormat::PacDXT5) &&
                           (!engine || !engine->SupportsBC());
    const bool isPacked16 = (sharedFmt == PacFormat::PacARGB1555 || sharedFmt == PacFormat::PacRGB565);
    const bool decode16ToRGBA = (sharedFmt == PacFormat::PacARGB4444) ||
                                (isPacked16 && engine &&
                                 !IsVkFormatSampledSupported(engine->_physicalDevice, ResolveNativeVkFormat(sharedFmt)));

    int totalSize = 0;
    if (decodeDXT || decode16ToRGBA)
    {
        for (int i = levelMin; i < _nMipmaps; i++)
            totalSize += _mipmaps[i]._w * _mipmaps[i]._h * 4;
    }
    else
    {
        totalSize = TotalSize(levelMin);
    }
    if (totalSize <= 0)
        return -1;

    VkBuffer stagingBuffer = VK_NULL_HANDLE;
    VmaAllocation stagingAllocation = VK_NULL_HANDLE;

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = totalSize;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_CPU_ONLY;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

    VmaAllocationInfo stagingAllocInfo{};
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &stagingBuffer, &stagingAllocation, &stagingAllocInfo) != VK_SUCCESS)
    {
        LOG_ERROR(Graphics, "VK: Failed to create staging buffer for texture upload");
        return -1;
    }

    uint8_t* mappedData = static_cast<uint8_t*>(stagingAllocInfo.pMappedData);
    if (!mappedData)
    {
        if (vmaMapMemory(allocator, stagingAllocation, reinterpret_cast<void**>(&mappedData)) != VK_SUCCESS)
        {
            LOG_ERROR(Graphics, "VK: Failed to map staging buffer memory");
            vmaDestroyBuffer(allocator, stagingBuffer, stagingAllocation);
            return -1;
        }
    }

    std::vector<VkBufferImageCopy> bufferCopyRegions;
    VkDeviceSize currentOffset = 0;
    std::vector<uint8_t> dxtScratch;

    for (int i = levelMin; i < _nMipmaps; i++)
    {
        PacLevelMem& mip = _mipmaps[i];
        int aLevel = i - levelMin;

        const auto layout = Poseidon::render::mipmap::ComputeLayout(sharedFmt, mip._w, mip._h);
        const bool expandToRGBA = decodeDXT || decode16ToRGBA;
        int uploadSize = expandToRGBA ? (mip._w * mip._h * 4) : layout.dataSize;

        if (decodeDXT)
        {
            dxtScratch.resize(layout.dataSize);
            int ret = _src->GetMipmapData(dxtScratch.data(), mip, i);
            if (!ret)
            {
                std::memset(mappedData + currentOffset, 0, uploadSize);
                LOG_WARN(Graphics, "VK: Cannot load mipmap {} level {}", static_cast<const char*>(GetName()), i);
            }
            else
            {
                const int blockW = (mip._w + 3) / 4;
                const int blockH = (mip._h + 3) / 4;
                const int blockSize = (sharedFmt == PacFormat::PacDXT1) ? 8 : 16;
                const uint8_t* src = dxtScratch.data();
                uint8_t* dstMip = mappedData + currentOffset;
                const int dstStride = mip._w * 4;

                for (int by = 0; by < blockH; ++by)
                {
                    for (int bx = 0; bx < blockW; ++bx)
                    {
                        uint8_t rgba[64];
                        if (sharedFmt == PacFormat::PacDXT1)
                            bcdec_bc1(src, rgba, 16);
                        else if (sharedFmt == PacFormat::PacDXT2 || sharedFmt == PacFormat::PacDXT3)
                            bcdec_bc2(src, rgba, 16);
                        else
                            bcdec_bc3(src, rgba, 16);
                        src += blockSize;

                        const int copyW = std::min(4, mip._w - bx * 4);
                        const int copyH = std::min(4, mip._h - by * 4);
                        for (int py = 0; py < copyH; ++py)
                        {
                            uint8_t* dstRow = dstMip + (by * 4 + py) * dstStride + (bx * 4) * 4;
                            std::memcpy(dstRow, &rgba[py * 16], static_cast<size_t>(copyW * 4));
                        }
                    }
                }
            }
        }
        else if (decode16ToRGBA)
        {
            dxtScratch.resize(layout.dataSize);
            int ret = _src->GetMipmapData(dxtScratch.data(), mip, i);
            if (!ret)
            {
                std::memset(mappedData + currentOffset, 0, uploadSize);
                LOG_WARN(Graphics, "VK: Cannot load mipmap {} level {}", static_cast<const char*>(GetName()), i);
            }
            else
            {
                ConvertPacked16ToRGBA8(sharedFmt, reinterpret_cast<const uint16_t*>(dxtScratch.data()),
                                       mappedData + currentOffset, mip._w * mip._h);
            }
        }
        else
        {
            int ret = _src->GetMipmapData(mappedData + currentOffset, mip, i);
            if (_interpolate)
            {
                PoseidonAssert(_interpolate->_nMipmaps == _nMipmaps);
                PacLevelMem& imip = _interpolate->_mipmaps[i];

                std::vector<short> imem(imip._w * imip._h);
                _interpolate->_src->GetMipmapData(imem.data(), imip, i);
                mip.Interpolate(mappedData + currentOffset, imem.data(), imip, _iFactor);
            }
            if (!ret)
            {
                std::memset(mappedData + currentOffset, 0, uploadSize);
                LOG_WARN(Graphics, "VK: Cannot load mipmap {} level {}", static_cast<const char*>(GetName()), i);
            }
        }

        VkBufferImageCopy region{};
        region.bufferOffset = currentOffset;
        region.bufferRowLength = 0;
        region.bufferImageHeight = 0;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = aLevel;
        region.imageSubresource.baseArrayLayer = 0;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = {0, 0, 0};
        region.imageExtent = {
            static_cast<uint32_t>(mip._w),
            static_cast<uint32_t>(mip._h),
            1
        };

        bufferCopyRegions.push_back(region);
        currentOffset += uploadSize;
    }

    vmaFlushAllocation(allocator, stagingAllocation, 0, totalSize);
    if (!stagingAllocInfo.pMappedData)
    {
        vmaUnmapMemory(allocator, stagingAllocation);
    }

    VkCommandBufferAllocateInfo cmdAllocInfo{};
    cmdAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmdAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAllocInfo.commandPool = pool;
    cmdAllocInfo.commandBufferCount = 1;

    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device, &cmdAllocInfo, &cb) != VK_SUCCESS)
    {
        LOG_ERROR(Graphics, "VK: Failed to allocate command buffer for texture copy");
        vmaDestroyBuffer(allocator, stagingBuffer, stagingAllocation);
        return -1;
    }

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &beginInfo);

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = surface._nMipmaps;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

    vkCmdCopyBufferToImage(cb, stagingBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(bufferCopyRegions.size()), bufferCopyRegions.data());

    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

    vkEndCommandBuffer(cb);

    LOG_INFO(Graphics, "[TextureVK::UploadToGPU] Submitting copy to queue for {} | Total Size: {} | Regions: {}", 
            GetName() ? static_cast<const char*>(GetName()) : "Unknown", totalSize, bufferCopyRegions.size());

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cb;

    if (vkQueueSubmit(queue, 1, &submitInfo, VK_NULL_HANDLE) != VK_SUCCESS)
    {
        LOG_ERROR(Graphics, "VK: Failed to submit texture copy command buffer");
        vkFreeCommandBuffers(device, pool, 1, &cb);
        vmaDestroyBuffer(allocator, stagingBuffer, stagingAllocation);
        return -1;
    }

    if (engine->_frameOpen)
    {
        engine->DeferUploadDestroy(cb, stagingBuffer, stagingAllocation);
    }
    else
    {
        vkQueueWaitIdle(queue);
        vkFreeCommandBuffers(device, pool, 1, &cb);
        vmaDestroyBuffer(allocator, stagingBuffer, stagingAllocation);
    }

    return totalSize;
}

void TextureVK::ReleaseMemory(bool store)
{
    if (_surface.GetImage())
    {
        _surface.Free(true);
    }
    _levelLoaded = -1;
    MemoryReleased();
}

void TextureVK::ReuseMemory(SurfaceInfoVK& surf)
{
    ReleaseMemory();
    _surface = surf;
    surf.SetHandles(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE);
}

void TextureVK::MemoryReleased()
{
    _initialized = false;
}

Poseidon::AlphaStats::Kind TextureVK::ScanTopMipAlphaClass()
{
    if (!_src)
        return Poseidon::AlphaStats::Opaque;

    QIFStream in;
    GFileServer->Open(in, Name());
    const int size = in.fail() ? 0 : in.rest();
    if (size <= 0)
        return Poseidon::AlphaStats::Opaque;

    std::vector<char> fileData(static_cast<size_t>(size));
    in.read(fileData.data(), size);

    const char* name = Name();
    const size_t len = name ? std::strlen(name) : 0;
    const bool isPaa = len >= 4 && (name[len - 1] == 'a' || name[len - 1] == 'A');

    const Poseidon::DecodedImage img = Poseidon::DecodePAABuffer(fileData.data(), static_cast<size_t>(size), isPaa);
    if (!img.valid())
        return Poseidon::AlphaStats::Opaque;

    return Poseidon::ClassifyAlpha(img.rgba.data(), static_cast<size_t>(img.width) * static_cast<size_t>(img.height))
        .kind;
}

int TextureVK::TotalSize(int levelMin) const
{
    int size = 0;
    if (_src)
    {
        for (int i = levelMin; i < _src->GetMipmapCount(); i++)
            size += _mipmaps[i].Size();
    }
    return size;
}

void TextureVK::ReleaseSmall(bool store)
{
    if (_smallSurface.GetImage())
    {
        _smallSurface.Free(true);
    }
    _smallLoaded = -1;
}

int TextureVK::LoadSmall()
{
    if (!_src)
        return -1;
    return LoadLevels(_src->GetMipmapCount() - 1);
}

void TextureVK::SetMaxSize(int size)
{
    _maxSize = size;
}

void TextureVK::SetMultitexturing(int type)
{
}

bool TextureVK::VerifyChecksum(const Poseidon::MipInfo& mip) const
{
    return true;
}

// Sample a pixel from the source image. The scene derives the sky and fog
// colors from this (skyTexture->GetPixel), so the old stub returning black made
// the fog color black and fogged the sky and distance to black. Mirrors the
// GLES backend; falls back to white (never black) if the source is unavailable.
Poseidon::Color TextureVK::GetPixel(int level, float u, float v) const
{
    if (!_src || _nMipmaps <= 0)
        return HWhite;
    if (level < 0)
        level = 0;
    if (level >= _nMipmaps)
        level = _nMipmaps - 1;
    PacLevelMem mip = _mipmaps[level];
    if (mip._h <= 0 || mip._pitch <= 0)
        return HWhite;
    std::vector<char> mem(static_cast<size_t>(mip._pitch) * mip._h);
    _src->GetMipmapData(mem.data(), mip, level);
    return Color(mip.GetPixel(mem.data(), u, v));
}

int TextureVK::AWidth(int level) const { return _surface._w > 0 ? _surface._w : (_src ? _mipmaps[0]._w : 0); }
int TextureVK::AHeight(int level) const { return _surface._h > 0 ? _surface._h : (_src ? _mipmaps[0]._h : 0); }
int TextureVK::Size() const { return _surface._usedSize; }

bool TextureVK::InitFromRGBA(int w, int h, const void* rgba, uint32_t size, bool mipmap)
{
    if (!rgba)
        return false;

    _initialized = true;
    _dynamicMipmapped = mipmap;

    int maxLevel = 0;
    if (mipmap)
    {
        int dim = w > h ? w : h;
        while (dim > 1)
        {
            dim >>= 1;
            maxLevel++;
        }
    }
    _nMipmaps = maxLevel + 1;
    _mipmaps[0]._w = static_cast<short>(w);
    _mipmaps[0]._h = static_cast<short>(h);
    _mipmaps[0]._pitch = static_cast<short>(w * 4);
    _maxSize = w > h ? w : h;

    TextureDescVK desc;
    desc.w = w;
    desc.h = h;
    desc.nMipmaps = _nMipmaps;
    desc.format = VK_FORMAT_R8G8B8A8_UNORM;
    desc.compressed = false;

    _surface.CreateSurface(desc, PacFormat::PacARGB8888);
    EngineVK* engine = static_cast<EngineVK*>(Poseidon::GEngine);
    if (engine)
    {
        engine->_textureRegistry[_surface.GetCreationID()] = this;
    }

    UpdateRGBA(rgba, size);

    _levelLoaded = 0;
    _smallLoaded = 0;
    _largestUsed = 0;

    return true;
}

void TextureVK::UpdateRGBA(const void* rgba, uint32_t size)
{
    VkImage image = _surface.GetImage();
    if (image == VK_NULL_HANDLE || !rgba)
        return;

    EngineVK* engine = static_cast<EngineVK*>(Poseidon::GEngine);
    VkDevice device = engine->_device;
    VkQueue queue = engine->_graphicsQueue;
    VkCommandPool pool = engine->_commandPool;
    VmaAllocator allocator = engine->_vmaAllocator;

    VkBuffer stagingBuffer = VK_NULL_HANDLE;
    VmaAllocation stagingAllocation = VK_NULL_HANDLE;

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_CPU_ONLY;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

    VmaAllocationInfo stagingAllocInfo{};
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &stagingBuffer, &stagingAllocation, &stagingAllocInfo) != VK_SUCCESS)
    {
        LOG_ERROR(Graphics, "VK: Failed to create staging buffer for dynamic texture update");
        return;
    }

    if (stagingAllocInfo.pMappedData)
    {
        std::memcpy(stagingAllocInfo.pMappedData, rgba, size);
    }
    else
    {
        void* mapped = nullptr;
        if (vmaMapMemory(allocator, stagingAllocation, &mapped) == VK_SUCCESS)
        {
            std::memcpy(mapped, rgba, size);
            vmaUnmapMemory(allocator, stagingAllocation);
        }
    }

    VkCommandBufferAllocateInfo cmdAllocInfo{};
    cmdAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmdAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAllocInfo.commandPool = pool;
    cmdAllocInfo.commandBufferCount = 1;

    VkCommandBuffer cb = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device, &cmdAllocInfo, &cb);

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &beginInfo);

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.image = image;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = 1;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

    VkBufferImageCopy region{};
    region.bufferOffset = 0;
    region.bufferRowLength = 0;
    region.bufferImageHeight = 0;
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.mipLevel = 0;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;
    region.imageOffset = {0, 0, 0};
    region.imageExtent = {
        static_cast<uint32_t>(_mipmaps[0]._w),
        static_cast<uint32_t>(_mipmaps[0]._h),
        1
    };

    vkCmdCopyBufferToImage(cb, stagingBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    if (_dynamicMipmapped && _nMipmaps > 1)
    {
        int32_t mipWidth = _mipmaps[0]._w;
        int32_t mipHeight = _mipmaps[0]._h;

        for (int i = 1; i < _nMipmaps; i++)
        {
            barrier.subresourceRange.baseMipLevel = i - 1;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

            barrier.subresourceRange.baseMipLevel = i;
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.srcAccessMask = 0;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

            VkImageBlit blit{};
            blit.srcOffsets[0] = {0, 0, 0};
            blit.srcOffsets[1] = {mipWidth, mipHeight, 1};
            blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.srcSubresource.mipLevel = i - 1;
            blit.srcSubresource.baseArrayLayer = 0;
            blit.srcSubresource.layerCount = 1;
            blit.dstOffsets[0] = {0, 0, 0};
            blit.dstOffsets[1] = {
                mipWidth > 1 ? mipWidth / 2 : 1,
                mipHeight > 1 ? mipHeight / 2 : 1,
                1
            };
            blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.dstSubresource.mipLevel = i;
            blit.dstSubresource.baseArrayLayer = 0;
            blit.dstSubresource.layerCount = 1;

            vkCmdBlitImage(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

            barrier.subresourceRange.baseMipLevel = i - 1;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

            if (mipWidth > 1) mipWidth /= 2;
            if (mipHeight > 1) mipHeight /= 2;
        }

        barrier.subresourceRange.baseMipLevel = _nMipmaps - 1;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }
    else
    {
        barrier.subresourceRange.baseMipLevel = 0;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }

    vkEndCommandBuffer(cb);

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cb;

    vkQueueSubmit(queue, 1, &submitInfo, VK_NULL_HANDLE);
    if (engine->_frameOpen)
    {
        engine->DeferUploadDestroy(cb, stagingBuffer, stagingAllocation);
    }
    else
    {
        vkQueueWaitIdle(queue);
        vkFreeCommandBuffers(device, pool, 1, &cb);
        vmaDestroyBuffer(allocator, stagingBuffer, stagingAllocation);
    }
}

Poseidon::AbstractMipmapLevel& TextureVK::AMipmap(int level)
{
    return _mipmaps[level];
}

const Poseidon::AbstractMipmapLevel& TextureVK::AMipmap(int level) const
{
    return _mipmaps[level];
}

Poseidon::AlphaStats::Kind TextureVK::GetAlphaClass()
{
    if (_alphaClass >= 0)
        return static_cast<Poseidon::AlphaStats::Kind>(_alphaClass);

    Poseidon::AlphaStats::Kind kind = Poseidon::AlphaStats::Opaque;
    if (_src)
    {
        const bool hasAlpha = _src->IsAlpha();
        const bool chroma = _src->IsTransparent();
        const bool oneBit = _src->GetFormat() == PacDXT1;
        Poseidon::AlphaStats decoded;
        const Poseidon::AlphaStats* decodedPtr = nullptr;
        if (hasAlpha && !oneBit)
        {
            decoded.kind = ScanTopMipAlphaClass();
            decodedPtr = &decoded;
        }
        kind = Poseidon::ClassifyTextureAlpha(hasAlpha, chroma, oneBit, decodedPtr);
    }
    _alphaClass = static_cast<signed char>(kind);
    return kind;
}

} // namespace Poseidon
