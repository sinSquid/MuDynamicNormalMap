#pragma once
#include "RuntimeTuning.h"

namespace Mus {
    enum SIMDType {
        noSIMD,
        sse2,
        sse4,
        avx,
        avx2,
        total
    };
    SIMDType GetSIMDType(bool scan = false);

    class Config {
    public:
        [[nodiscard]] static Config& GetSingleton();

        bool LoadLogging();
        bool LoadConfig(bool preserveRestartSettings = false);
        bool LoadConfig(std::ifstream& configfile);
        [[nodiscard]] std::shared_ptr<const RuntimeTuning> GetRuntimeTuning() const noexcept { return runtimeTuning.Get(); }
        bool ApplyRuntimeTuning(const RuntimeTuning& values, std::string& error) { return runtimeTuning.Apply(values, error); }

        enum AutoTaskQList : std::uint8_t {
            Immediately = 0,
            Fastest,
            Faster,
            Balanced,
            BetterPerformance,
            BestPerformance,
            Total
        };

        //Debug
        [[nodiscard]] inline spdlog::level::level_enum GetLogLevel() const noexcept {
            return static_cast<spdlog::level::level_enum>(GetRuntimeTuning()->logLevel);
        }
        [[nodiscard]] inline spdlog::level::level_enum GetFlushLevel() const noexcept {
            return static_cast<spdlog::level::level_enum>(GetRuntimeTuning()->flushLevel);
        }
        [[nodiscard]] inline auto GetDebugTexture() const noexcept {
            return GetRuntimeTuning()->DebugTexture;
        }
        [[nodiscard]] inline auto GetTickTimeToRealFPS() const noexcept {
            return GetRuntimeTuning()->TickTimeToRealFPS;
        }
        [[nodiscard]] inline auto GetQueueTime() const noexcept {
            return GetRuntimeTuning()->QueueTime;
        }
        [[nodiscard]] inline auto GetFullUpdateTime() const noexcept {
            return GetRuntimeTuning()->FullUpdateTime;
        }
        [[nodiscard]] inline auto GetActorVertexHasherTime1() const noexcept {
            return GetRuntimeTuning()->ActorVertexHasherTime1;
        }
        [[nodiscard]] inline auto GetActorVertexHasherTime2() const noexcept {
            return GetRuntimeTuning()->ActorVertexHasherTime2;
        }
        [[nodiscard]] inline auto GetGeometryDataTime() const noexcept {
            return GetRuntimeTuning()->GeometryDataTime;
        }
        [[nodiscard]] inline auto GetUpdateNormalMapTime1() const noexcept {
            return GetRuntimeTuning()->UpdateNormalMapTime1;
        }
        [[nodiscard]] inline auto GetUpdateNormalMapTime2() const noexcept {
            return GetRuntimeTuning()->UpdateNormalMapTime2;
        }
        [[nodiscard]] inline auto GetMergeTime() const noexcept {
            return GetRuntimeTuning()->MergeTime;
        }
        [[nodiscard]] inline auto GetGenerateMipsTime() const noexcept {
            return GetRuntimeTuning()->GenerateMipsTime;
        }
        [[nodiscard]] inline auto GetBleedTextureTime1() const noexcept {
            return GetRuntimeTuning()->BleedTextureTime1;
        }
        [[nodiscard]] inline auto GetBleedTextureTime2() const noexcept {
            return GetRuntimeTuning()->BleedTextureTime2;
        }
        [[nodiscard]] inline auto GetCompressTime() const noexcept {
            return GetRuntimeTuning()->CompressTime;
        }
        [[nodiscard]] inline auto GetTextureCopyTime() const noexcept {
            return GetRuntimeTuning()->TextureCopyTime;
        }

        //General
        [[nodiscard]] inline auto GetPlayerEnable() const noexcept {
            return GetRuntimeTuning()->PlayerEnable;
        }
        [[nodiscard]] inline auto GetNPCEnable() const noexcept {
            return GetRuntimeTuning()->NPCEnable;
        }
        [[nodiscard]] inline auto GetMaleEnable() const noexcept {
            return GetRuntimeTuning()->MaleEnable;
        }
        [[nodiscard]] inline auto GetFemaleEnable() const noexcept {
            return GetRuntimeTuning()->FemaleEnable;
        }
        [[nodiscard]] inline auto GetHeadEnable() const noexcept {
            return GetRuntimeTuning()->HeadEnable;
        }

