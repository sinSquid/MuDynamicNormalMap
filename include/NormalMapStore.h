#pragma once
#include "DiskWriteQueue.h"
#include <future>
#include <atomic>

namespace Mus{
	class NormalMapStore :
		public IEventListener<FrameEvent>, 
		public IEventListener<QuitGameEvent> {
	public:
		NormalMapStore();
		~NormalMapStore();

		[[nodiscard]] static NormalMapStore& GetSingleton() {
			static NormalMapStore instance;
			return instance;
		}

		void Init();
        bool HasPendingDiskWrites() const { return diskWriter.Busy(); }

		void AddResource(std::uint64_t a_hash, TextureResourcePtr a_resource);
		bool GetResource(std::uint64_t a_hash, TextureResourcePtr& a_resource, bool& isDiskCache);
		void ClearMemory();

		TextureResourcePtr GetDiskCache(std::uint64_t a_hash);
		void RemoveDiskCache(std::uint64_t a_hash);
		void ClearDiskCache();

		bool CheckDiskCacheCapacity(); //false = remain, true = removed

	protected:
		void onEvent(const FrameEvent& e) override;
		void onEvent(const QuitGameEvent& e) override;

	private:
        void ShutdownDiskWrites();
        void WaitForMemoryCleanup() noexcept;
        std::future<void> memoryCleanup;
        bool stoppingMemoryCleanup = false; // Frame/quit/destruction thread only.
        static std::uint64_t EstimateDiskWriteBytes(const TextureResourcePtr& resource);
        std::mutex diskLifecycleLock;
        std::atomic<std::uint64_t> diskGeneration{0}; // Invalidates preparation across clear/init.
        struct Readback {
            TextureResourcePtr source;
            std::vector<std::uint64_t> componentHashes;
            D3D11_SHADER_RESOURCE_VIEW_DESC view{};
            Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
            Microsoft::WRL::ComPtr<ID3D11Query> ready;
            std::chrono::steady_clock::time_point started{};
            std::uint64_t generation{};
        };
        DiskWriteQueue<Readback> diskWriter;
        bool AdvanceReadback(std::uint64_t hash, Readback& item);
        bool CreateDiskCache(std::uint64_t hash, const Readback& item);
		const std::string diskCacheExtension = ".mdncache";
		std::clock_t lastTickTime = 0;

		std::string baseFolder = "";
		std::string GetCacheFileFolder();
		std::string GetCacheFileName(std::uint64_t a_hash, std::int32_t a_mipLevel);

		std::uint32_t GetRefCount(ID3D11Texture2D* texture);
		std::uint32_t GetRefCount(ID3D11ShaderResourceView* texture);

		std::mutex lock;
		std::unordered_map<std::uint64_t, TextureResourcePtr> map;

		std::recursive_mutex diskIOLock; // Serialize file transactions, reads and eviction.
        // Bound aggregate compressed snapshots plus decoded CPU mip buffers.
        // A validated entry can contain up to 512 MiB of decoded mip data.
        static constexpr std::uint64_t diskReadBudget = 1028ull * 1024 * 1024;
        std::atomic<std::uint64_t> diskReadBytes{0};
        std::mutex diskCacheLock;
		struct DiskCacheInfo {
            // Older metadata starts with a component count (1..1024) and may
            // describe pixels from a position-dependent shader under a stock key.
            static constexpr std::uint32_t formatTag = 0x344E554D; // "MUN4"
			std::vector<std::uint64_t> componentHashes;
			std::uint32_t mipLevels = 0;
			std::vector<std::uint32_t> rowPitch;
			D3D11_TEXTURE2D_DESC texDesc{};
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		};
        typedef std::unordered_map<std::uint64_t, DiskCacheInfo> DiskCacheInfoMap;
        DiskCacheInfoMap diskCacheInfoMap;
        // All on-disk entries, including cold files and incomplete transactions.
        std::unordered_map<std::uint64_t, std::filesystem::file_time_type> diskAccessTimes;
        void IndexDiskCache();
        static bool ValidateComponents(std::uint64_t hash, const std::vector<std::uint64_t>& components);
		void UpdateAccessTime(std::uint64_t a_hash);
        static bool ValidateDiskCacheInfo(const DiskCacheInfo& info);
        static std::uint64_t MipByteSize(const DiskCacheInfo& info, std::uint32_t mip);

		inline std::uint64_t GetSizeAsMB(std::uint64_t fileSize) {
			return fileSize >> 20;
		}

		std::mutex currentDiskCacheSizeLock;
		std::uint64_t currentDiskCacheSize = 0;
		inline void AddDiskCacheSize(std::uint64_t fileMB) {
			std::lock_guard lg(currentDiskCacheSizeLock);
			currentDiskCacheSize += fileMB;
			logger::debug("Current Disk Cache Capacity : {}MB", GetSizeAsMB(currentDiskCacheSize));
		}
		inline void RemoveDiskCacheSize(std::uint64_t fileMB) {
			std::lock_guard lg(currentDiskCacheSizeLock);
			if (currentDiskCacheSize < fileMB)
				currentDiskCacheSize = 0;
			else
				currentDiskCacheSize -= fileMB;
			logger::debug("Current Disk Cache Capacity : {}MB", GetSizeAsMB(currentDiskCacheSize));
		}
		inline std::uint64_t GetTotalDiskCacheSize() {
			std::lock_guard lg(currentDiskCacheSizeLock);
			return currentDiskCacheSize;
		}
		inline void SetDiskCacheZeroSize() {
			std::lock_guard lg(currentDiskCacheSizeLock);
			currentDiskCacheSize = 0;
			logger::debug("Current Disk Cache Capacity : {}MB", GetSizeAsMB(currentDiskCacheSize));
		}
		void RemoveOldDiskCache();

	};
}
