"""Generate an offline C++ differential test of the actual LoadCacheResource bodies.
Usage: python tests/load_cache_equivalence.py OUTPUT.cpp [BASE_REVISION]
Then compile OUTPUT.cpp with a C++20 compiler and run it. Game/D3D services are
stubbed; both implementations share identical deterministic cache responses.
The historical reference is explicitly given the new content-hash tie policy;
this test still isolates lookup/hash/cache changes from that intentional ordering change.
"""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
baseline = sys.argv[2] if len(sys.argv) > 2 else "ee4034cdfe0aa8d102cddfc10f23859635f7c7a6"
old = subprocess.check_output(["git", "show", f"{baseline}:src/ObjectNormalMapUpdater.cpp"], cwd=root).decode("utf-8-sig")
new = (root / "src/ObjectNormalMapUpdater.cpp").read_text(encoding="utf-8-sig")

def body(source, name):
    start = source.rindex("\n", 0, source.index("ObjectNormalMapUpdater::LoadCacheResource(")) + 1
    end = source.index("bool ObjectNormalMapUpdater::CreateGeometryResourceData", start)
    extracted = source[start:end].replace("ObjectNormalMapUpdater::GeometryIndex", "GeometryIndex", 1)
    extracted = extracted.replace("ObjectNormalMapUpdater::LoadCacheResource", name, 1)
    if name == "Baseline":
        extracted = extracted.replace(
            "return aIt->objInfo.vertexCount() > bIt->objInfo.vertexCount();",
            "return BeforeTextureMerge(aIt->objInfo.vertexCount(), aIt->hash, bIt->objInfo.vertexCount(), bIt->hash);")
        extracted = extracted.replace(
            "return geometryByIdentity.at(a.first)->objInfo.vertexCount() >\n                geometryByIdentity.at(b.first)->objInfo.vertexCount();",
            "return BeforeTextureMerge(geometryByIdentity.at(a.first)->objInfo.vertexCount(), geometryByIdentity.at(a.first)->hash, geometryByIdentity.at(b.first)->objInfo.vertexCount(), geometryByIdentity.at(b.first)->hash);")
    # Signature construction is tested separately. Preserve the same deterministic
    # hash service for old two-argument and new batch-signature call sites.
    extracted = extracted.replace("const std::string& generationSignature, const Shader::RasterShaderInfo* raster, unsigned sizeLimit)",
                                 "const std::string& generationSignature = {}, const Shader::RasterShaderInfo* raster = nullptr, unsigned sizeLimit = 0)", 1)
    return extracted.replace("const std::string& generationSignature)",
                             "const std::string& generationSignature = std::string{})", 1)