        [[nodiscard]] inline auto GetHotKey1() const noexcept {
            return static_cast<std::uint32_t>(GetRuntimeTuning()->HotKey1);
        }
        [[nodiscard]] inline auto GetHotKey2() const noexcept {
            return static_cast<std::uint32_t>(GetRuntimeTuning()->HotKey2);
        }

        [[nodiscard]] inline auto GetUseConsoleRef() const noexcept {
            return GetRuntimeTuning()->UseConsoleRef;
        }

        [[nodiscard]] inline auto GetRevertNormalMap() const noexcept {
            return GetRuntimeTuning()->RevertNormalMap;
        }
        [[nodiscard]] inline auto GetUpdateDelayTick() const noexcept {
            return static_cast<std::uint8_t>(GetRuntimeTuning()->updateDelayTick);
        }

        [[nodiscard]] inline auto GetApplyOverlay() const noexcept {
            return GetRuntimeTuning()->ApplyOverlay;
        }

        [[nodiscard]] inline auto GetRemoveSkinOverrides() const noexcept {
            return GetRuntimeTuning()->RemoveSkinOverrides;
        }
        [[nodiscard]] inline auto GetRemoveNodeOverrides() const noexcept {
            return GetRuntimeTuning()->RemoveNodeOverrides;
        }

        //Geometry
        [[nodiscard]] inline auto GetWeldDistance() const noexcept {
            return GetRuntimeTuning()->WeldDistance;
        }
        [[nodiscard]] inline auto GetBoundaryWeldDistance() const noexcept {
            return GetRuntimeTuning()->BoundaryWeldDistance;
        }
        [[nodiscard]] inline auto GetWeldAccuracy() const noexcept {
            return GetRuntimeTuning()->WeldAccuracy;
        }
        [[nodiscard]] inline auto GetNormalSmoothDegree() const noexcept {
            return GetRuntimeTuning()->NormalSmoothDegree;
        }
        [[nodiscard]] inline auto GetAllowInvertNormalSmooth() const noexcept {
            return GetRuntimeTuning()->AllowInvertNormalSmooth;
        }
        [[nodiscard]] inline auto GetSubdivision() const noexcept {
            return static_cast<std::uint8_t>(GetRuntimeTuning()->Subdivision);
        }
        [[nodiscard]] inline auto GetSubdivisionTriThreshold() const noexcept {
            return static_cast<std::uint32_t>(GetRuntimeTuning()->SubdivisionTriThreshold);
        }
        [[nodiscard]] inline auto GetSubdivisionVertexSmooth() const noexcept {
            return static_cast<std::uint8_t>(GetRuntimeTuning()->SubdivisionVertexSmooth);
        }
        [[nodiscard]] inline auto GetSubdivisionVertexSmoothStrength() const noexcept {
            return GetRuntimeTuning()->SubdivisionVertexSmoothStrength;
        }
        [[nodiscard]] inline auto GetVertexSmooth() const noexcept {
            return static_cast<std::uint8_t>(GetRuntimeTuning()->VertexSmooth);
        }
        [[nodiscard]] inline auto GetVertexSmoothStrength() const noexcept {
            return GetRuntimeTuning()->VertexSmoothStrength;
        }
        [[nodiscard]] inline auto GetVertexSmoothByAngle() const noexcept {
            return static_cast<std::uint8_t>(GetRuntimeTuning()->VertexSmoothByAngle);
        }
        [[nodiscard]] inline auto GetVertexSmoothByAngleThreshold1() const noexcept {
            return GetRuntimeTuning()->VertexSmoothByAngleThreshold1;
        }
        [[nodiscard]] inline auto GetVertexSmoothByAngleThreshold2() const noexcept {
            return GetRuntimeTuning()->VertexSmoothByAngleThreshold2;
        }

        //Texture
        [[nodiscard]] inline auto GetTextureWidth() const noexcept {
            return static_cast<std::uint32_t>(GetRuntimeTuning()->TextureWidth);
        }
        [[nodiscard]] inline auto GetTextureHeight() const noexcept {
            return static_cast<std::uint32_t>(GetRuntimeTuning()->TextureHeight);
        }
        [[nodiscard]] inline auto GetTangentZCorrection() const noexcept {
            return GetRuntimeTuning()->TangentZCorrection;
        }
        [[nodiscard]] inline auto GetDetailStrength() const noexcept {
            return GetRuntimeTuning()->DetailStrength;
        }
        [[nodiscard]] inline auto GetIgnoreMissingNormalMap() const noexcept {
            return GetRuntimeTuning()->IgnoreMissingNormalMap;
        }

