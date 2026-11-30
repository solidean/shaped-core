#include <babel-data/data/base64.hh>
#include <babel-serializer/geometry/gltf.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/string.hh>
#include <nexus/test.hh>
#include <shaped-animation/gltf_import.hh>
#include <typed-geometry/linalg/linalg.hh>

using namespace cc::primitive_defines;

namespace
{
void push_f32(cc::vector<byte>& out, float v)
{
    auto const at = out.size();
    out.resize_to_uninitialized(at + 4);
    cc::memcpy(out.data() + at, &v, 4);
}

/// A rig of two joints, a hips at the origin and a head 1 m up, with:
/// a skinned triangle, its top vertex the head's and the others the hips';
/// a rigid triangle (a hat) on a node 0.5 m above the head;
/// a spare prop under the head, to be skipped;
/// and an animation turning the head a quarter about +z over one second.
[[nodiscard]] babel::gltf::data rig()
{
    auto bin = cc::vector<byte>();
    // 0: skinned positions, 3 vec3 = 36 bytes
    for (auto const v : {-0.5f, 0.f, 0.f, 0.5f, 0.f, 0.f, 0.f, 1.f, 0.f})
        push_f32(bin, v);
    // 36: joints, 3 u8 vec4 = 12 bytes
    for (auto const j : {0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0})
        bin.push_back(byte(u8(j)));
    // 48: weights, 3 vec4 = 48 bytes
    for (auto const w : {1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f})
        push_f32(bin, w);
    // 96: hat positions, 3 vec3 = 36 bytes
    for (auto const v : {-0.1f, 0.f, 0.f, 0.1f, 0.f, 0.f, 0.f, 0.2f, 0.f})
        push_f32(bin, v);
    // 132: inverse bind matrices, 2 mat4 = 128 bytes
    for (auto m = 0; m < 2; ++m)
        for (auto c = 0; c < 4; ++c)
            for (auto r = 0; r < 4; ++r)
                push_f32(bin, c == r ? 1.f : (c == 3 && r == 1 ? -float(m) : 0.f));
    // 260: times, 2 floats = 8 bytes
    for (auto const t : {0.f, 1.f})
        push_f32(bin, t);
    // 268: rotations, 2 vec4 = 32 bytes
    for (auto const v : {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.70710678f, 0.70710678f})
        push_f32(bin, v);

    auto json = cc::string(R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0, 2]}],
        "buffers": [{"byteLength": 300, "uri": "data:application/octet-stream;base64,)");
    json += babel::base64::encode(bin);
    json += R"("}],
        "bufferViews": [{"buffer": 0, "byteLength": 36}, {"buffer": 0, "byteOffset": 36, "byteLength": 12},
                        {"buffer": 0, "byteOffset": 48, "byteLength": 48}, {"buffer": 0, "byteOffset": 96, "byteLength": 36},
                        {"buffer": 0, "byteOffset": 132, "byteLength": 128}, {"buffer": 0, "byteOffset": 260, "byteLength": 8},
                        {"buffer": 0, "byteOffset": 268, "byteLength": 32}],
        "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"},
                      {"bufferView": 1, "componentType": 5121, "count": 3, "type": "VEC4"},
                      {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC4"},
                      {"bufferView": 3, "componentType": 5126, "count": 3, "type": "VEC3"},
                      {"bufferView": 4, "componentType": 5126, "count": 2, "type": "MAT4"},
                      {"bufferView": 5, "componentType": 5126, "count": 2, "type": "SCALAR"},
                      {"bufferView": 6, "componentType": 5126, "count": 2, "type": "VEC4"}],
        "meshes": [{"name": "body", "primitives": [{"attributes": {"POSITION": 0, "JOINTS_0": 1, "WEIGHTS_0": 2}}]},
                   {"name": "hat", "primitives": [{"attributes": {"POSITION": 3}}]}],
        "nodes": [{"name": "hips", "children": [1]},
                  {"name": "head", "translation": [0, 1, 0], "children": [3, 4]},
                  {"name": "body", "mesh": 0, "skin": 0},
                  {"name": "hat", "mesh": 1, "translation": [0, 0.5, 0]},
                  {"name": "sword", "mesh": 1}],
        "skins": [{"joints": [0, 1], "inverseBindMatrices": 4}],
        "animations": [{"name": "nod", "samplers": [{"input": 5, "output": 6}],
                        "channels": [{"sampler": 0, "target": {"node": 1, "path": "rotation"}}]}]})";
    return babel::gltf::read(cc::string_view(json)).value();
}

[[nodiscard]] bool near(tg::pos3f a, tg::pos3f b)
{
    return (a - b).length() < 1e-4f;
}
} // namespace

TEST("sanim gltf - a skinned file loads as a skeleton, its clips and one mesh, skinned and rigid parts together")
{
    auto const doc = rig();
    auto const skip = cc::fixed_array<cc::string_view, 1>{"sword"};
    auto const m = sanim::load_gltf(doc, {.skip_nodes = skip}).value();

    REQUIRE(m.skeleton.size() == 2);
    CHECK(m.skeleton.joints[0].name == "hips");
    CHECK(m.skeleton.joints[1].parent == 0);
    CHECK(m.skeleton.find("head") == 1);

    REQUIRE(m.clips.size() == 1);
    CHECK(m.clips[0].name == "nod");
    CHECK(m.clips[0].duration == 1.f);

    // the body's three vertices and the hat's three; the sword is skipped
    REQUIRE(m.mesh.vertices.size() == 6);
    CHECK(m.mesh.indices.size() == 6);

    // At rest everything stays where the file puts it, the hat 1.5 m up on the head.
    auto const rest = sanim::skin(
        m.mesh, sanim::skinning_matrices(m.skeleton, sanim::model_matrices(m.skeleton, sanim::rest_pose(m.skeleton))));
    CHECK(near(rest[2].position, tg::pos3f(0, 1, 0)));
    CHECK(near(rest[5].position, tg::pos3f(0, 1.7f, 0)));

    // Nodded a quarter about +z, the head's vertex stays on its pivot and the hat swings over to -x.
    auto const nod = sanim::sample(m.skeleton, m.clips[0], 1.f, false);
    auto const posed = sanim::skin(m.mesh, sanim::skinning_matrices(m.skeleton, sanim::model_matrices(m.skeleton, nod)));
    CHECK(near(posed[0].position, tg::pos3f(-0.5f, 0, 0)));
    CHECK(near(posed[2].position, tg::pos3f(0, 1, 0)));
    CHECK(near(posed[5].position, tg::pos3f(-0.7f, 1, 0)));
}

TEST("sanim gltf - a file with no skin is refused")
{
    auto const doc = babel::gltf::read(cc::string_view(R"({"asset": {"version": "2.0"}, "nodes": [{}]})")).value();
    CHECK(sanim::load_gltf(doc).has_error());
}
