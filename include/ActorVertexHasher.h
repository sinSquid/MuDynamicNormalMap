#pragma once
#include "AsyncWork.h"
#include "VertexDetectionCycle.h"
#include <future>
#include <map>

namespace Mus {
	class ActorVertexHasher :
		public IEventListener<FrameEvent>,
		public IEventListener<QuitGameEvent>,
		public IEventListener<FacegenNiNodeEvent>,
		public IEventListener<ActorChangeHeadPartEvent>,
		public IEventListener<ArmorAttachEvent>,
		public RE::BSTEventSink<SKSE::NiNodeUpdateEvent> {
	public:
        ~ActorVertexHasher();
		[[nodiscard]] static ActorVertexHasher& GetSingleton() {
			static ActorVertexHasher instance;
			return instance;
		}

		void Init();
        bool HasPendingDetection() const { return detectionGate.Busy(); }
        void PauseForMenuApply(bool paused) { tuningPaused.store(paused); }
        void ResetRegistrations(); // Called on the frame thread after detection has drained.
        std::optional<bool> ScanAfterScene(RE::Actor* actor);

		class Hash {
		public:
            std::uint64_t lastSeenScan = 0;
			explicit Hash(RE::BSGeometry* a_geo) {
				Update(a_geo);
                oldHashValue = hashValue;
			}
			bool Update(RE::BSGeometry* a_geo);
			bool CheckTexture(RE::BSGeometry* a_geo);
			std::size_t GetHash() const { return hashValue; }
			std::size_t GetOldHash() const { return oldHashValue; }
            void SetCheckTexture(bool isCheck) { isCheckTexture = isCheck; }
            bool IsChangedTexture() const { return isCheckTexture && !isMDNMTexture; }
		private:
            struct FreeState {
                void operator()(XXH3_state_t* state) const noexcept { XXH3_freeState(state); }
            };
            std::unique_ptr<XXH3_state_t, FreeState> stream;
			std::size_t hashValue = 0;
			std::size_t oldHashValue = 0;
            bool isCheckTexture = false;
            bool isMDNMTexture = false;
		};
		using GeometryHash = std::unordered_map<RE::BSGeometry*, Hash>;

		struct GeometryHashData {
			GeometryHash hash;
            std::uint64_t scanID = 0;
			bool refreshPending = false; // Survives interrupted scans until the refresh is queued.
		};

		bool Register(RE::Actor* a_actor, RE::BSGeometry* a_geo);
		bool RegisterCheckTexture(RE::Actor* a_actor, RE::BSGeometry* a_geo);
	protected:
		void onEvent(const FrameEvent& e) override; 
        void onEvent(const QuitGameEvent& e) override;
		void onEvent(const FacegenNiNodeEvent& e) override;
		void onEvent(const ActorChangeHeadPartEvent& e) override;
		void onEvent(const ArmorAttachEvent& e) override;
		EventResult ProcessEvent(const SKSE::NiNodeUpdateEvent* evn, RE::BSTEventSource<SKSE::NiNodeUpdateEvent>*) override;

	private:
        static bool CanDetectGeometry(RE::BSGeometry* geometry);
        std::atomic<bool> tuningPaused = false;
		void CheckingActorHash();
        void WaitForPendingDetection();
		bool GetHash(RE::Actor* a_actor, GeometryHashData& scan, bool* unavailable = nullptr);

		SingleFlightGate detectionGate;
        std::atomic<bool> detectionStopped = false;
        std::future<void> pendingDetection;

		mutable std::shared_mutex blockActorsLock;
		std::unordered_map<RE::FormID, bool> blockActors;
		inline void SetBlocked(RE::FormID id, bool blocked) {
            std::lock_guard lg(blockActorsLock);
			blockActors[id] = blocked;
		}
		inline bool IsBlocked(RE::FormID id) const {
            std::shared_lock sl(blockActorsLock);
			auto found = blockActors.find(id);
            return found != blockActors.end() ? found->second : false;
		}

		std::shared_mutex actorHashLock;
		std::map<RE::FormID, GeometryHashData> actorHash;
        VertexDetectionCycle foregroundCycle;
	};
}