        //Performance
        [[nodiscard]] inline auto GetGPUEnable() const noexcept {
            return GetRuntimeTuning()->GPUEnable;
        }
        [[nodiscard]] inline auto GetGPUDeviceIndex() const noexcept {
            return static_cast<std::int32_t>(GetRuntimeTuning()->GPUDeviceIndex);
        }
        [[nodiscard]] inline auto GetGPUForceSync() const noexcept {
            return GetRuntimeTuning()->GPUForceSync;
        }
        [[nodiscard]] inline auto GetUpdateDistance() const noexcept {
            const auto values = GetRuntimeTuning();
            return values->updateDistance * values->updateDistance;
        }
        [[nodiscard]] inline auto GetUpdateDistanceVramSave() const noexcept {
            return GetRuntimeTuning()->UpdateDistanceVramSave;
        }
        [[nodiscard]] inline auto GetUseMipMap() const noexcept {
            return GetRuntimeTuning()->UseMipMap;
        }

        [[nodiscard]] inline auto GetAutoTaskQ() const noexcept {
            return static_cast<std::uint8_t>(GetRuntimeTuning()->AutoTaskQ);
        }
        [[nodiscard]] inline auto GetTaskQTickMS() const noexcept {
            return static_cast<std::clock_t>(GetRuntimeTuning()->TaskQTickMS);
        }
        [[nodiscard]] inline auto GetEcoreUse() const noexcept {
            return GetRuntimeTuning()->EcoreUse;
        }
        [[nodiscard]] inline auto GetProcessingInLoading() const noexcept {
            return GetRuntimeTuning()->ProcessingInLoading;
        }
        [[nodiscard]] inline auto GetProcessingInLoadingWithMainGPU() const noexcept {
            return GetRuntimeTuning()->ProcessingInLoadingWithMainGPU;
        }
        [[nodiscard]] inline auto GetTextureCompress() const noexcept {
            return static_cast<std::int8_t>(GetRuntimeTuning()->TextureCompress);
        }
        [[nodiscard]] inline auto GetTextureCompressQuality() const noexcept {
            return static_cast<std::uint8_t>(GetRuntimeTuning()->TextureCompressQuality);
        }
        [[nodiscard]] inline auto GetSIMDtype() const noexcept {
            return static_cast<std::int8_t>(GetRuntimeTuning()->SIMDtype);
        }
        [[nodiscard]] inline auto GetDiskCache() const noexcept {
            return GetRuntimeTuning()->DiskCache;
        }
        [[nodiscard]] inline auto GetDiskCacheFolder() const noexcept {
            return GetRuntimeTuning()->DiskCacheFolder;
        }
        [[nodiscard]] inline auto GetDiskCacheLimitMB() const noexcept {
            return static_cast<std::uint32_t>(GetRuntimeTuning()->DiskCacheLimitMB);
        }
        [[nodiscard]] inline auto GetClearDiskCache() const noexcept {
            return GetRuntimeTuning()->ClearDiskCache;
        }
        [[nodiscard]] inline auto GetDiskCacheHashPrecision() const noexcept {
            return std::ldexp(1.0f, GetRuntimeTuning()->DiskCacheHashPrecision);
        }

        //RealtimeDetect
        [[nodiscard]] inline auto GetRealtimeDetect() const noexcept {
            return GetRuntimeTuning()->RealtimeDetect;
        }
        [[nodiscard]] inline auto GetRealtimeDetectHead() const noexcept {
            return static_cast<std::uint8_t>(GetRuntimeTuning()->RealtimeDetectHead);
        }
        [[nodiscard]] inline auto GetRealtimeDetectOnBackGround() const noexcept {
            return GetRuntimeTuning()->RealtimeDetectOnBackGround;
        }
        [[nodiscard]] inline auto GetDetectDistance() const noexcept {
            const auto values = GetRuntimeTuning();
            return values->detectDistance * values->detectDistance;
        }
        [[nodiscard]] inline auto GetDetectTickMS() const noexcept {
            return static_cast<std::clock_t>(GetRuntimeTuning()->detectTickMS);
        }
        [[nodiscard]] inline auto GetDetectTextureChange() const noexcept {
            return GetRuntimeTuning()->DetectTextureChange;
        }
    protected:
        RuntimeTuningStore runtimeTuning;
    public:
        inline std::string getCurrentSettingValue(std::string s)
        {
            ltrim(s, '[');
            rtrim(s, ']');
            return s;
        }

