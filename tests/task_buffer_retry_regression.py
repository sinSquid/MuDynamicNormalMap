"""Exercise the actual TaskManager temporary-buffer predicate with mesh fixtures."""
from pathlib import Path
import sys
root = Path(__file__).resolve().parents[1]
source = (root / "src/TaskManager.cpp").read_text(encoding="utf-8-sig")
a = source.index("bool GeometryBuffersPending(")
b = source.index("// Material writes", a)
prefix = r'''
#include <cassert>
#include <memory>
#include <vector>
namespace RE {
namespace BSGraphics { struct Vertex { enum { VF_VERTEX=1, VF_UV=2 }; }; }
struct Desc { unsigned flags=3, stride=16; bool HasFlag(unsigned flag) const { return (flags&flag)!=0; } unsigned GetSize(){return stride;} };
struct Buffer { unsigned char* rawVertexData=nullptr; };
struct Part { Buffer* buffData=nullptr; unsigned triangles=1; unsigned short* triList=nullptr; };
struct Skin { unsigned vertexCount=3,numPartitions=1; std::vector<Part> partitions; };
struct Shape { struct Data { unsigned vertexCount=3; } data; const auto& GetTrishapeRuntimeData() const {return data;} };
struct BSGeometry {
    bool tri=true; Shape shape; std::shared_ptr<Skin> skin;
    struct Data { Desc vertexDesc; } data;
    Shape* AsTriShape(){return tri?&shape:nullptr;}
    auto& GetGeometryRuntimeData(){return data;}
};
}
auto GetSkinPartition(RE::BSGeometry* geometry){return geometry->skin;}
'''
suffix = r'''
int main() {
    RE::BSGeometry geo;
    assert(!GeometryBuffersPending(nullptr));
    geo.tri=false; assert(!GeometryBuffersPending(&geo)); geo.tri=true;
    geo.data.vertexDesc.flags=1; assert(!GeometryBuffersPending(&geo)); geo.data.vertexDesc.flags=3;
    assert(GeometryBuffersPending(&geo)); // A skin instance with no partition ready yet.
    geo.skin=std::make_shared<RE::Skin>();
    assert(GeometryBuffersPending(&geo));
    geo.skin->partitions.emplace_back();
    assert(GeometryBuffersPending(&geo));
    RE::Buffer buffer;
    geo.skin->partitions[0].buffData=&buffer;
    assert(GeometryBuffersPending(&geo));
    unsigned char raw[48]{};
    buffer.rawVertexData=raw;
    assert(GeometryBuffersPending(&geo)); // Triangle data is still pending.
    unsigned short indices[]{0,1,2};
    geo.skin->partitions[0].triList=indices;
    assert(!GeometryBuffersPending(&geo));
    geo.shape.data.vertexCount=0; geo.skin->vertexCount=0;
    assert(GeometryBuffersPending(&geo));
    geo.skin->vertexCount=3; assert(!GeometryBuffersPending(&geo));
    geo.skin->numPartitions=0; assert(GeometryBuffersPending(&geo)); geo.skin->numPartitions=1;
    geo.data.vertexDesc.stride=0; assert(GeometryBuffersPending(&geo)); geo.data.vertexDesc.stride=16;
    indices[1]=99;
    assert(!GeometryBuffersPending(&geo)); // Present but invalid indices are not a missing-buffer retry.
}
'''
Path(sys.argv[1]).write_text(prefix + source[a:b] + suffix, encoding="utf-8")
