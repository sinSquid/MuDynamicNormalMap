#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include <xxhash.h>
namespace Mus {
    inline std::uint64_t RasterShaderComponentHash(std::uint64_t componentHash, std::uint64_t shaderHash) {
        const std::array<std::uint64_t, 3> parts{0x4d444e4d43533031ull, componentHash, shaderHash};
        return XXH3_64bits(parts.data(), sizeof(parts));
    }

    inline std::uint64_t RasterPositionComponentHash(std::uint64_t geometryHash, std::uint64_t shaderHash,
        std::uint64_t positionsHash, std::uint32_t vertexStart, std::uint32_t vertexEnd,
        std::uint32_t indicesStart, std::uint32_t indicesEnd) {
        // Legacy geometry keys are local to each shape. The shader can read the
        // complete position buffer using absolute indices and dispatch offsets.
        const std::array<std::uint64_t, 8> parts{0x4d444e4d504f5332ull, geometryHash, shaderHash,
            positionsHash, vertexStart, vertexEnd, indicesStart, indicesEnd};
        return XXH3_64bits(parts.data(), sizeof(parts));
    }

    inline std::uint64_t GeometryContentHash(std::span<const std::byte> normals,
        std::span<const std::byte> uvs, std::span<const std::byte> tangents,
        std::span<const std::byte> bitangents, std::span<const std::uint32_t> indices,
        std::uint32_t vertexStart) {
        std::vector<std::uint32_t> localIndices;
        if (vertexStart != 0) {
            localIndices.reserve(indices.size());
            for (auto index : indices) localIndices.push_back(index - vertexStart);
            indices = localIndices;
        }
        // Domain marker also prevents reusing old normal-only cache keys.
        const std::array<std::uint64_t, 6> parts{0x4d444e4d47454f34ull,
            XXH3_64bits(normals.data(), normals.size()), XXH3_64bits(uvs.data(), uvs.size()),
            XXH3_64bits(tangents.data(), tangents.size()), XXH3_64bits(bitangents.data(), bitangents.size()),
            XXH3_64bits(indices.data(), indices.size_bytes())};
        return XXH3_64bits(parts.data(), sizeof(parts));
    }
}