prefix = r"""
#include <algorithm>
#include "TextureInputRetries.h"
using Mus::TextureInputRetries;
#include <array>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
namespace RE { using FormID = std::uint32_t; struct BSGeometry {}; }
namespace logger {
    template<class... Args> void error(Args&&...) {}
    template<class... Args> void info(Args&&...) {}
}
struct GeometryData {
    struct GeometriesInfo {
        RE::BSGeometry* geometry;
        struct Info { unsigned count, vertexStart{}, vertexEnd{}, indicesStart{}, indicesEnd{}; unsigned vertexCount() const { return count; } } objInfo;
        std::uint64_t hash;
        Mus::TextureMergePriority mergePriority;
    };
    std::vector<GeometriesInfo> geometries;
    std::vector<std::array<float,3>> vertices;
};
using GeometryDataPtr = std::shared_ptr<GeometryData>;
namespace Shader { struct RasterShaderInfo { std::uint64_t bytecodeHash; bool usesVertexPositions; }; }
using GeometryIndex = std::unordered_map<RE::BSGeometry*, GeometryData::GeometriesInfo*>;
struct UpdateTextureSet {
    unsigned slot;
    std::string geometryName, textureName, srcTexturePath, detailTexturePath, overlayTexturePath, maskTexturePath;
    bool operator==(const UpdateTextureSet&) const = default;
};
using UpdateSet = std::vector<std::pair<RE::BSGeometry*, UpdateTextureSet>>;
std::vector<std::size_t> rasterHashBytes;
std::uint64_t XXH3_64bits(const void* bytes, std::size_t size) {
    rasterHashBytes.push_back(size);
    auto input = static_cast<const unsigned char*>(bytes);
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t i = 0; i < size; ++i) hash = (hash ^ input[i]) * 1099511628211ull;
    return hash;
}
struct TextureResource { std::vector<std::uint64_t> componentHashes; };
using TextureResourcePtr = std::shared_ptr<TextureResource>;
struct NormalMapResult {
    unsigned slot = 0, vertexCount = 0;
    RE::BSGeometry* geometry = nullptr;
    std::string geoName, texturePath, textureName;
    TextureResourcePtr texture;
    std::uint64_t hash = 0;
    bool existResource = false, diskCache = false;
    std::size_t auxiliaryKey = 0;
    Mus::TextureMergePriority mergePriority;
    bool operator==(const NormalMapResult&) const = default;
};
using UpdateResult = std::vector<NormalMapResult>;
struct TextureResourceData { std::string textureName; };
using TextureResourceDataPtr = std::shared_ptr<TextureResourceData>;
using ResourceDatas = std::vector<TextureResourceDataPtr>;
using MergedTextureGeometries = std::unordered_set<RE::BSGeometry*>;
struct NormalMapStore {
    std::unordered_map<std::uint64_t, TextureResourcePtr> cache;
    std::vector<std::uint64_t> calls;
    static NormalMapStore& GetSingleton() { static NormalMapStore store; return store; }
    void GetResource(std::uint64_t hash, TextureResourcePtr& resource, bool& disk) {
        calls.push_back(hash);
        const auto found = cache.find(hash);
        resource = found == cache.end() ? nullptr : found->second;
        disk = (hash & 1) != 0;
    }
};
std::uint64_t GetHash(const UpdateTextureSet& update, std::uint64_t geometryHash, const std::string& = {}) {
    auto value = geometryHash * 1099511628211ull + update.slot;
    for (unsigned char c : update.textureName) value = value * 131 + c;
    return value;
}
"""
suffix = r"""
void Check(bool value, const char* what, unsigned seed) {
    if (!value) throw std::runtime_error(std::string(what) + " case=" + std::to_string(seed));
}
int main() {
    std::array<RE::BSGeometry, 24> objects;
    std::mt19937 random(0x20261121);
    auto& store = NormalMapStore::GetSingleton();
    unsigned populatedResults = 0, totalCalls = 0;
    for (unsigned seed = 0; seed < 12000; ++seed) {
        const auto identity = [&](unsigned n) -> RE::BSGeometry* { return n == 23 ? nullptr : &objects[n]; };
        auto original = std::make_shared<GeometryData>();
        const unsigned geometryCount = random() % 32;
        for (unsigned i = 0; i < geometryCount; ++i)
            original->geometries.push_back({identity(random() % 24), {unsigned(random() % 5)}, random() % 32});
        UpdateSet updates;
        for (unsigned i = 0, n = random() % 42; i < n; ++i)
            updates.push_back({identity(random() % 24), {unsigned(random() % 3), std::to_string(i),
                "group" + std::to_string(random() % 6), (i % 2) ? "source" : "", "detail"}});
        // Seed both complete and mismatched resources. Repeated update identities
        // intentionally combine their hashes repeatedly, as the production API does.
        auto seeded = *original;
        for (const auto& update : updates) {
            auto found = std::find_if(seeded.geometries.begin(), seeded.geometries.end(),
                [&](const auto& geometry) { return geometry.geometry == update.first; });
            if (found != seeded.geometries.end()) found->hash = GetHash(update.second, found->hash);
        }
        std::map<std::string, std::vector<std::uint64_t>> groups;
        for (const auto& update : updates) {
            auto found = std::find_if(seeded.geometries.begin(), seeded.geometries.end(),
                [&](const auto& geometry) { return geometry.geometry == update.first; });
            if (found != seeded.geometries.end()) groups[update.second.textureName].push_back(found->hash);
        }
        store.cache.clear();
        for (auto& [name, hashes] : groups) {
            std::sort(hashes.begin(), hashes.end());
            hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
            for (auto hash : hashes) {
                if (random() % 3 == 0) continue;
                auto resource = std::make_shared<TextureResource>();
                resource->componentHashes = hashes;
                if (random() % 4 == 0) resource->componentHashes.push_back(12345);
                store.cache[hash] = resource;
            }
        }
        UpdateResult initial;
        // Existing results exercise the sharing pass and its first eligible match.
        for (unsigned i = 0, n = random() % 4; i < n; ++i) {
            NormalMapResult result;
            result.geometry = identity(random() % 24);
            result.textureName = "group" + std::to_string(random() % 6);
            result.vertexCount = random() % 5;
            result.existResource = random() % 2;
            result.diskCache = random() % 2;
            result.texture = std::make_shared<TextureResource>();
            initial.push_back(result);
        }
        auto a = std::make_shared<GeometryData>(*original), b = std::make_shared<GeometryData>(*original);
        auto ua = updates, ub = updates;
        auto ra = initial, rb = initial;
        ResourceDatas da, db;
        MergedTextureGeometries ma, mb;
        store.calls.clear();
        Baseline(7, a, ua, ma, da, ra);
        const auto calls = store.calls;
        store.calls.clear();
        const auto geometryIndex = Optimized(7, b, ub, mb, db, rb);
        for (const auto& update : ub) {
            const auto first = std::find_if(b->geometries.begin(), b->geometries.end(),
                [&](const auto& geometry) { return geometry.geometry == update.first; });
            Check(first != b->geometries.end() && geometryIndex.at(update.first) == &*first,
                "remaining generation uses first geometry identity", seed);
        }
        Check(ua == ub, "remaining updates/order", seed);
        for (std::size_t i = initial.size(); i < ra.size(); ++i)
        {
            ra[i].mergePriority.materialAndGeometry = ra[i].hash;
            ra[i].auxiliaryKey = TextureInputRetries::AuxiliaryKey(UpdateTextureSet{0, "", "", "", "detail"});
        }
        Check(ra == rb, "cache results/order/aliases", seed);
        Check(ma == mb, "merged geometries", seed);
        Check(calls == store.calls, "cache lookup sequence", seed);
        Check(da.size() == db.size(), "resource-data count", seed);
        for (std::size_t i = 0; i < da.size(); ++i)
            Check(da[i]->textureName == db[i]->textureName, "resource-data order", seed);
        for (std::size_t i = 0; i < a->geometries.size(); ++i)
            Check(a->geometries[i].hash == b->geometries[i].hash, "hash/first-match mutation", seed);
        populatedResults += ra.size() > initial.size();
        totalCalls += calls.size();
    }
    // Equal-size components must select the same cached representative regardless
    // of the incoming scene traversal order, matching the canonical merge order.
    UpdateTextureSet setting{0, "mesh", "shared", "source", "detail"};
    auto canonical = std::make_shared<GeometryData>();
    std::vector<std::uint64_t> components;
    for (unsigned i = 0; i < 3; ++i) {
        canonical->geometries.push_back({&objects[i], {100}, 10 + i});
        components.push_back(GetHash(setting, 10 + i));
    }
    std::sort(components.begin(), components.end());
    store.cache.clear();
    for (auto hash : components) {
        auto resource = std::make_shared<TextureResource>();
        resource->componentHashes = components;
        store.cache.emplace(hash, resource);
    }
    std::array<unsigned,3> permutation{0,1,2};
    do {
        auto data = std::make_shared<GeometryData>(*canonical);
        UpdateSet updates;
        for (auto i : permutation) updates.push_back({&objects[i], setting});
        UpdateResult results;ResourceDatas resources;MergedTextureGeometries merged;
        store.calls.clear();
        Optimized(7, data, updates, merged, resources, results);
        Check(updates.empty() && results.size() == 3, "cache permutation completeness", 12000);
        Check(store.calls.front() == components.front(), "cache representative depends on input order", 12000);
        for (const auto& result : results)
            Check(result.texture == store.cache.at(components.front()), "cache alias representative differs", 12000);
    } while (std::next_permutation(permutation.begin(), permutation.end()));
    for (bool gpu : {false, true}) {
        Shader::RasterShaderInfo shader{19, false};
        auto data = std::make_shared<GeometryData>(*canonical);
        UpdateSet updates;
        for (unsigned i = 0; i < 3; ++i) updates.push_back({&objects[i], setting});
        UpdateResult results; ResourceDatas resources; MergedTextureGeometries merged;
        Optimized(7, data, updates, merged, resources, results, {}, gpu ? &shader : nullptr, 4096);
        for (unsigned i = 0; i < 3; ++i) {
            const auto& entry = data->geometries[i];
            const auto old = GetHash(setting, 10 + i);
            Check(entry.mergePriority.materialAndGeometry == old && entry.hash != old,
                "size cap must affect cache keys only", 12002);
        }
    }
    // Only one mesh needs an image; 63 others contribute to the shared weld/position context.
    std::array<RE::BSGeometry, 64> weldGroup;
    for (bool positions : {false, true}) for (bool hasOutput : {false, true}) {
        auto data = std::make_shared<GeometryData>();
        for (unsigned i = 0; i < weldGroup.size(); ++i)
            data->geometries.push_back({&weldGroup[i], {3, i*3, i*3+3, i*3, i*3+3}, i+1});
        data->vertices.resize(3*weldGroup.size());
        UpdateSet updates{{hasOutput ? &weldGroup.back() : nullptr, setting}};
        UpdateResult results; ResourceDatas resources; MergedTextureGeometries merged;
        Shader::RasterShaderInfo shader{19, positions};
        rasterHashBytes.clear();
        Optimized(7, data, updates, merged, resources, results, {}, &shader);
        const auto vertexBytes = sizeof(data->vertices.front());
        std::vector<std::size_t> expected;
        if (hasOutput) {
            if (positions) expected = {data->vertices.size()*vertexBytes, 3*vertexBytes, 8*sizeof(std::uint64_t)};
            else expected = {3*sizeof(std::uint64_t)};
        }
        Check(rasterHashBytes == expected, "raster hashing exceeded output and batch inputs", 12001);
        for (unsigned i=0; i+1<weldGroup.size(); ++i)
            Check(data->geometries[i].hash == i+1, "weld-only geometry hash changed", 12001);
    }
    std::cout << "PASS: 12000 complete-body differential cases plus cache permutations and weld-only context; result-producing cases="
              << populatedResults << "; cache lookups=" << totalCalls << '\n';
}
"""
order = (root / "include/TextureMergeOrder.h").read_text(encoding="utf-8-sig")
hashes = (root / "include/GeometryContentHash.h").read_text(encoding="utf-8-sig")
raster_keys = hashes[hashes.index("inline std::uint64_t RasterShaderComponentHash("):hashes.index("inline std::uint64_t GeometryContentHash(")]
prepare = new[new.index("void ObjectNormalMapUpdater::SetRasterCacheKeys("):new.index("ObjectNormalMapUpdater::GeometryIndex ObjectNormalMapUpdater::LoadCacheResource(")]
Path(sys.argv[1]).write_text(order + "\nusing Mus::BeforeTextureMerge;\n" + prefix + raster_keys +
    prepare.replace("ObjectNormalMapUpdater::SetRasterCacheKeys", "SetRasterCacheKeys", 1) +
    body(old, "Baseline") + body(new, "Optimized") + suffix, encoding="utf-8")
print(f"Generated differential harness against {baseline}")
