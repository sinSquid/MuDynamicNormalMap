"""Generate a D3D11 WARP test of the production raster slot bindings and state guard.

Usage: python tests/raster_bindings_regression.py OUTPUT.cpp
Compile with MSVC /std:c++20 /EHsc and link d3d11.lib.
"""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
header = (root / "include/ObjectNormalMapUpdater.h").read_text(encoding="utf-8-sig")
source = (root / "src/ObjectNormalMapUpdater.cpp").read_text(encoding="utf-8-sig")
guards = header[header.index("class ShaderBackup {"):header.index("class MergeTextureBackup")]
raster = source[source.index("cbData.vertexEnd = a_data->vertices.size()"):source.index("// Reuse absolute ranges in both phases")]
setup = raster[raster.index("ID3D11ShaderResourceView* const inputs"):raster.index("const auto dispatchChunk")]
bind = raster[raster.index("context->CSSetShaderResources("):raster.index("context->CSSetSamplers(")]

prefix = r"""
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <cstdio>
#include <stdexcept>
using Microsoft::WRL::ComPtr;
namespace Shader { struct ShaderManager { using ComputeShader = ComPtr<ID3D11ComputeShader>; }; }
void check(bool ok) { if (!ok) throw std::runtime_error("unexpected D3D11 raster state"); }
"""
test = r"""
using SRV = ComPtr<ID3D11ShaderResourceView>;
using UAV = ComPtr<ID3D11UnorderedAccessView>;
struct Geometry { SRV positionSRV, uvSRV, normalSRV, tangentSRV, bitangentSRV, indicesSRV; };
struct Textures { SRV srcShaderResourceView, detailShaderResourceView, overlayShaderResourceView, maskShaderResourceView; };
void checkViews(ID3D11DeviceContext* context, const std::array<SRV,11>& expected, const std::array<UAV,3>& targets) {
    ID3D11ShaderResourceView* ins[11]{};
    ID3D11UnorderedAccessView* outs[3]{};
    context->CSGetShaderResources(0,11,ins);
    context->CSGetUnorderedAccessViews(0,3,outs);
    for(UINT i=0;i<11;++i) { check(ins[i]==expected[i].Get()); if(ins[i]) ins[i]->Release(); }
    for(UINT i=0;i<3;++i) { check(outs[i]==targets[i].Get()); if(outs[i]) outs[i]->Release(); }
}
int main() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)));
    std::array<SRV,16> views; std::array<UAV,16> targets;
    for(UINT i=0;i<views.size();++i) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=desc.Height=2;desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
        desc.Format=DXGI_FORMAT_R32_UINT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        ComPtr<ID3D11Texture2D> texture;
        check(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&texture)));
        check(SUCCEEDED(device->CreateShaderResourceView(texture.Get(),nullptr,&views[i])));
        check(SUCCEEDED(device->CreateUnorderedAccessView(texture.Get(),nullptr,&targets[i])));
    }
    for(bool sparse : {false,true}) for(bool positions : {false,true}) for(bool earlyReturn : {false,true}) {
        std::array<SRV,11> external{}, active{};
        std::array<UAV,3> externalOut{targets[10],targets[11],targets[12]};
        std::array<UAV,3> activeOut{targets[0],targets[1],targets[12]};
        for(UINT i=0;i<10;++i) {
            external[i]=sparse && i%2 ? nullptr : views[sparse && i==4 ? 0 : i];
            active[i]=(!positions && i==0) || (sparse && i>5) ? nullptr : views[i+2];
            context->CSSetShaderResources(i,1,external[i].GetAddressOf());
        }
        // The untouched slots are outside the plugin's saved range.
        external[10]=active[10]=views[13];
        context->CSSetShaderResources(10,1,external[10].GetAddressOf());
        for(UINT i=0;i<3;++i) context->CSSetUnorderedAccessViews(i,1,externalOut[i].GetAddressOf(),nullptr);
        Geometry geometry{active[0],active[1],active[2],active[3],active[4],active[5]}; auto* geoData=&geometry;
        Textures textures{active[6],active[7],active[8],active[9]}; auto* newResourceData=&textures;
        auto& dstUnorderedAccessView=activeOut[0];auto& pixelOwnerUAV=activeOut[1];
        SETUP_VIEWS
        {
            UpdateNormalMapBackup backup;
            ShaderBackupGuard guard(context.Get(),backup);
            if(!earlyReturn) {
                BIND_VIEWS
                checkViews(context.Get(),active,activeOut);
            }
        }
        checkViews(context.Get(),external,externalOut);
        context->ClearState();
    }
    // A caller can leave append counters in u0/u1. Rebinding the saved views
    // must preserve both hidden counts.
    std::array<UAV,2> append;
    for(auto& view:append) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth=128; bd.StructureByteStride=4; bd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bd.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
        ComPtr<ID3D11Buffer> buffer;
        check(SUCCEEDED(device->CreateBuffer(&bd,nullptr,&buffer)));
        D3D11_UNORDERED_ACCESS_VIEW_DESC vd{};
        vd.ViewDimension=D3D11_UAV_DIMENSION_BUFFER; vd.Buffer.NumElements=32; vd.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_APPEND;
        check(SUCCEEDED(device->CreateUnorderedAccessView(buffer.Get(),&vd,&view)));
    }
    ID3D11UnorderedAccessView* slots[]{append[0].Get(),append[1].Get()};
    const UINT initial[]{7,19};
    context->CSSetUnorderedAccessViews(0,2,slots,initial);
    {
        UpdateNormalMapBackup backup;
        ShaderBackupGuard guard(context.Get(),backup);
        ID3D11UnorderedAccessView* replacements[]{targets[0].Get(),targets[1].Get()};
        context->CSSetUnorderedAccessViews(0,2,replacements,nullptr);
    }
    D3D11_BUFFER_DESC readDesc{}; readDesc.ByteWidth=8;
    ComPtr<ID3D11Buffer> counts, staging;
    check(SUCCEEDED(device->CreateBuffer(&readDesc,nullptr,&counts)));
    for(UINT i=0;i<2;++i) context->CopyStructureCount(counts.Get(),i*sizeof(UINT),slots[i]);
    readDesc.Usage=D3D11_USAGE_STAGING; readDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    check(SUCCEEDED(device->CreateBuffer(&readDesc,nullptr,&staging)));
    context->CopyResource(staging.Get(),counts.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(SUCCEEDED(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped)));
    const UINT* actual=static_cast<const UINT*>(mapped.pData);
    check(actual[0]==initial[0] && actual[1]==initial[1]);
    context->Unmap(staging.Get(),0);
    std::puts("PASS: raster inputs/outputs, aliasing, untouched slots, early return and append counters");
}
"""
Path(sys.argv[1]).write_text(prefix + guards + test.replace("SETUP_VIEWS", setup).replace("BIND_VIEWS", bind), encoding="utf8")
