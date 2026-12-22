#include <nexus/test.hh>
#include <shaped-animation/animation.hh>
#include <shaped-animation/skinning.hh>
#include <typed-geometry/linalg/linalg.hh>

using namespace cc::primitive_defines;

namespace
{
/// A two-bone arm along +y: a shoulder at the origin and an elbow 1 m up, bound at rest.
[[nodiscard]] sanim::skeleton arm()
{
    auto s = sanim::skeleton();
    s.joints.push_back({.name = "shoulder"});
    s.joints.push_back({.name = "elbow", .parent = 0, .rest = {.translation = tg::vec3f(0, 1, 0)}});
    // bound at rest: each inverse bind matrix undoes where the joint sits
    s.joints[1].inverse_bind = sanim::joint_transform{.translation = tg::vec3f(0, -1, 0)}.to_mat();
    return s;
}

/// A quarter turn about +z, which takes +y to -x.
[[nodiscard]] tg::quat_f quarter_z()
{
    return tg::quat_f(0, 0, 0.70710678f, 0.70710678f);
}

/// The elbow turning a quarter about +z over one second.
[[nodiscard]] sanim::clip bend()
{
    auto const q = quarter_z();
    return {.name = "bend",
            .duration = 1.f,
            .tracks = {{.joint = 1,
                        .path = sanim::channel_path::rotation,
                        .times = {0.f, 1.f},
                        .values = {tg::vec4f(0, 0, 0, 1), tg::vec4f(q[0], q[1], q[2], q[3])}}}};
}

[[nodiscard]] bool near(tg::pos3f a, tg::pos3f b)
{
    return (a - b).length() < 1e-4f;
}
} // namespace

TEST("sanim - at rest the skinning matrices are the identity, so the mesh stays where it was bound")
{
    auto const s = arm();
    auto const model = sanim::model_matrices(s, sanim::rest_pose(s));
    auto const skinning = sanim::skinning_matrices(s, model);
    for (auto const& m : skinning)
        for (auto c = 0; c < 4; ++c)
            for (auto r = 0; r < 4; ++r)
                CHECK(tg::abs((m[c, r]) - (c == r ? 1.f : 0.f)) < 1e-5f);
}

TEST("sanim - a clip samples between its keyframes, and loops or holds past its end")
{
    auto const s = arm();
    auto const c = bend();
    auto const half = sanim::sample(s, c, 0.5f);
    // halfway along the shorter arc: an eighth turn
    CHECK(tg::abs(half.locals[1].rotation.angle().degree() - 45.f) < 0.1f);
    // an untracked joint stays at rest
    CHECK(half.locals[0].rotation == tg::quat_f::identity);
    CHECK(half.locals[1].translation == tg::vec3f(0, 1, 0));

    auto const looped = sanim::sample(s, c, 1.5f, true);
    auto const held = sanim::sample(s, c, 1.5f, false);
    CHECK(tg::abs(looped.locals[1].rotation.angle().degree() - 45.f) < 0.1f);
    CHECK(tg::abs(held.locals[1].rotation.angle().degree() - 90.f) < 0.1f);
}

TEST("sanim - a vertex follows its joints, weighted, and a blend lies between two poses")
{
    auto const s = arm();
    auto mesh = sanim::skinned_mesh();
    // a hand 1 m past the elbow, wholly the elbow's, and a point at the elbow shared half and half
    mesh.vertices.push_back({.position = tg::pos3f(0, 2, 0), .normal = tg::vec3f(1, 0, 0), .joints = {1, 0, 0, 0}});
    mesh.vertices.push_back(
        {.position = tg::pos3f(0, 1, 0), .joints = {0, 1, 0, 0}, .weights = tg::vec4f(0.5f, 0.5f, 0, 0)});

    auto const bent = sanim::sample(s, bend(), 1.f, false);
    auto const posed = sanim::skin(mesh, sanim::skinning_matrices(s, sanim::model_matrices(s, bent)));
    REQUIRE(posed.size() == 2);
    // the elbow turned a quarter: the hand swings from straight up to pointing along -x
    CHECK(near(posed[0].position, tg::pos3f(-1, 1, 0)));
    CHECK((posed[0].normal - tg::vec3f(0, 1, 0)).length() < 1e-4f);
    // the elbow itself does not move, whatever its weights
    CHECK(near(posed[1].position, tg::pos3f(0, 1, 0)));

    // halfway between rest and bent: the hand on the eighth turn
    auto const halfway = sanim::blend(sanim::rest_pose(s), bent, 0.5f);
    auto const between = sanim::skin(mesh, sanim::skinning_matrices(s, sanim::model_matrices(s, halfway)));
    auto const r = 0.70710678f;
    CHECK(near(between[0].position, tg::pos3f(-r, 1 + r, 0)));
}

TEST("sanim - a blend by joint moves each joint by its own weight, and a subtree's weights mask the joints below a "
     "root")
{
    // a hip with two limbs: a leg, and an arm with a hand below it
    auto s = sanim::skeleton();
    s.joints.push_back({.name = "hip"});
    s.joints.push_back({.name = "leg", .parent = 0});
    s.joints.push_back({.name = "arm", .parent = 0});
    s.joints.push_back({.name = "hand", .parent = 2});

    auto const arm_and_hand = sanim::subtree_weights(s, s.find("arm"));
    REQUIRE(arm_and_hand.size() == 4);
    CHECK(arm_and_hand[0] == 0.f);
    CHECK(arm_and_hand[1] == 0.f);
    CHECK(arm_and_hand[2] == 1.f);
    CHECK(arm_and_hand[3] == 1.f);
    CHECK(sanim::subtree_weights(s, s.find("hip"), 0.5f)[1] == 0.5f);

    // every joint turned a quarter in the layer; only the arm and its hand take it, the hip and the leg stay
    auto const rest = sanim::rest_pose(s);
    auto turned = rest;
    for (auto& l : turned.locals)
        l.rotation = quarter_z();
    auto const layered = sanim::blend(rest, turned, arm_and_hand);
    CHECK(layered.locals[0].rotation == tg::quat_f::identity);
    CHECK(layered.locals[1].rotation == tg::quat_f::identity);
    CHECK(tg::abs(layered.locals[2].rotation.angle().degree() - 90.f) < 0.1f);
    CHECK(tg::abs(layered.locals[3].rotation.angle().degree() - 90.f) < 0.1f);

    // weights between are a blend's own: a weight of a half is an eighth turn, as the whole-pose blend gives
    float const halves[] = {0.5f, 0.5f, 0.5f, 0.5f};
    auto const half = sanim::blend(rest, turned, halves);
    auto const whole = sanim::blend(rest, turned, 0.5f);
    for (auto j = 0; j < 4; ++j)
        CHECK(tg::abs(half.locals[j].rotation.angle().degree() - whole.locals[j].rotation.angle().degree()) < 1e-3f);
}

TEST("sanim - a blend takes the shorter arc even when the two rotations sit on opposite sides of the sphere")
{
    auto a = sanim::pose();
    a.locals.push_back({.rotation = tg::quat_f::identity});
    auto b = sanim::pose();
    // the identity again, spelled as its negation
    b.locals.push_back({.rotation = tg::quat_f(0, 0, 0, -1)});
    auto const mid = sanim::blend(a, b, 0.5f);
    CHECK(tg::abs(tg::abs(mid.locals[0].rotation[3]) - 1.f) < 1e-5f);
}
