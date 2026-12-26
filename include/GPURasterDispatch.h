#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace Mus {
    // A tile lane owns a fixed residue class. A wrapped texel must never
    // belong to two lanes of the same triangle, even across multiple periods.
    inline unsigned RasterTileEdge(unsigned width, unsigned height, bool supported) {
        if (!supported || std::min(width, height) < 1024) return 1;
        const unsigned edge = std::min(width, height) >= 4096 ? 8 : 4;
        return width % edge == 0 && height % edge == 0 ? edge : 1;
    }

    inline unsigned RasterChunkLimit(unsigned requested, unsigned edge) {
        return std::min(requested, (64u * 65535u) / (edge * edge));
    }

    struct GPURasterChunk {
        std::uint32_t indicesStart, indicesEnd;
        bool parallelRaster;
    };

    // Classification can split one scheduled task into several dispatches.
    // Only resolution-based batches pay the worker cooldown.
    template <class Submit>
    void ForEachRasterBatch(std::span<const GPURasterChunk> chunks, std::uint32_t maxTriangles, Submit submit) {
        while (!chunks.empty()) {
            std::size_t count = 1;
            while (count < chunks.size() &&
                (chunks[count].indicesEnd - chunks.front().indicesStart) / 3 <= maxTriangles) ++count;
            submit(chunks.first(count));
            chunks = chunks.subspan(count);
        }
    }

    // Classify shader-sized blocks, then coalesce adjacent blocks of the same
    // kind. This bounds wasted wide dispatch lanes to 63 small triangles near
    // a large one without turning alternating inputs into one dispatch per face.
    template <class ClassifyBlock>
    std::vector<GPURasterChunk> PlanGPURasterChunks(std::uint32_t indicesStart, std::size_t triangleCount,
        std::uint32_t maxTrianglesPerChunk, ClassifyBlock classifyBlock) {
        std::vector<GPURasterChunk> result;
        // Absolute indices and the exclusive end are 32-bit shader constants.
        const auto available = (std::numeric_limits<std::uint32_t>::max)() - indicesStart;
        if (!triangleCount || !maxTrianglesPerChunk || triangleCount > available / 3u) return result;
        const auto total = static_cast<std::uint32_t>(triangleCount);
        maxTrianglesPerChunk = std::min(maxTrianglesPerChunk, 64u * 65535u);
        const auto blockSize = std::min(64u, maxTrianglesPerChunk);
        for (std::uint32_t first = 0; first < total;) {
            const auto end = first + std::min(total - first, blockSize);
            const auto beginIndex = indicesStart + first * 3;
            const auto endIndex = indicesStart + end * 3;
            bool parallel = false;
            if (!classifyBlock(beginIndex, endIndex, parallel)) return {};
            if (!result.empty() && result.back().parallelRaster == parallel &&
                (endIndex - result.back().indicesStart) / 3 <= maxTrianglesPerChunk)
                result.back().indicesEnd = endIndex;
            else
                result.push_back({beginIndex, endIndex, parallel});
            first = end;
        }
        return result;
    }

    inline std::vector<GPURasterChunk> PlanGPURasterChunks(std::uint32_t indicesStart,
        std::span<const std::uint8_t> largeTriangles, std::uint32_t maxTrianglesPerChunk) {
        return PlanGPURasterChunks(indicesStart, largeTriangles.size(), maxTrianglesPerChunk,
            [&](std::uint32_t beginIndex, std::uint32_t endIndex, bool& parallel) {
                const auto first = (beginIndex - indicesStart) / 3;
                const auto end = (endIndex - indicesStart) / 3;
                parallel = std::any_of(largeTriangles.begin() + first, largeTriangles.begin() + end,
                    [](std::uint8_t large) { return large != 0; });
                return true;
            });
    }
}
