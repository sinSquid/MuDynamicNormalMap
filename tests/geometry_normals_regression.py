"""Extract real face/normal generation into an offline serial harness.
Usage: python tests/geometry_normals_regression.py OUTPUT.cpp [BASE_REVISION]
"""
from pathlib import Path
import subprocess
import sys
root=Path(__file__).resolve().parents[1]
def input_text(path):
    if len(sys.argv)>2:
        return subprocess.check_output(['git','show',sys.argv[2]+':'+path],cwd=root).decode('utf-8-sig')
    return (root/path).read_text(encoding='utf-8-sig')

source=input_text('src/Geometry.cpp')
header=input_text('include/Geometry.h')
start=header.index('struct FaceNormal {') if 'struct FaceNormal {' in header else header.index('std::vector<DirectX::XMFLOAT3> faceNormals;')
weld=header[header.index('std::vector<std::vector<std::uint32_t>> weldedVertices;'):start]
faces=header[start:header.index('inline bool IsSameGeometry',start)].replace('tbb::concurrent_vector', 'std::vector')
a=source.index('void GeometryData::CreateFaceData(')
b=source.index('void GeometryData::Subdivision(',a)
code=source[a:b]
prefix=r"""
#include <DirectXMath.h>
#include <algorithm>
#include <vector>
#include <cstdint>
#include <string>
#include <cmath>
#include <iostream>
#include <stdexcept>
namespace logger { template<class... T> void debug(T&&...){} }
template<class... T> void PerformanceLog(T&&...){}
namespace tbb {
    template<class T> struct blocked_range { T first,last; blocked_range(T a,T b):first(a),last(b){} T begin()const{return first;}T end()const{return last;} };
    struct auto_partitioner{};
    template<class R,class F> void parallel_for(R range,F body,auto_partitioner){body(range);}
}
struct Config {
    static Config& GetSingleton(){static Config c;return c;}
    bool GetGeometryDataTime(){return false;}
    bool GetAllowInvertNormalSmooth(){return false;}
};
struct Pool{template<class F>void Execute(F body){body();}};
const auto emptyVector=DirectX::XMVectorZero();
constexpr float floatPrecision=1e-6f;
struct GeometryData {
    struct Info {bool hasNormals=false,hasTangents=false,hasBitangents=false;std::string name;};
    struct ObjectInfo {Info info;unsigned vertexStart=0,vertexEnd=3,normalStart=0,normalEnd=0,tangentStart=0,tangentEnd=0,bitangentStart=0,bitangentEnd=0;};
    struct Geo{ObjectInfo objInfo;};
    Pool pool;Pool* tp=&pool;Info mainInfo;std::vector<Geo> geometries{Geo{}};
    std::vector<DirectX::XMFLOAT3> vertices,normals,tangents,bitangents;
    std::vector<DirectX::XMFLOAT2> uvs;
    std::vector<unsigned> indices;
    struct PosEntry { unsigned key,index; };
    bool IsSameGeometry(unsigned a,unsigned b) const { return (a<2)==(b<2); }
    WELD_AND_FACE_STORAGE
#ifdef DEFER_FACE_TANGENTS
    void CreateFaceData(bool);
#else
    void CreateFaceData();
#endif
    void RecalculateNormals(float);
};
"""
suffix=r"""
static void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
int main(){
    {
        GeometryData groups;
        groups.weldedVertices.resize(4);
        groups.AddWeldVertices({{10,0},{11,1},{12,2},{13,3}});
        // 0 and 2 only meet in the wider cross-geometry boundary bucket;
        // 1 and 3 each belong to a single-position group.
        groups.AddWeldBoundaryVertices({{1,0},{1,2},{2,1},{3,3}});
        for(unsigned i=0;i<4;++i) {
            auto& raw=groups.weldedVertices[i];
            std::sort(raw.begin(),raw.end());
            raw.erase(std::unique(raw.begin(),raw.end()),raw.end());
#ifdef IMPLICIT_SELF
            const auto range=groups.GetWeldedGroup(i);
            const std::vector<unsigned> actual(range.begin(),range.end());
            if(i==1||i==3)Check(raw.empty(),"isolated vertex allocated a weld entry");
#else
            const auto& actual=raw;
#endif
            const auto expected=(i==0||i==2)?std::vector<unsigned>{0,2}:std::vector<unsigned>{i};
            Check(actual==expected,"boundary-only weld lost the source or a partner");
        }
    }
    for(float angle:{0.f,60.f}) for(float uvSign:{1.f,-1.f}) {
        GeometryData geometry;
        geometry.vertices={{0,0,0},{1,0,0},{0,1,0}};
        geometry.uvs={{0,0},{uvSign,0},{0,1}};
        // The second triangle has zero area and shares two valid vertices.
        geometry.indices={0,1,2,0,0,1};
#ifdef STABLE_FACES
        geometry.vertexToFaceMap.Build(3,geometry.indices);
        const auto adjacent=geometry.vertexToFaceMap[0];
        Check(adjacent.size()==3 && adjacent[0]==0 && adjacent[1]==1 && adjacent[2]==1,
              "face order or repeated triangle corners lost");
#else
        geometry.vertexToFaceMap={{0,1},{0,1},{0}};
#endif
#ifdef IMPLICIT_SELF
        geometry.weldedVertices.resize(3);
#else
        geometry.weldedVertices={{0},{1},{2}};
#endif
#ifdef DEFER_FACE_TANGENTS
        geometry.CreateFaceData(false);
        Check(geometry.faceTangents.empty(),"intermediate pass created tangents");
        Check(geometry.faceNormals.size()==2,"intermediate pass omitted face normals");
        // The last deformation must feed the final tangent pass.
        geometry.vertices[1].x=2.f;
#else
        geometry.vertices[1].x=2.f;
        geometry.CreateFaceData();
#endif
        geometry.RecalculateNormals(angle);
        Check(geometry.faceTangents.size()==2 && std::abs(geometry.faceTangents[0].tangent.x-2.f*uvSign)<.001f,
            "final tangents did not use the latest vertices");
        Check(geometry.normals.size()==3,"zero smoothing produced no normals");
        for(const auto& normal:geometry.normals){
            Check(std::isfinite(normal.x)&&std::isfinite(normal.y)&&std::isfinite(normal.z),"degenerate face contaminated normal");
            Check(std::abs(normal.z-1.f)<.001f,"valid neighbor normal lost");
        }
        for(const auto& tangent:geometry.tangents)
            Check(std::isfinite(tangent.x)&&std::isfinite(tangent.y)&&std::isfinite(tangent.z),"nonfinite tangent");
        Check(geometry.geometries[0].objInfo.normalEnd==3,"normal offsets absent");
        for(const auto& tangent:geometry.tangents)
            Check(std::abs(tangent.x-uvSign)<.001f,"UV tangent orientation lost");
        for(const auto& bitangent:geometry.bitangents)
            Check(std::abs(bitangent.y-1.f)<.001f,"mirrored UV bitangent handedness lost");
    }
    std::cout<<"PASS: actual CreateFaceData/RecalculateNormals, zero-area neighbor, 0/60-degree smoothing, mirrored UV handedness\n";
}
"""
mode = '#define DEFER_FACE_TANGENTS\n' if 'CreateFaceData(bool' in code else ''
if 'GetWeldedGroup' in weld:
    mode += '#define IMPLICIT_SELF\n'
if 'VertexFaces vertexToFaceMap' in faces:
    mode += '#define STABLE_FACES\n' + input_text('include/VertexFaces.h') + '\nusing Mus::VertexFaces;\n'
Path(sys.argv[1]).write_text(mode+prefix.replace('WELD_AND_FACE_STORAGE',weld+faces)+code+suffix,encoding='utf-8')