        static inline int GetIntValue(std::string valuestr)
        {
            int value = 0;
            try {
                value = std::stoi(valuestr);
            }
            catch (...) {
                value = 0;
            }
            return value;
        }

        static inline std::uint32_t GetUIntValue(std::string valuestr)
        {
            std::uint32_t value = 0;
            try {
                value = std::stoul(valuestr);
            }
			catch (...) {
				value = 0;
			}
            return value;
        }

        static inline float GetFloatValue(const std::string& text, float fallback)
        {
            char* end = nullptr;
            const auto value = std::strtof(text.c_str(), &end);
            return end == text.data() + text.size() && end != text.data() && std::isfinite(value)
                ? value : fallback;
        }

        static inline bool GetBoolValue(std::string valuestr)
        {
            return valuestr != "0" && !IsSameString(valuestr, "false");
        }

        static inline std::uint8_t GetThirdTypeValue(std::string valuestr) //false, true, auto
        {
            if (IsSameString(valuestr, "False"))
                return 0;
            else if (IsSameString(valuestr, "True"))
                return 1;
            return 2;
        }

        static inline RE::FormID GetFormIDValue(std::string valuestr)
        {
            RE::FormID value;
            value = GetHex(valuestr.c_str());
            return value;
        }

        static inline void skipComments(std::string& str)
        {
            auto pos = str.find_first_of("#;");
            if (pos != std::string::npos)
            {
                str.erase(pos);
            }
        }

        static inline std::string GetConfigSetting(std::string line, std::string& variable)
        {
            std::string value = "";
            const auto equals = line.find('=');
            variable = "";
            if (equals != std::string::npos)
            {
                variable = line.substr(0, equals);
                trim(variable);

                std::string valuestr = line.substr(equals + 1);
                trim(valuestr);
                value = valuestr;
            }
            return value;
        }

    protected:
        inline std::vector<RE::FormID> ConfigLineSplitterFormID(std::string valuestr)
        {
            std::vector<std::string> SplittedFormID = split(valuestr, '|');
            std::vector<RE::FormID> value;
            for (size_t index = 0; index < SplittedFormID.size(); index++)
            {
                trim(SplittedFormID[index]);
                value.emplace_back(GetHex(SplittedFormID[index].c_str()));
            }
            return value;
        }
    };

    class MultipleConfig : public Config {
    public:
        bool LoadConditionFile();

        static inline std::vector<std::filesystem::path> GetAllFiles(std::string folder)
        {
            std::vector<std::filesystem::path> files;

            auto path = std::filesystem::path(folder);
            if (!std::filesystem::exists(path))
                return files;
            if (!std::filesystem::is_directory(path))
                return files;

            for (const auto& file : std::filesystem::directory_iterator(folder))
            {
                if (file.is_regular_file()) files.emplace_back(file.path());
            }
            return files;
        }

        static inline std::vector<std::filesystem::path> GetAllFilesWithSub(std::string folder)
        {
            std::vector<std::filesystem::path> files;

            auto path = std::filesystem::path(folder);
            if (!std::filesystem::exists(path))
                return files;
            if (!std::filesystem::is_directory(path))
                return files;

            for (const auto& file : std::filesystem::recursive_directory_iterator(folder))
            {
                files.emplace_back(file.path());
            }
            return files;
        }

    public:
        static inline bool isDiffuse(std::string filename) {
            return !(isNormal(filename) 
                || isSpecular(filename) 
                || isEnvironmentMask(filename)
                || isSubSurface(filename)
                || isEnvironment(filename)); };
        static inline bool isNormal(std::string filename) { return (IsContainString(filename, "_n.dds") || IsContainString(filename, "_msn.dds")); };
        static inline bool isSpecular(std::string filename) { return IsContainString(filename, "_s.dds"); };
        static inline bool isEnvironmentMask(std::string filename) { return IsContainString(filename, "_m.dds"); };
        static inline bool isSubSurface(std::string filename) { return IsContainString(filename, "_sk.dds"); };
        static inline bool isEnvironment(std::string filename) { return IsContainString(filename, "_e.dds"); };
    };
    inline Config& Config::GetSingleton() {
        static MultipleConfig instance;
        return instance;
    }
    void InitialSetting();
    bool SetImmediately(bool entering, bool pendingUpdates);

}
