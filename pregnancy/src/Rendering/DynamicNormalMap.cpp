// SPDX-License-Identifier: GPL-3.0-only
#include "pch.h"
#include "Rendering/DynamicNormalMap.h"
#include "Core/Config.h"
#include "Core/TextureCache.h"
#include <DirectXPackedVector.h>
#include "Actor/ActorManager.h"
#include "Rendering/MuBridge.h"
#include "Compat/OSkin.h"
#include "Lifecycle.h"

namespace PNS {
    namespace {
        using namespace Rendering;
        float Half(const std::uint8_t* data) {
            std::uint16_t value; std::memcpy(&value, data, sizeof(value));
            return DirectX::PackedVector::XMConvertHalfToFloat(value);
        }
        struct MaskMesh {
            std::vector<MaskVertex> vertices;
            std::vector<std::uint16_t> indices;
        };

        // A single bounded, value-keyed entry. Never retain game buffers or actor identities.
        std::vector<std::uint8_t> MeshMask(MaskMesh mesh, const PregnancyRegion& region) {
            if (mesh.vertices.empty()) return {};
            struct Cache {
                MaskMesh mesh;
                PregnancyRegion region;
                std::vector<std::uint8_t> pixels;
            };
            static thread_local Cache last;
            if (last.mesh.vertices.size() == mesh.vertices.size() &&
                !std::memcmp(&last.region, &region, sizeof(region)) &&
                !std::memcmp(last.mesh.vertices.data(), mesh.vertices.data(), mesh.vertices.size() * sizeof(MaskVertex)) &&
                last.mesh.indices == mesh.indices) return last.pixels;
            auto pixels = RasterizePregnancyMask(mesh.vertices, mesh.indices, region);
            if (mesh.indices.size() <= 512 * 1024 && !pixels.empty())
                last = Cache{std::move(mesh), region, pixels};
            return pixels;
        }

