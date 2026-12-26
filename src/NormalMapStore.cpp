#include "NormalMapStore.h"
#include "lz4.h"

namespace Mus {
    NormalMapStore::NormalMapStore()
        : diskWriter([this](std::uint64_t hash, Readback& item) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            try {
                if (!AdvanceReadback(hash, item)) return false;
                CheckDiskCacheCapacity();
            } catch (const std::exception& e) {
                logger::error("Optional disk cache write failed {:x}: {}", hash, e.what());
            }
            return true;
        }) {
        // Persistent files must be counted even before the first cache lookup/write.
        try { Init(); }
        catch (const std::exception& e) { logger::error("Unable to index optional disk cache: {}", e.what()); }
    }

    NormalMapStore::~NormalMapStore() {
        stoppingMemoryCleanup = true;
        WaitForMemoryCleanup();
        ShutdownDiskWrites();
        ClearDiskCache();
    }

    void NormalMapStore::WaitForMemoryCleanup() noexcept {
        if (!memoryCleanup.valid()) return;
        try { memoryCleanup.get(); }
        catch (const std::exception& e) { logger::error("Memory cache cleanup failed: {}", e.what()); }
        catch (...) { logger::error("Memory cache cleanup failed"); }
    }

    void NormalMapStore::ShutdownDiskWrites() {
        std::lock_guard lifecycle(diskLifecycleLock);
        // Do not hold diskIOLock while joining a writer that may need it.
        diskWriter.Stop();
    }

    std::uint64_t NormalMapStore::EstimateDiskWriteBytes(const TextureResourcePtr& resource) {
        constexpr std::uint64_t overBudget = 128ull * 1024 * 1024 + 1;
        if (!resource || !resource->normalmapTexture2D) return overBudget;
        D3D11_TEXTURE2D_DESC desc{};
        resource->normalmapTexture2D->GetDesc(&desc);
        if (desc.Width == 0 || desc.Height == 0 || desc.Width > 16384 || desc.Height > 16384 ||
            desc.ArraySize != 1 || desc.MipLevels == 0 || desc.MipLevels > 15)
            return overBudget;
        std::uint64_t bytes = 0;
        for (UINT mip = 0; mip < desc.MipLevels; ++mip)
            bytes += static_cast<std::uint64_t>(std::max(desc.Width >> mip, 1u)) *
                std::max(desc.Height >> mip, 1u) * 4;
        // Conservatively charge compressed textures as RGBA too, plus provenance.
        return bytes + resource->componentHashes.size() * sizeof(std::uint64_t);
    }

	void NormalMapStore::onEvent(const FrameEvent& e)
	{
		if (stoppingMemoryCleanup)
			return;
		if (memoryCleanup.valid() && memoryCleanup.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
			return;
		if (lastTickTime + 100 > currentTime) //0.1sec
			return;
		lastTickTime = currentTime;
		WaitForMemoryCleanup();
        {
            // Skip empty caches without making the frame wait on a busy worker.
            std::unique_lock cacheLock(lock, std::try_to_lock);
            if (cacheLock.owns_lock() && map.empty()) return;
        }
		memoryCleanup = backGroundWorkerThreads->submitAsync([this] {
			ClearMemory();
		});
	}
	void NormalMapStore::onEvent(const QuitGameEvent& e)
	{
        stoppingMemoryCleanup = true;
        WaitForMemoryCleanup();
        ShutdownDiskWrites();
		ClearDiskCache();
	}

	void NormalMapStore::Init()
	{
        std::lock_guard lifecycle(diskLifecycleLock);
        diskGeneration.fetch_add(1, std::memory_order_acq_rel);
        diskWriter.PauseAndDiscard();
        struct ResumeWriter { DiskWriteQueue<Readback>& writer; ~ResumeWriter() { writer.Resume(); } } resume{diskWriter};
        std::lock_guard ioLock(diskIOLock);
		baseFolder = "";
        {
            std::lock_guard metadata(diskCacheLock);
            diskCacheInfoMap.clear();
        }
        IndexDiskCache();
    }
	void NormalMapStore::ClearMemory()
    {
        std::lock_guard lg(lock);
        const std::size_t orgMapSize = map.size();
		for (auto it = map.begin(); it != map.end();)
		{
            if (!it->second->normalmapTexture2D || !it->second->normalmapShaderResourceView)
                it = map.erase(it);
            else if (GetRefCount(it->second->normalmapTexture2D.Get()) <= 1 || GetRefCount(it->second->normalmapShaderResourceView.Get()) <= 1)
                it = map.erase(it);
            else
				it++;
		}

		if (const auto garbageCount = orgMapSize - map.size(); garbageCount > 0)
            logger::debug("Removed {} RAM cache / Current remain {} RAM cache", garbageCount, map.size());
	}

	void NormalMapStore::AddResource(std::uint64_t a_hash, TextureResourcePtr a_resource)
    {
        if (!a_resource || !ValidateComponents(a_hash, a_resource->componentHashes))
            return;
        {
            std::lock_guard lg(lock);
            map[a_hash] = a_resource;
        }
		if (Config::GetSingleton().GetDiskCache())
		{
            try {
                // Aliased results may replace fields in their shared wrapper later.
                // Pin only the final sampled COM resources, never that mutable wrapper.
                auto snapshot = std::make_shared<TextureResource>();
                snapshot->componentHashes = a_resource->componentHashes;
                snapshot->normalmapTexture2D = a_resource->normalmapTexture2D;
                snapshot->normalmapShaderResourceView = a_resource->normalmapShaderResourceView;
                const auto bytes = EstimateDiskWriteBytes(snapshot);
                Readback item;
                item.source = std::move(snapshot);
                item.generation = diskGeneration.load(std::memory_order_acquire);
                diskWriter.Submit(a_hash, std::move(item), bytes);
            } catch (const std::exception& e) {
                // Disk cache is optional: the valid RAM/GPU result must still apply.
                logger::error("Disk cache enqueue failed {:x}: {}", a_hash, e.what());
            }
		}
	}
	bool NormalMapStore::GetResource(std::uint64_t a_hash, TextureResourcePtr& a_resource, bool& isDiskCache)
	{
		TextureResourcePtr resource = nullptr;
        isDiskCache = false;
        {
            std::lock_guard lg(lock);
            auto found = map.find(a_hash);
            if (found != map.end())
                resource = found->second;
        }
		if (resource)
			logger::debug("Found exist resource {:x}", a_hash);
		else 
		{
            try {
                resource = GetDiskCache(a_hash);
            } catch (const std::exception& e) {
                logger::error("Disk cache read failed {:x}: {}", a_hash, e.what());
            }
            {
                std::lock_guard lg(lock);
                // A generation may publish while this disk miss is reading or
                // decoding. Prefer that resident result, even if disk loading failed.
                const auto newer = map.find(a_hash);
                if (newer != map.end()) {
                    resource = newer->second;
                } else if (resource) {
                    map.emplace(a_hash, resource);
                    isDiskCache = true;
                    logger::debug("Found disk cache resource {:x}", a_hash);
                }
			}
		}
		if (resource)
			UpdateAccessTime(a_hash);
		a_resource = resource;
		return a_resource ? true : false;
	}

    bool NormalMapStore::AdvanceReadback(std::uint64_t hash, Readback& item)
    {
        using Clock = std::chrono::steady_clock;
        auto* device = Shader::ShaderManager::GetSingleton().GetDevice();
        auto* context = Shader::ShaderManager::GetSingleton().GetContext();
        if (!device || !context || item.generation != diskGeneration.load(std::memory_order_acquire) ||
            !Config::GetSingleton().GetDiskCache()) return true;

        Shader::ShaderLocker locker(context);
        if (!item.ready) {
            const auto& source = item.source;
            if (!source || !source->normalmapTexture2D || !source->normalmapShaderResourceView ||
                !ValidateComponents(hash, source->componentHashes)) return true;
            D3D11_TEXTURE2D_DESC desc{};
            source->normalmapTexture2D->GetDesc(&desc);
            if (!desc.MipLevels || desc.MipLevels > 15 || desc.ArraySize != 1 ||
                !desc.Width || desc.Width > 16384 || !desc.Height || desc.Height > 16384 ||
                (desc.Format != DXGI_FORMAT_BC1_UNORM && desc.Format != DXGI_FORMAT_BC3_UNORM &&
                 desc.Format != DXGI_FORMAT_BC7_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM))
                return true;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            const D3D11_QUERY_DESC queryDesc{D3D11_QUERY_EVENT, 0};
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &item.staging)) ||
                FAILED(device->CreateQuery(&queryDesc, &item.ready))) return true;
            item.componentHashes = source->componentHashes;
            source->normalmapShaderResourceView->GetDesc(&item.view);
            item.started = Clock::now();
            {
                Shader::ShaderLockGuard guard(locker);
                context->CopyResource(item.staging.Get(), source->normalmapTexture2D.Get());
                context->End(item.ready.Get());
            }
            // Transfer the queue's texture budget to staging once D3D owns the copy.
            item.source.reset();
            return false;
        }

        // Present submits the copy. Optional disk writes expire if rendering stops.
        if (Clock::now() - item.started > std::chrono::seconds(2)) return true;
        {
            Shader::ShaderLockGuard guard(locker);
            const auto status = context->GetData(item.ready.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if (status != S_OK) return status != S_FALSE;
        }
        return CreateDiskCache(hash, item);
    }

    // False is reserved for a transient GPU stall; other failures discard this optional write.
    bool NormalMapStore::CreateDiskCache(std::uint64_t a_hash, const Readback& item)
    {
        const auto generation = item.generation;
        auto* context = Shader::ShaderManager::GetSingleton().GetContext();
        if (!context) return true;
        DiskCacheInfo info;
        info.componentHashes = item.componentHashes;
        item.staging->GetDesc(&info.texDesc);
        info.srvDesc = item.view;
        info.texDesc.Usage = D3D11_USAGE_DEFAULT;
        info.texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        info.texDesc.CPUAccessFlags = info.texDesc.MiscFlags = 0;
        const auto& desc = info.texDesc;
        info.mipLevels = desc.MipLevels;

        struct PreparedMip {
            std::uint64_t originalSize;
            std::uint64_t compressedSize;
            std::unique_ptr<char[]> bytes;
        };
        std::vector<PreparedMip> prepared;
        prepared.reserve(info.mipLevels);
        std::uint64_t decodedBytes = 0;
		for (UINT mipLevel = 0; mipLevel < desc.MipLevels; mipLevel++) {
			const UINT height = std::max(desc.Height >> mipLevel, 1u);
            std::uint32_t rowPitch = 0;
            int inputSize = 0;
            std::unique_ptr<char[]> buffer;
            {
                Shader::MapGuard mg(context, item.staging.Get(), mipLevel, D3D11_MAP_READ, true, D3D11_MAP_FLAG_DO_NOT_WAIT);
                if (!mg.IsValid()) {
                    if (mg.GetHR() == DXGI_ERROR_WAS_STILL_DRAWING) return false;
                    logger::error("Failed to map copy texture : {}", mg.GetHR());
                    return true;
                }
                rowPitch = mg.GetRowPitch();
                const auto rows = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? height : (height + 3) / 4;
                const auto byteSize = static_cast<std::uint64_t>(rowPitch) * rows;
                constexpr std::uint64_t maxBytes = 512ull * 1024 * 1024;
                if (!byteSize || byteSize > maxBytes - decodedBytes) return true;
                decodedBytes += byteSize;
                inputSize = static_cast<int>(byteSize);
                buffer = std::make_unique_for_overwrite<char[]>(inputSize);
                // The cache stores RowPitch, including the padding of each mapped row.
                std::memcpy(buffer.get(), mg.Get<std::uint8_t>(), inputSize);
            } // Unmap before CPU compression and file I/O.
            const int maxSize = LZ4_compressBound(inputSize);
            auto compressed = std::make_unique_for_overwrite<char[]>(maxSize);
            const int compressedSize = LZ4_compress_default(buffer.get(), compressed.get(), inputSize, maxSize);
            if (compressedSize <= 0) return true;
            info.rowPitch.push_back(rowPitch);
            prepared.push_back({static_cast<std::uint64_t>(inputSize), static_cast<std::uint64_t>(compressedSize),
                                std::move(compressed)});
        }
        if (!ValidateDiskCacheInfo(info)) return true;

        // GPU readback and compression do not exclude cache readers. Commit
        // only if no clear/reinitialization invalidated this prepared generation.
        std::lock_guard ioLock(diskIOLock);
        if (generation != diskGeneration.load(std::memory_order_acquire) ||
            !Config::GetSingleton().GetDiskCache()) return true;
        RemoveDiskCache(a_hash);
        for (std::int32_t mip = -1; mip < 15; ++mip) {
            std::error_code ec;
            if (std::filesystem::exists(GetCacheFileName(a_hash, mip), ec) || ec)
                return true;
        }
        struct PendingFiles {
            NormalMapStore* owner;
            std::uint64_t hash;
            std::vector<std::filesystem::path> paths;
            bool committed = false;
            ~PendingFiles() {
                if (!committed) {
                    for (const auto& path : paths) {
                        std::error_code ec;
                        std::filesystem::remove(path, ec);
                        if (ec) {
                            owner->AddDiskCacheSize(GetFileSize(path));
                            std::lock_guard metadata(owner->diskCacheLock);
                            owner->diskAccessTimes[hash] = std::filesystem::file_time_type::min();
                        }
                    }
                }
            }
        } pending{this, a_hash};
        std::uint64_t writtenBytes = 0;
        try {
        for (UINT mipLevel = 0; mipLevel < desc.MipLevels; ++mipLevel) {
            const auto& compressed = prepared[mipLevel].bytes;
            const std::uint64_t compressedSize = prepared[mipLevel].compressedSize;
            std::filesystem::path filePath = GetCacheFileName(a_hash, mipLevel);
            if (mipLevel == 0) std::filesystem::create_directories(filePath.parent_path());
            pending.paths.push_back(filePath);

			std::ofstream ofs(filePath, std::ios::binary);
			if (!ofs) {
				logger::error("Unable to write {} file {:x}", filePath.string(), a_hash);
				return true;
			}
			ofs.exceptions(std::ios::failbit | std::ios::badbit);
			try {
                const std::uint64_t origSize = prepared[mipLevel].originalSize;
				ofs.write(reinterpret_cast<const char*>(&origSize), 8);
				ofs.write(reinterpret_cast<const char*>(&compressedSize), 8);
				ofs.write(compressed.get(), compressedSize);
				ofs.close();
				writtenBytes += GetFileSize(filePath);
			}
			catch (...) {
				logger::error("Unable to write {} file {:x}", filePath.string(), a_hash);
				return true;
			}
		}
        if (!ValidateDiskCacheInfo(info))
            return true;
        if (!Config::GetSingleton().GetClearDiskCache()) {

		std::filesystem::path infoPath = GetCacheFileName(a_hash, -1);
		pending.paths.push_back(infoPath);
        std::ofstream ofs(infoPath, std::ios::binary);
		if (!ofs) {
			logger::error("Unable to write {} file {:x}", infoPath.string(), a_hash);
			return true;
		}
		ofs.exceptions(std::ios::failbit | std::ios::badbit);
		try {
			const std::uint32_t componentCount = static_cast<std::uint32_t>(info.componentHashes.size());
            ofs.write(reinterpret_cast<const char*>(&DiskCacheInfo::formatTag), sizeof(DiskCacheInfo::formatTag));
            ofs.write(reinterpret_cast<const char*>(&componentCount), sizeof(componentCount));
            ofs.write(reinterpret_cast<const char*>(info.componentHashes.data()), componentCount * sizeof(std::uint64_t));
			ofs.write(reinterpret_cast<const char*>(&info.mipLevels), sizeof(info.mipLevels));
			std::size_t rowPitchSize = info.rowPitch.size();
			ofs.write(reinterpret_cast<const char*>(&rowPitchSize), sizeof(rowPitchSize));
			for (auto& rowPitch : info.rowPitch) {
				ofs.write(reinterpret_cast<const char*>(&rowPitch), sizeof(rowPitch));
			}
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.Width), sizeof(info.texDesc.Width));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.Height), sizeof(info.texDesc.Height));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.MipLevels), sizeof(info.texDesc.MipLevels));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.ArraySize), sizeof(info.texDesc.ArraySize));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.Format), sizeof(info.texDesc.Format));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.SampleDesc.Count), sizeof(info.texDesc.SampleDesc.Count));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.SampleDesc.Quality), sizeof(info.texDesc.SampleDesc.Quality));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.Usage), sizeof(info.texDesc.Usage));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.BindFlags), sizeof(info.texDesc.BindFlags));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.CPUAccessFlags), sizeof(info.texDesc.CPUAccessFlags));
			ofs.write(reinterpret_cast<const char*>(&info.texDesc.MiscFlags), sizeof(info.texDesc.MiscFlags));

			ofs.write(reinterpret_cast<const char*>(&info.srvDesc.Format), sizeof(info.srvDesc.Format));
			ofs.write(reinterpret_cast<const char*>(&info.srvDesc.ViewDimension), sizeof(info.srvDesc.ViewDimension));
			ofs.write(reinterpret_cast<const char*>(&info.srvDesc.Texture2D.MipLevels), sizeof(info.srvDesc.Texture2D.MipLevels));
			ofs.write(reinterpret_cast<const char*>(&info.srvDesc.Texture2D.MostDetailedMip), sizeof(info.srvDesc.Texture2D.MostDetailedMip));
			ofs.close();
			writtenBytes += GetFileSize(infoPath);
		}
		catch (...) {
			logger::error("Unable to write {} file {:x}", infoPath.string(), a_hash);
			return true;
		}
        }
        {
            std::lock_guard lg(diskCacheLock);
            diskCacheInfoMap[a_hash] = info;
            diskAccessTimes[a_hash] = std::filesystem::file_time_type::clock::now();
        }
        AddDiskCacheSize(writtenBytes);
        pending.committed = true;
        } catch (const std::exception& e) {
            logger::error("Unable to create disk cache {:x}: {}", a_hash, e.what());
        }
        return true;
    }
    std::uint64_t NormalMapStore::MipByteSize(const DiskCacheInfo& info, std::uint32_t mip)
    {
        const auto height = std::max(info.texDesc.Height >> mip, 1u);
        const auto rows = info.texDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? height : (height + 3) / 4;
        return static_cast<std::uint64_t>(info.rowPitch[mip]) * rows;
    }

    bool NormalMapStore::ValidateDiskCacheInfo(const DiskCacheInfo& info)
    {
        const auto& d = info.texDesc;
        if (info.mipLevels == 0 || info.mipLevels > 15 || info.rowPitch.size() != info.mipLevels ||
            d.MipLevels != info.mipLevels || d.Width == 0 || d.Height == 0 || d.Width > 16384 || d.Height > 16384 ||
            d.ArraySize != 1 || d.SampleDesc.Count != 1 || d.SampleDesc.Quality != 0 ||
            d.Usage != D3D11_USAGE_DEFAULT || d.BindFlags != D3D11_BIND_SHADER_RESOURCE ||
            d.CPUAccessFlags != 0 || d.MiscFlags != 0 ||
            info.srvDesc.Format != d.Format || info.srvDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
            info.srvDesc.Texture2D.MostDetailedMip != 0 || info.srvDesc.Texture2D.MipLevels != info.mipLevels)
            return false;
        if (d.Format != DXGI_FORMAT_BC1_UNORM && d.Format != DXGI_FORMAT_BC3_UNORM &&
            d.Format != DXGI_FORMAT_BC7_UNORM && d.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
            return false;
        auto maxDimension = std::max(d.Width, d.Height);
        std::uint32_t maxMips = 1;
        while (maxDimension > 1) { maxDimension >>= 1; ++maxMips; }
        if (info.mipLevels > maxMips)
            return false;
        std::uint64_t total = 0;
        for (std::uint32_t mip = 0; mip < info.mipLevels; ++mip) {
            const auto width = std::max(d.Width >> mip, 1u);
            const auto minPitch = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? width * 4u :
                ((width + 3) / 4) * (d.Format == DXGI_FORMAT_BC1_UNORM ? 8u : 16u);
            if (info.rowPitch[mip] < minPitch || info.rowPitch[mip] > 1024u * 1024u)
                return false;
            total += MipByteSize(info, mip);
            if (total > 512ull * 1024 * 1024)
                return false;
        }
        return true;
    }

	TextureResourcePtr NormalMapStore::GetDiskCache(std::uint64_t a_hash)
	{
        std::unique_lock ioLock(diskIOLock, std::try_to_lock);
        if (!ioLock.owns_lock()) {
            if (!Config::GetSingleton().GetDiskCache()) return nullptr;
            if (Config::GetSingleton().GetClearDiskCache() && !diskWriter.IsWriting(a_hash)) {
                // An unrelated transaction cannot publish this session-only entry.
                std::lock_guard metadata(diskCacheLock);
                if (!diskCacheInfoMap.contains(a_hash)) return nullptr;
            }
            ioLock.lock();
        }
		if (!Config::GetSingleton().GetDiskCache())
			return nullptr;

		bool isFound = false;
        DiskCacheInfo info;
		{
			std::lock_guard lg(diskCacheLock);
			auto found = diskCacheInfoMap.find(a_hash);
			if (found != diskCacheInfoMap.end())
			{
				isFound = true;
				info = found->second;
			}
		}

		if (!isFound)
		{
			if (Config::GetSingleton().GetClearDiskCache())
				return nullptr;
			std::filesystem::path infoPath = GetCacheFileName(a_hash, -1);
            std::error_code existsError;
            if (!std::filesystem::exists(infoPath, existsError) || existsError)
			{
				logger::error("Disk cache does not exists {:x}", a_hash);
				return nullptr;
			}
			std::ifstream ifs(infoPath, std::ios::binary);
			if (!ifs)
			{
				logger::error("Unable to read disk cache {:x}", a_hash);
				return nullptr;
			}
			ifs.exceptions(std::ios::failbit | std::ios::badbit);
			try {
                std::uint32_t formatTag = 0;
                ifs.read(reinterpret_cast<char*>(&formatTag), sizeof(formatTag));
                if (formatTag != DiskCacheInfo::formatTag) return nullptr;
                std::uint32_t componentCount = 0;
                ifs.read(reinterpret_cast<char*>(&componentCount), sizeof(componentCount));
                if (componentCount == 0 || componentCount > 1024) return nullptr;
                info.componentHashes.resize(componentCount);
                ifs.read(reinterpret_cast<char*>(info.componentHashes.data()), componentCount * sizeof(std::uint64_t));
                if (!ValidateComponents(a_hash, info.componentHashes)) return nullptr;
				ifs.read(reinterpret_cast<char*>(&info.mipLevels), sizeof(info.mipLevels));
				std::size_t rowPitchSize = 0;
				ifs.read(reinterpret_cast<char*>(&rowPitchSize), sizeof(rowPitchSize));
                const auto metadataSize = sizeof(formatTag) + sizeof(componentCount) + componentCount * sizeof(std::uint64_t) +
                    sizeof(std::uint32_t) + sizeof(std::size_t) +
                    static_cast<std::uint64_t>(rowPitchSize) * sizeof(std::uint32_t) + 15 * sizeof(std::uint32_t);
                if (info.mipLevels == 0 || info.mipLevels > 15 || rowPitchSize != info.mipLevels ||
                    GetFileSize(infoPath) != metadataSize)
                    return nullptr;
                for (std::size_t i = 0; i < rowPitchSize; i++) {
					std::uint32_t rowPitch = 0;
					ifs.read(reinterpret_cast<char*>(&rowPitch), sizeof(rowPitch));
					info.rowPitch.push_back(rowPitch);
				}
				ifs.read(reinterpret_cast<char*>(&info.texDesc.Width), sizeof(info.texDesc.Width));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.Height), sizeof(info.texDesc.Height));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.MipLevels), sizeof(info.texDesc.MipLevels));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.ArraySize), sizeof(info.texDesc.ArraySize));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.Format), sizeof(info.texDesc.Format));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.SampleDesc.Count), sizeof(info.texDesc.SampleDesc.Count));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.SampleDesc.Quality), sizeof(info.texDesc.SampleDesc.Quality));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.Usage), sizeof(info.texDesc.Usage));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.BindFlags), sizeof(info.texDesc.BindFlags));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.CPUAccessFlags), sizeof(info.texDesc.CPUAccessFlags));
				ifs.read(reinterpret_cast<char*>(&info.texDesc.MiscFlags), sizeof(info.texDesc.MiscFlags));

				ifs.read(reinterpret_cast<char*>(&info.srvDesc.Format), sizeof(info.srvDesc.Format));
				ifs.read(reinterpret_cast<char*>(&info.srvDesc.ViewDimension), sizeof(info.srvDesc.ViewDimension));
				ifs.read(reinterpret_cast<char*>(&info.srvDesc.Texture2D.MipLevels), sizeof(info.srvDesc.Texture2D.MipLevels));
				ifs.read(reinterpret_cast<char*>(&info.srvDesc.Texture2D.MostDetailedMip), sizeof(info.srvDesc.Texture2D.MostDetailedMip));
			}
			catch (...) {
				logger::error("Unable to read disk cache {:x}", a_hash);
				return nullptr;
            }

		}

        if (!ValidateDiskCacheInfo(info))
            return nullptr;
        // Reserve both snapshots and decoded buffers before allocating either.
        // No waiting: a saturated optional cache falls back to regeneration.
        std::uint64_t readBytes = 4096 + info.componentHashes.size() * sizeof(std::uint64_t);
        for (std::uint32_t mip = 0; mip < info.mipLevels; ++mip) {
            const auto bytes = MipByteSize(info, mip);
            readBytes += bytes + LZ4_compressBound(static_cast<int>(bytes));
        }
        if (readBytes > diskReadBudget) return nullptr;
        const auto previousBytes = diskReadBytes.fetch_add(readBytes, std::memory_order_relaxed);
        if (previousBytes > diskReadBudget - readBytes) {
            diskReadBytes.fetch_sub(readBytes, std::memory_order_relaxed);
            return nullptr;
        }
        struct ReleaseReadMemory {
            std::atomic<std::uint64_t>& total;
            std::uint64_t bytes;
            ~ReleaseReadMemory() { total.fetch_sub(bytes, std::memory_order_relaxed); }
        } releaseReadMemory{diskReadBytes, readBytes};
        std::vector<std::vector<char>> compressedMips(info.mipLevels);

		for (UINT mipLevel = 0; mipLevel < info.mipLevels; mipLevel++) {
			std::filesystem::path filePath = GetCacheFileName(a_hash, mipLevel);
			std::ifstream ifs(filePath, std::ios::binary);
            std::error_code existsError;
            if (!std::filesystem::exists(filePath, existsError) || existsError)
			{
				logger::error("{} file does not exists {:x}", filePath.string(), a_hash);
				return nullptr;
			}
			if (!ifs)
			{
				logger::error("Unable to read {} file {:x}", filePath.string(), a_hash);
				return nullptr;
			}
			ifs.exceptions(std::ios::failbit | std::ios::badbit);

			std::uint64_t origSize = 0;
			std::uint64_t compressedSize = 0;
            auto& compressed = compressedMips[mipLevel];
			try {

				ifs.read(reinterpret_cast<char*>(&origSize), sizeof(origSize));
				ifs.read(reinterpret_cast<char*>(&compressedSize), sizeof(compressedSize));
                const auto expectedSize = MipByteSize(info, mipLevel);
                const auto fileSize = GetFileSize(filePath);
                if (origSize != expectedSize || compressedSize == 0 ||
                    compressedSize > static_cast<std::uint64_t>(LZ4_compressBound(static_cast<int>(expectedSize))) ||
                    fileSize < 16 || compressedSize != fileSize - 16)
                    return nullptr;
                compressed.resize(static_cast<std::size_t>(compressedSize));
				ifs.read(compressed.data(), compressedSize);
			}
			catch (...) {
				logger::error("Unable to read {} file {:x}", filePath.string(), a_hash);
				return nullptr;
			}

        }
        // Publish only while this on-disk transaction is still current. Clear,
        // replacement or eviction after unlock cannot be undone by this reader.
        if (!isFound) {
            std::lock_guard lg(diskCacheLock);
            diskCacheInfoMap[a_hash] = info;
        }
        ioLock.unlock();

        // Every mip belongs to one locked snapshot; no further file or metadata
        // access is needed while decompression and D3D resource creation run.
        std::vector<D3D11_SUBRESOURCE_DATA> initDatas(info.mipLevels);
        std::vector<std::vector<std::uint8_t>> buffers(info.mipLevels);
        for (UINT mipLevel = 0; mipLevel < info.mipLevels; ++mipLevel) {
            auto& compressed = compressedMips[mipLevel];
            const auto origSize = MipByteSize(info, mipLevel);
            const auto compressedSize = compressed.size();
			buffers[mipLevel].resize(origSize);
			int result = LZ4_decompress_safe(compressed.data(),
				reinterpret_cast<char*>(buffers[mipLevel].data()),
				static_cast<int>(compressedSize),
				static_cast<int>(origSize)
			);

			if (result != static_cast<int>(origSize)) {
				logger::error("Failed to decompress disk cache {:x} mip {}", a_hash, mipLevel);
				return nullptr;
			}
            std::vector<char>().swap(compressed);

			initDatas[mipLevel].pSysMem = buffers[mipLevel].data();
			initDatas[mipLevel].SysMemPitch = info.rowPitch[mipLevel];
			initDatas[mipLevel].SysMemSlicePitch = 0;
		}

		TextureResourcePtr result = std::make_shared<TextureResource>();
        result->componentHashes = info.componentHashes;
        auto* device = Shader::ShaderManager::GetSingleton().GetDevice();
        if (!device) return nullptr;
		auto hr = device->CreateTexture2D(&info.texDesc, initDatas.data(), &result->normalmapTexture2D);
		if (FAILED(hr)) {
			logger::error("Failed to create dst texture {:x} : {}", a_hash, hr);
			return nullptr;
		}
		hr = device->CreateShaderResourceView(result->normalmapTexture2D.Get(), &info.srvDesc, &result->normalmapShaderResourceView);
		if (FAILED(hr)) {
			logger::error("Failed to create dst shader resource view {:x} : {}", a_hash, hr);
			return nullptr;
		}
		return result;
	}
	void NormalMapStore::RemoveDiskCache(std::uint64_t a_hash)
	{
        std::lock_guard ioLock(diskIOLock);
        // Include unindexed files from a previous session or failed write.
        bool allRemoved = true;
        for (std::int32_t mip = -1; mip < 15; ++mip) {
            const std::filesystem::path path = GetCacheFileName(a_hash, mip);
            const auto bytes = GetFileSize(path);
            std::error_code ec;
            const bool removed = std::filesystem::remove(path, ec);
            if (removed)
                RemoveDiskCacheSize(bytes);
            if (ec)
                allRemoved = false;
        }
        if (allRemoved) {
            std::lock_guard lg(diskCacheLock);
            diskCacheInfoMap.erase(a_hash);
            diskAccessTimes.erase(a_hash);
        }
    }

	void NormalMapStore::ClearDiskCache()
	{
        std::lock_guard lifecycle(diskLifecycleLock);
        const bool clearFiles = Config::GetSingleton().GetClearDiskCache();
        if (clearFiles) diskGeneration.fetch_add(1, std::memory_order_acq_rel);
        diskWriter.PauseAndDiscard();
        struct ResumeWriter { DiskWriteQueue<Readback>& writer; ~ResumeWriter() { writer.Resume(); } } resume{diskWriter};
        std::lock_guard ioLock(diskIOLock);
		if (!clearFiles)
            return;
        {
            std::lock_guard lg(diskCacheLock);
            diskCacheInfoMap.clear();
        }

        const std::filesystem::path folder = GetCacheFileFolder();
        std::error_code ec;
        std::filesystem::directory_iterator it(folder, ec), end;
        while (!ec && it != end) {
            const auto file = it->path();
            if (file.extension() == diskCacheExtension && it->is_regular_file(ec)) {
                std::filesystem::remove(file, ec);
                if (ec) {
                    ec.clear();
                }
            }
            it.increment(ec);
        }
        IndexDiskCache();
	}

	std::string NormalMapStore::GetCacheFileFolder()
	{
		if (baseFolder.empty())
			baseFolder = Config::GetSingleton().GetDiskCacheFolder() + "\\v3\\";
		return baseFolder;
	}
	std::string NormalMapStore::GetCacheFileName(std::uint64_t a_hash, std::int32_t a_mipLevel)
	{
		if (a_mipLevel < 0)
			return GetCacheFileFolder() + std::format("{:016x}", a_hash) + diskCacheExtension;
		return GetCacheFileFolder() + std::format("{:016x}", a_hash) + "_" + std::to_string(a_mipLevel) + diskCacheExtension;
	}

	std::uint32_t NormalMapStore::GetRefCount(ID3D11Texture2D* texture)
	{
		if (!texture)
			return 0;

		texture->AddRef();
		return texture->Release();
	}
	std::uint32_t NormalMapStore::GetRefCount(ID3D11ShaderResourceView* texture)
	{
		if (!texture)
			return 0;

		texture->AddRef();
		return texture->Release();
	}

	bool NormalMapStore::CheckDiskCacheCapacity()
	{
        std::lock_guard ioLock(diskIOLock);
		bool isRemoved = false;
		while (GetSizeAsMB(GetTotalDiskCacheSize()) > Config::GetSingleton().GetDiskCacheLimitMB()) {
            const auto before = GetTotalDiskCacheSize();
            RemoveOldDiskCache();
            if (GetTotalDiskCacheSize() >= before)
                break;
            isRemoved = true;
		}
		return isRemoved;
	}
    bool NormalMapStore::ValidateComponents(std::uint64_t hash, const std::vector<std::uint64_t>& components)
    {
        return !components.empty() && components.size() <= 1024 &&
            std::is_sorted(components.begin(), components.end()) &&
            std::adjacent_find(components.begin(), components.end()) == components.end() &&
            std::binary_search(components.begin(), components.end(), hash);
    }

    void NormalMapStore::IndexDiskCache()
    {
        // One directory scan at initialization/explicit clearing, never per write.
        std::lock_guard metadata(diskCacheLock);
        diskAccessTimes.clear();
        SetDiskCacheZeroSize();
        std::error_code ec;
        std::filesystem::directory_iterator it(GetCacheFileFolder(), ec), end;
        while (!ec && it != end) {
            const auto name = it->path().filename().string();
            if (it->is_regular_file(ec) && it->path().extension() == diskCacheExtension &&
                name.size() >= 16 + diskCacheExtension.size() &&
                std::all_of(name.begin(), name.begin() + 16, [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                })) {
                const auto hash = std::stoull(name.substr(0, 16), nullptr, 16);
                bool ownName = false;
                for (std::int32_t mip = -1; mip < 15 && !ownName; ++mip)
                    ownName = it->path().filename() == std::filesystem::path(GetCacheFileName(hash, mip)).filename();
                if (ownName) {
                    AddDiskCacheSize(GetFileSize(it->path()));
                    auto time = it->last_write_time(ec);
                    if (ec) { time = std::filesystem::file_time_type::min(); ec.clear(); }
                    auto [entry, inserted] = diskAccessTimes.emplace(hash, time);
                    if (!inserted) entry->second = std::max(entry->second, time);
                }
            }
            ec.clear();
            it.increment(ec);
        }
    }

    void NormalMapStore::UpdateAccessTime(std::uint64_t a_hash)
    {
        if (!Config::GetSingleton().GetDiskCache()) return;
        std::lock_guard metadata(diskCacheLock);
        auto found = diskAccessTimes.find(a_hash);
        if (found == diskAccessTimes.end()) return;
        const auto now = std::filesystem::file_time_type::clock::now();
        found->second = now;
        // RAM hits must never wait for a disk transaction. Across sessions, use file age.
    }

    void NormalMapStore::RemoveOldDiskCache()
    {
        std::uint64_t oldestHash;
        {
            std::lock_guard metadata(diskCacheLock);
            if (diskAccessTimes.empty()) return;
            const auto oldest = std::min_element(diskAccessTimes.begin(), diskAccessTimes.end(),
                [](const auto& a, const auto& b) { return a.second < b.second; });
            oldestHash = oldest->first;
        }
        RemoveDiskCache(oldestHash);
    }
}
