#pragma once

#include <cstdint>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <wrl/client.h>
#include <xxhash.h>

namespace Mus::Shader {
    enum class RasterPositionInput { Incompatible, Unused, Required };

    struct RasterShaderInfo {
        std::uint64_t bytecodeHash{};
        bool usesVertexPositions{};
        bool supportsTiledRaster{};
    };

    inline RasterPositionInput InspectRasterShader(ID3DBlob* bytecode, bool* supportsTiles = nullptr) {
        using Input = RasterPositionInput;
        Microsoft::WRL::ComPtr<ID3D11ShaderReflection> reflection;
        if (!bytecode || FAILED(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(),
            IID_PPV_ARGS(&reflection)))) return Input::Incompatible;

        D3D11_SHADER_INPUT_BIND_DESC owner{};
        D3D11_SHADER_VARIABLE_DESC parallel{};
        if (FAILED(reflection->GetResourceBindingDescByName("pixelOwner", &owner)) ||
            owner.Type != D3D_SIT_UAV_RWTYPED || owner.BindPoint != 1 ||
            owner.ReturnType != D3D_RETURN_TYPE_UINT || owner.Dimension != D3D_SRV_DIMENSION_TEXTURE2D ||
            FAILED(reflection->GetConstantBufferByName("ConstBuffer")->GetVariableByName("parallelRaster")->GetDesc(&parallel)) ||
            parallel.StartOffset != 48 || parallel.Size != sizeof(UINT) || !(parallel.uFlags & D3D_SVF_USED))
            return Input::Incompatible;

        D3D11_SHADER_DESC shader{};
        if (FAILED(reflection->GetDesc(&shader))) return Input::Incompatible;
        if (supportsTiles) {
            D3D11_SHADER_VARIABLE_DESC tile{};
            UINT x{}, y{}, z{};
            reflection->GetThreadGroupSize(&x, &y, &z);
            *supportsTiles = x == 64 && y == 1 && z == 1 &&
                SUCCEEDED(reflection->GetConstantBufferByName("ConstBuffer")->GetVariableByName("rasterTileEdge")->GetDesc(&tile)) &&
                tile.StartOffset == 52 && tile.Size == sizeof(UINT) && (tile.uFlags & D3D_SVF_USED);
        }
        for (UINT i = 0; i < shader.BoundResources; ++i) {
            D3D11_SHADER_INPUT_BIND_DESC binding{};
            if (FAILED(reflection->GetResourceBindingDesc(i, &binding))) return Input::Incompatible;
            if (binding.BindPoint != 0) continue;
            switch (binding.Type) {
            case D3D_SIT_STRUCTURED:
                // For a structured SRV, DXBC reflection puts the byte stride in NumSamples.
                return binding.Dimension == D3D_SRV_DIMENSION_BUFFER && binding.NumSamples == 12 && binding.BindCount == 1
                    ? Input::Required : Input::Incompatible;
            case D3D_SIT_TEXTURE:
            case D3D_SIT_TBUFFER:
            case D3D_SIT_BYTEADDRESS:
                return Input::Incompatible;
            default:
                break; // b0, s0 and u0 occupy separate register spaces from t0.
            }
        }
        return Input::Unused;
    }

    inline bool ReadRasterShaderInfo(ID3DBlob* bytecode, RasterShaderInfo& info) {
        bool supportsTiles = false;
        const auto input = InspectRasterShader(bytecode, &supportsTiles);
        if (input == RasterPositionInput::Incompatible) return false;
        info = {XXH3_64bits(bytecode->GetBufferPointer(), bytecode->GetBufferSize()),
                input == RasterPositionInput::Required, supportsTiles};
        return true;
    }
}