        MaskMesh CaptureMesh(RE::BSGeometry* geometry, bool skinOnly) {
            auto* shape = geometry->AsTriShape();
            if (!shape) return {};
            auto& runtime = geometry->GetGeometryRuntimeData();
            auto extract = [&](RE::BSGraphics::TriShape* data, RE::BSGraphics::VertexDesc desc, unsigned count, std::span<const std::uint16_t> indices) {
                if (!data || !data->rawVertexData || count == 0 || count > 65535 || indices.empty()) return MaskMesh{};
                if (!desc.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX) || !desc.HasFlag(RE::BSGraphics::Vertex::VF_UV)) return MaskMesh{};
                std::uint64_t bits;
                std::memcpy(&bits, &desc, sizeof(bits));
                const unsigned stride = static_cast<unsigned>(bits & 15) * 4;
                const auto uvOffset = desc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_TEXCOORD0);
                const bool full = uvOffset >= 16 || desc.HasFlag(RE::BSGraphics::Vertex::VF_FULLPREC);
                if (uvOffset < (full ? 12u : 8u) || uvOffset + 4 > stride) return MaskMesh{};
                std::vector<MaskVertex> vertices; vertices.reserve(count);
                for (unsigned i=0; i<count; ++i) {
                    const auto* v = data->rawVertexData + size_t(i)*stride;
                    MaskVertex vertex{};
                    if (full) std::memcpy(&vertex.x,v,3*sizeof(float));
                    else { vertex.x = Half(v); vertex.y = Half(v+2); vertex.z = Half(v+4); }
                    vertex.u = Half(v+uvOffset); vertex.v = Half(v+uvOffset+2);
                    vertices.push_back(vertex);
                }
                return MaskMesh{std::move(vertices), {indices.begin(), indices.end()}};
            };
            const auto& counts = shape->GetTrishapeRuntimeData();
            if (auto* skin = runtime.skinInstance.get(); skinOnly && skin && skin->skinPartition) {
                auto* partitions = skin->skinPartition.get();
                if (partitions->numPartitions && partitions->numPartitions <= partitions->partitions.size() && partitions->partitions.data()) {
                    std::vector<std::uint16_t> indices;
                    for (unsigned i = 0; i < partitions->numPartitions; ++i) {
                        const auto& part = partitions->partitions[i];
                        if (part.triList && part.triangles)
                            indices.insert(indices.end(), part.triList, part.triList + size_t(part.triangles)*3);
                    }
                    const auto& first = partitions->partitions[0];
                    return extract(first.buffData, first.vertexDesc, partitions->vertexCount, indices);
                }
            }
            if (skinOnly) return {};
            auto* data = runtime.rendererData;
            if (!data || !data->rawIndexData) return {};
            return extract(data, runtime.vertexDesc, counts.vertexCount, {data->rawIndexData, size_t(counts.triangleCount)*3});
        }

        RE::NiPointer<RE::NiSourceTexture> LoadNormal(const std::string& path) {
            if (path.empty()) return {};
            auto normalized = path;
            std::replace(normalized.begin(),normalized.end(),'/','\\');
            RE::NiPointer<RE::BSShaderTextureSet> set{RE::BSShaderTextureSet::Create()};
            if (!set) return {};
            set->SetTexturePath(RE::BSTextureSet::Texture::kNormal,normalized.c_str());
            RE::NiPointer<RE::NiSourceTexture> result;
            set->SetTexture(RE::BSTextureSet::Texture::kNormal,result); return result;
        }
        RE::NiPointer<RE::NiSourceTexture> LoadTarget(RE::Actor* actor, const BodyProfile& profile) {
            auto& cache = TextureCache::GetSingleton();
            const auto* base = actor->GetActorBase();
            if (!base) return {};
            const auto* race = actor->GetRace();
            auto directory = cache.ResolveRaceDir(race ? race->GetFormEditorID() : "");
            auto path = profile.pregnancyNormal.empty() ? cache.GetPregnancyTarget(directory,base->GetSex()==RE::SEX::kFemale,base->GetWeight()) : profile.pregnancyNormal;
            return LoadNormal(path);
        }
        class RendererLock {
        public:
            RendererLock() : renderer_(RE::BSGraphics::Renderer::GetSingleton()) { renderer_->Lock(); }
            ~RendererLock() { renderer_->Unlock(); }
        private: RE::BSGraphics::Renderer* renderer_;
        };
    }


    RE::BSLightingShaderMaterialBase* PrivateNormalMaterial(RE::FormID actorID, RE::BSGeometry* geometry) {
        if (!geometry || !SessionActive()) return nullptr;
        RendererLock lock;
        auto& runtime = geometry->GetGeometryRuntimeData();
        auto* source = netimmerse_cast<RE::BSLightingShaderProperty*>(runtime.shaderProperty.get());
        if (!source || !source->material) return nullptr;
        // Keep the old material alive until OSkin has checked its source identity.
        RE::NiPointer<RE::BSLightingShaderProperty> original{source};
        RE::NiPointer<RE::NiObject> copy{source->Clone()};
        auto* property = netimmerse_cast<RE::BSLightingShaderProperty*>(copy.get());
        if (!property || property == source) return nullptr;
        RE::BSTSmartPointer<RE::BSShaderMaterial> material{source->material->Create()};
        if (!material) return nullptr;
        material->CopyMembers(source->material);
        auto* lighting = skyrim_cast<RE::BSLightingShaderMaterialBase*>(material.get());
        if (!lighting) return nullptr;
        property->SetMaterial(material.get(), true);
        runtime.shaderProperty.reset(property);
        auto* installed = skyrim_cast<RE::BSLightingShaderMaterialBase*>(property->material);
        OSkin::OnMaterialCloned(actorID, geometry,
            skyrim_cast<RE::BSLightingShaderMaterialBase*>(original->material), installed);
        OnInstalledMaterialCloned(actorID, geometry,
            skyrim_cast<RE::BSLightingShaderMaterialBase*>(original->material), installed);
        return installed;
    }

    bool ReadAssignedNormal(const std::string& path, ComPtr<ID3D11Texture2D>& texture,
        ComPtr<ID3D11ShaderResourceView>& view) {
        if (!ModuleEnabled() || !SessionActive()) return false;
        auto skin = LoadNormal(path);
        if (!skin || !skin->rendererTexture || !skin->rendererTexture->resourceView) return false;
        auto* assigned = reinterpret_cast<ID3D11ShaderResourceView*>(skin->rendererTexture->resourceView);
        ComPtr<ID3D11Resource> resource;
        assigned->GetResource(resource.GetAddressOf());
        ComPtr<ID3D11Texture2D> input;
        if (!resource || FAILED(resource.As(&input))) return false;
        texture = std::move(input);
        view = assigned;
        return true;
    }

    BodyMask PrepareBodyMask(RE::Actor* actor, std::span<RE::BSGeometry* const> identities) {
        if (!ModuleEnabled() || !SessionActive() || !actor || identities.empty() ||
            ActorManager::GetSingleton().GetPregnancyLayer(actor->GetFormID()).first <= 0) return {};
        const auto& config = Config::GetSingleton().GetDynamicTextures();
        struct Candidate {
            RE::NiPointer<RE::BSGeometry> shape;
            std::size_t profile;
            bool tangent;
        };
        std::vector<Candidate> candidates;
        {
            RendererLock lock;
            auto* root = actor->Get3D();
            if (!root) return {};
            RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* geometry) {
                if (geometry && std::ranges::find(identities, geometry) != identities.end()) {
                    for (std::size_t i = 0; i < config.profiles.size(); ++i) {
                        const auto& entry = config.profiles[i];
                        if (config.bodyProfile != "Auto" && config.bodyProfile != entry.name) continue;
                        if (std::ranges::find(entry.nodes, geometry->name.c_str()) == entry.nodes.end()) continue;
                        auto* shader = netimmerse_cast<RE::BSLightingShaderProperty*>(geometry->GetGeometryRuntimeData().shaderProperty.get());
                        candidates.push_back({RE::NiPointer<RE::BSGeometry>{geometry}, i,
                            shader && !shader->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals)});
                        break;
                    }
                }
                return RE::BSVisit::BSVisitControl::kContinue;
            });
        }
        BodyMask result;
        for (const auto& candidate : candidates) {
            if (!result.pixels.empty() && result.profile != candidate.profile) continue;
            for (bool skinOnly : {true, false}) {
                MaskMesh snapshot;
                {
                    RendererLock lock;
                    snapshot = CaptureMesh(candidate.shape.get(), skinOnly);
                }
                auto part = MeshMask(std::move(snapshot), config.profiles[candidate.profile].belly);
                if (part.empty()) continue;
                result.profile = candidate.profile;
                result.tangent = candidate.tangent;
                if (result.pixels.empty()) result.pixels = std::move(part);
                else for (std::size_t i = 0; i < part.size(); ++i)
                    result.pixels[i] = std::max(result.pixels[i], part[i]);
                break;
            }
        }
        return result;
    }

    void ComposeMuBody(RE::Actor* actor, const BodyMask& prepared,
        ComPtr<ID3D11Texture2D>& texture, ComPtr<ID3D11ShaderResourceView>& view, std::string_view sourcePath, bool dinoBase) {
        if (!ModuleEnabled() || !SessionActive() || !actor) return;
        const auto [amount, stage] = ActorManager::GetSingleton().GetPregnancyLayer(actor->GetFormID());
        if (amount <= 0 || !texture || !view || prepared.pixels.empty()) return;
        D3D11_SHADER_RESOURCE_VIEW_DESC inputDesc{};
        view->GetDesc(&inputDesc);
        if (inputDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
            inputDesc.Format == DXGI_FORMAT_BC5_UNORM || inputDesc.Format == DXGI_FORMAT_BC5_SNORM) return;
        const auto& config = Config::GetSingleton().GetDynamicTextures();
        if (prepared.profile >= config.profiles.size()) return;
        const auto* profile = &config.profiles[prepared.profile];
        const bool tangent = dinoBase && prepared.tangent;
        const auto& mask = prepared.pixels;
        RendererLock lock;
        auto compatibleView = [&](RE::NiSourceTexture* src) -> ID3D11ShaderResourceView* {
            if (!src || !src->rendererTexture) return nullptr;
            auto* srv = reinterpret_cast<ID3D11ShaderResourceView*>(src->rendererTexture->resourceView);
            if (!srv) return nullptr;
            D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
            srv->GetDesc(&desc);
            ComPtr<ID3D11Device> expected, actual;
            view->GetDevice(&expected);
            srv->GetDevice(&actual);
            if (expected.Get() != actual.Get() || desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
                (!tangent && (desc.Format == DXGI_FORMAT_BC5_UNORM || desc.Format == DXGI_FORMAT_BC5_SNORM))) return nullptr;
            return srv;
        };
        RE::NiPointer<RE::NiSourceTexture> skin, target;
        const bool actorSkin = dinoBase || OSkin::Active();
        if (actorSkin)
            skin = LoadNormal(std::string(sourcePath));
        else if (!config.useActorSkin)
            skin = LoadNormal(profile->baseNormal.empty() ? config.baseNormal : profile->baseNormal);
        if (!stage.empty()) target = LoadNormal(stage);
        else if (config.usePregnancyTarget && (!actorSkin || !profile->pregnancyNormal.empty()))
            target = LoadTarget(actor, *profile);
        auto* detail = compatibleView(skin.get());
        if (actorSkin && !detail) return;
        auto* endpoint = compatibleView(target.get());
        ComPtr<ID3D11Device> device;
        texture->GetDevice(&device);
        ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        const float scale = config.maxResolution && !dinoBase ? std::min(1.0f, float(config.maxResolution) /
            std::max(desc.Width, desc.Height)) : 1.0f;
        NormalBlend blend;
        if (!blend.Initialize(device.Get()) || !blend.CreateOutput(std::max(1u, unsigned(scale*desc.Width)), std::max(1u, unsigned(scale*desc.Height))) ||
            !blend.SetMask(mask, 256) || !blend.Render(context.Get(), view.Get(), endpoint,
            {amount, config.smoothing, config.blurRadius, endpoint != nullptr, dinoBase}, detail)) {
            logger::warn("Pregnancy composition failed on {:08X}: {}", actor->GetFormID(), blend.Error());
            return;
        }
        texture = blend.Texture();
        view = blend.View();
    }
}
