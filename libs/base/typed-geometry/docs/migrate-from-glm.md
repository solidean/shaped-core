# Migrating from GLM

What you would write with `glm::`, and what typed-geometry has instead — one mapping per line, the familiar spelling on the left.
It exists for the search you were about to run: grep for the `glm::` name you know, and the line it lands on names ours.
An API that looks missing is usually here under another name, or deliberately absent with its replacement named.
Four surprises come first, because a line-by-line port walks into each of them:

- **A point and a vector are different types**: `tg::pos3f` is a point, `tg::vec3f` a displacement and `tg::comp3f` a bag of components, so `pos - pos` is a `vec`.
- **`tg::perspective` is left-handed and reverse-Z**, unlike GLM's right-handed `[-1, 1]` default; every other convention has an explicit name ([camera](modules/camera.md)).
- **Geometric queries are members**: `a.intersects(b)`, `p.distance_to(seg)`, `p.project_to(plane)`.
- **An object type is maximal**: `tg::aabb3f` is the solid box and `tg::sphere3f` the solid ball; their surfaces are `aabb3f_surface` and `sphere3f_surface`.

The [cheat sheet](../cheat-sheet.md) is the full API; this file only maps.
Back to [docs](_index.md).

## Types

`#include <typed-geometry/linalg/linalg.hh>`.
Pick the type by meaning: a point is a `pos`, a displacement or direction a `vec`, a color or a per-axis factor a `comp`.

```cpp
glm::vec3 (a point)                      -> tg::pos3f                               // pos - pos -> vec, pos + vec -> pos
glm::vec3 (a direction or offset)        -> tg::vec3f
glm::vec3 (a normal)                     -> tg::vec3f, or tg::bivec3f when it must survive a non-uniform scaling
glm::vec3 (a color, per-axis factors)    -> tg::comp3f                              // the only type with Hadamard * and scalar broadcast
glm::vec2  glm::vec4                     -> tg::vec2f  tg::vec4f                    // and tg::pos2f, tg::comp4f, ...
glm::dvec3  glm::dmat4  glm::dquat       -> tg::vec3d  tg::mat4d  tg::quat_d
glm::ivec2  glm::ivec3                   -> tg::vec2i  tg::pos2i  tg::vec3i         // a pixel or grid cell is a pos
glm::uvec3  glm::i64vec3                 -> tg::vec<3, u32>  tg::vec<3, i64>        // no alias for other scalars
glm::u8vec4 (a color)                    -> tg::comp<4, u8>
glm::bvec3                               -> absent; comparisons answer for the whole vector
glm::f16vec3, packHalf / unpackHalf      -> tg::vec<3, tg::f16>                     // tg::f16 is IEEE binary16
glm::mat3  glm::mat4                     -> tg::mat3f  tg::mat4f                    // column-major, like GLM
glm::mat3x4 (3 columns, 4 rows)          -> tg::mat<3, 4, f32>                      // same column-then-row order
glm::quat                                -> tg::quat_f
glm::dualquat                            -> tg::dual_quat_f
a float in radians                       -> tg::angle_f                             // radians and degrees cannot mix
```

## Constructing and accessing

Every constructor is `explicit`, and there are no `.x` / `.y` / `.z` members.

```cpp
glm::vec3 v(1, 2, 3);  glm::vec3 v{1, 2, 3}; -> auto v = tg::vec3f(1, 2, 3);       // = {1, 2, 3} does not compile
glm::vec3(0)  glm::vec3()                -> tg::vec3f::zero  tg::vec3f()            // default is zero
glm::vec3(s)                             -> tg::vec3f(s)                            // splat, explicit
glm::vec4(v3, 1.0f)                      -> tg::vec4f(v[0], v[1], v[2], 1)
glm::vec3(v4)                            -> tg::vec3f(v[0], v[1], v[2])             // no truncating constructor
glm::vec3(ivec)                          -> element by element                      // no element-type conversion yet
glm::make_vec3(ptr)                      -> tg::vec3f(ptr[0], ptr[1], ptr[2])
glm::vec3 axis = {0, 1, 0}               -> tg::vec3f::make_unit(1)
v.x  v.y  v.z  v.w                       -> v[0]  v[1]  v[2]  v[3]                  // asserts the index is in range
v.xy()  v.zyx  (swizzles)                -> tg::vec2f(v[0], v[1])                   // no swizzles
v.length() (the component count)         -> the dimension D                         // tg's v.length() is the Euclidean length
glm::value_ptr(v)                        -> v.data                                  // T[D], public
glm::value_ptr(m)                        -> &m.cols[0].data[0]                      // column-major, like GLM
point as a vector  /  vector as a point  -> p - tg::pos3f::zero  /  tg::pos3f::zero + v
glm::to_string(v)                        -> print the components                    // no formatter yet
```

## Vector operations

`#include <typed-geometry/linalg/vec_ops.hh>`.

```cpp
glm::dot(a, b)                           -> tg::dot(a, b)                           // vec only; a pos has no dot
glm::cross(a, b)                         -> tg::dual(tg::cross(a, b))               // tg::cross returns a bivec3
glm::normalize(v)                        -> v.normalized();  tg::normalize(v)       // zero in, zero out: no NaN, no assert
glm::length(v)                           -> v.length()
glm::length2(v)                          -> v.length_sqr()                          // the one for integer vectors
glm::distance(a, b)                      -> a.distance_to(b)                        // a and b are pos
glm::distance2(a, b)                     -> a.distance_sqr_to(b)
a * b  a / b  (component-wise)           -> on tg::comp3f only                     // vec and pos have no Hadamard product
v + 1.0f  (scalar broadcast)             -> on tg::comp3f only
glm::min(a, b)  glm::max(a, b)           -> tg::min(a, b)  tg::max(a, b)            // comp, component-wise
glm::clamp(v, lo, hi)                    -> tg::min(tg::max(c, lo), hi)             // comp; a scalar is cc::clamp(x, lo, hi)
glm::mix(a, b, t)  (points)              -> a + (b - a) * t                         // pos + vec
glm::mix(a, b, 0.5f)  (midpoint)         -> (a + b) / 2                             // pos + pos and pos / T are defined
glm::epsilonEqual(a, b, eps)             -> (a - b).length() <= eps                 // for points: a.distance_to(b) <= eps
glm::all(glm::equal(a, b))               -> a == b
glm::angle(a, b)  (between vectors)      -> tg::acos(tg::dot(a.normalized(), b.normalized()))  // -> tg::angle
glm::orthonormalize  glm::perp           -> tg::orthonormal_basis(n);  tg::any_orthogonal(v)
glm::reflect  glm::refract  glm::faceforward -> absent; v - n * (2 * tg::dot(v, n)) for a reflection
```

## Scalars and angles

`#include <typed-geometry/scalar/scalar.hh>`, and `<typed-geometry/scalar/angle.hh>` for `tg::angle`.

```cpp
glm::radians(90.0f)                      -> 90_deg_f;  tg::angle_f::make_from_degree(90)   // using namespace tg::literals
glm::degrees(r)                          -> tg::angle_f::make_from_radians(r).degree()
a float already in radians               -> tg::angle_f::make_from_radians(x);  a.radians()
glm::sin(x)  glm::cos(x)  glm::tan(x)    -> tg::sin(a)  tg::cos(a)  tg::tan(a);  a.sin_cos()   // take a tg::angle
glm::asin  glm::acos  glm::atan(x)       -> tg::asin(x)  tg::acos(x)  tg::atan(x)   // return a tg::angle
glm::atan(y, x)                          -> tg::atan2(y, x)
glm::pi<float>()                         -> tg::pi<f32>
glm::sqrt  glm::abs  glm::pow            -> tg::sqrt(x)  tg::abs(x)  tg::pow(b, e)  // scalars, not vectors
glm::floor  glm::ceil  glm::round        -> tg::floor(x)  tg::ceil(x)  tg::round(x)  // return T, not an int
glm::exp  glm::log                       -> tg::exp(x)  tg::log(x)
glm::isnan  glm::isinf                   -> tg::is_nan(x)  tg::is_inf(x)
glm::inversesqrt(x)                      -> 1 / tg::sqrt(x)
glm::clamp(x, lo, hi)  (scalar)          -> cc::clamp(x, lo, hi)
```

## Matrices

`#include <typed-geometry/linalg/mat.hh>`.
A `mat` is linear-algebra data; for a model or view matrix reach for a transform (next section).

```cpp
glm::mat4(1.0f)  glm::identity<glm::mat4>() -> tg::mat4f::identity                 // tg's default mat is ZERO
glm::mat4(0.0f)                          -> tg::mat4f::zero;  tg::mat4f()
glm::mat3(c0, c1, c2)                    -> tg::mat3f::make_from_cols(c0, c1, c2)
m[c]                                     -> m.col(c)
m[c][r]                                  -> m[c, r]                                 // parenthesize inside a macro
glm::row(m, r)                           -> m.transposed().col(r)
m * v  m * n                             -> m * v  m * n
glm::transpose(m)                        -> m.transposed()
glm::inverse(m)                          -> m.inverse()                             // zero matrix when singular
glm::determinant(m)                      -> m.determinant()
glm::inverseTranspose(m)  (normal matrix) -> m.cofactor()                           // det-scaled; or transform a bivec3
glm::mat3(glm::rotate(a, axis))          -> tg::mat3f::make_rotation_axis_angle(axis, a)
glm::rotateX / Y / Z  (as a mat3)        -> tg::mat3f::make_rotation_x(a)  tg::mat3f::make_rotation_y(a)  tg::mat3f::make_rotation_z(a)
glm::mat3(m4)                            -> t.linear_mat()                          // on a transform
glm::outerProduct  glm::matrixCompMult   -> absent; build it column by column
```

## Transforms

`#include <typed-geometry/transform/transform.hh>`.
A transform is a typed object whose class says what it can do: rigid, similarity, affine, projective.
It is applied with `t(x)` and composed with `a.composed(b)`; there is no `operator*` on transforms.

```cpp
glm::translate(glm::mat4(1), v)          -> tg::rigid_transform3f::make_translation(v)
glm::rotate(glm::mat4(1), a, axis)       -> tg::rigid_transform3f::make_rotation(tg::quat_f::make_rotation_axis_angle(axis, a))
glm::scale(glm::mat4(1), s)              -> tg::scaling_transform3f::make_scaling(s)   // positive; a mirror is signed_scaling_transform3f
uniform glm::scale                       -> tg::similarity_transform3f::make_uniform_scaling(s)
glm::translate(m, v)  (post-multiply)    -> m.composed(tg::rigid_transform3f::make_translation(v))   // applies the right one first
T * R * S                                -> tg::affine_transform3f::make_trs(t, q, s)
a * b  (two model matrices)              -> a.composed(b);  tg::compose(a, b, c)    // the last applies first
glm::inverse(model)                      -> t.inverse()                             // same class; a rigid one inverts cheaply
m * glm::vec4(p, 1)                      -> t(p);  p.transformed(t)                 // includes the projective divide
m * glm::vec4(v, 0)                      -> t(v);  v.transformed(t)                 // the linear part only
normal matrix * n                        -> t(b)                                    // b a tg::bivec3f: transforms by the cofactor
the glm::mat4 of a transform             -> t.to_mat()
a glm::mat4 as a transform               -> tg::affine_transform3f::make_from_mat(m);  tg::projective_transform3f::make_from_mat(m)
glm::decompose(m, ...)                   -> t.translation()  t.rotation()  t.scale()   // on a transform; no mat4 decomposition yet
```

## Quaternions

`#include <typed-geometry/linalg/quat.hh>`.
**The constructor order differs**: GLM's `quat(w, x, y, z)` is tg's `quat_f(x, y, z, w)`, and both store `{x, y, z, w}`.

```cpp
glm::quat(w, x, y, z)                    -> tg::quat_f(x, y, z, w)                  // w LAST
glm::quat(1, 0, 0, 0)  glm::identity<glm::quat>() -> tg::quat_f::identity           // tg's default quat is ZERO
q.w  q.x                                 -> q[3]  q[0]
glm::angleAxis(a, axis)                  -> tg::quat_f::make_rotation_axis_angle(axis, a)   // axis first, a tg::angle
glm::quat(glm::vec3 euler)               -> tg::quat_f::make_rotation_y(yaw) * tg::quat_f::make_rotation_x(pitch) * tg::quat_f::make_rotation_z(roll)   // pick the order
glm::quatLookAt  glm::quat_cast(rotation mat) -> tg::quat_f::make_from_basis(x_axis, y_axis, z_axis)
q * v  glm::rotate(q, v)                 -> q * v
q1 * q2                                  -> q1 * q2                                 // applies q2 first, like GLM
glm::normalize(q)  glm::length(q)        -> q.normalized()  q.length()
glm::conjugate(q)  glm::inverse(q)       -> q.conjugate()                           // the inverse for a unit q
glm::dot(q1, q2)                         -> tg::dot(q1, q2)
glm::angle(q)  glm::axis(q)              -> q.angle()  q.axis()
glm::mat3_cast(q)                        -> q.to_rotation_matrix()                  // q must be unit
glm::mat4_cast(q)  glm::toMat4(q)        -> tg::rigid_transform3f::make_rotation(q).to_mat()
glm::lerp(q1, q2, t)  (nlerp)            -> (q1 * (1 - t) + q2 * t).normalized()    // flip q2 first when tg::dot(q1, q2) < 0
glm::slerp(q1, q2, t)                    -> absent; nlerp above, or tg::sclerp for dual quaternions
glm::eulerAngles(q)  glm::yaw / pitch / roll -> absent
```

## Camera

`#include <typed-geometry/camera/camera.hh>`.
GLM defaults to right-handed with depth in `[-1, 1]`; tg's unsuffixed names are left-handed reverse-Z.
The named conventions (`perspective_rh_minus_one_to_one` and its siblings) are generated by a macro in `tg`, so they appear unqualified below.

```cpp
glm::perspective(fovy, aspect, n, f)     -> perspective_rh_minus_one_to_one(fovy, aspect, n, f)   // GLM's own default, in tg
glm::perspectiveRH_ZO                    -> perspective_rh_zero_to_one(fovy, aspect, n, f)
glm::perspectiveLH_ZO                    -> perspective_lh_zero_to_one(fovy, aspect, n, f)       // classic D3D / Vulkan
glm::perspectiveLH_NO                    -> perspective_lh_minus_one_to_one(fovy, aspect, n, f)
reverse-Z by hand                        -> tg::perspective(fovy, aspect, n, f)       // the default: LH, near -> 1, far -> 0
glm::infinitePerspective(fovy, aspect, n) -> tg::perspective(fovy, aspect, n)          // no far argument = far at infinity
glm::perspectiveFov(fov, w, h, n, f)     -> any of the above with aspect = w / h
glm::frustum(l, r, b, t, n, f)           -> perspective_off_center_rh_minus_one_to_one(l, r, b, t, n, f)
glm::ortho(l, r, b, t, n, f)             -> orthographic_off_center_rh_minus_one_to_one(l, r, b, t, n, f)
a centered orthographic                  -> tg::orthographic(w, h, n, f);  tg::orthographic(view_space_aabb)
glm::lookAt(eye, center, up)             -> tg::look_at_rh(eye, center, up)          // -> rigid_transform3, eye/center are pos
glm::lookAtLH(eye, center, up)           -> tg::look_at(eye, center, up)
proj * view                              -> tg::view_projection_f::make(view, proj, tg::clip_depth::minus_one_to_one)  // depth must match proj
glm::project(p, model, proj, viewport)   -> vp.project(p), then tg::pixel_from_ndc(ndc, size)   // pixels: top-left origin, +y down
glm::unProject(win, model, proj, viewport) -> vp.unproject(tg::ndc_from_pixel(pixel, size))  // an xy gives the pick ray
glm::mat4 of the view-projection         -> vp.world_to_clip()
```

## Geometry (GLM's gtx extensions)

`#include <typed-geometry/geometry/geometry.hh>` and `<typed-geometry/geometry/query/query.hh>`.

```cpp
glm::intersectRayTriangle(o, d, a, b, c, ...) -> ray.closest_intersection_parameter_with(tri)   // cc::optional<T>
glm::intersectRaySphere(o, d, c, r2, t)  -> ray.closest_intersection_parameter_with(tg::sphere3f(c, r))
glm::intersectRayPlane(o, d, p, n, t)    -> ray.closest_intersection_parameter_with(plane)
glm::intersectLineSphere(...)            -> line.intersection_parameter_with(sphere)   // a hit_interval through the solid
glm::closestPointOnLine(p, a, b)         -> p.project_to(tg::segment3f(a, b))
glm::triangleNormal(a, b, c)             -> tri.normal()                            // unit, counterclockwise
glm::ballRand(r)                         -> tg::sphere3f(center, r).sample_uniform(rng)   // rng is a cc::random
glm::sphericalRand(r)                    -> tg::sphere3f_surface(center, r).sample_uniform(rng)
an AABB struct of two glm::vec3          -> tg::aabb3f                              // default is EMPTY, not a point at 0
box overlap, point in box                -> a.intersects(b);  a.contains(p)
```

## Deliberately absent

- **Swizzles and `.x` / `.y` / `.z`**: components are `v[i]` or `v.data`, and a sub-vector is built by naming its components.
- **One `vec3` for everything**: a point is a `pos`, a displacement a `vec`, plain components a `comp`, and the algebra each allows is what keeps them apart.
- **Hadamard products and scalar broadcast on `vec`**: they live on `comp`, the type without geometric meaning.
- **`operator*` on transforms**: composition is `a.composed(b)` or `tg::compose`, and a transform is applied with `t(x)`.
- **Angles as bare floats**: `tg::angle` carries the unit, so a degree can never reach a function that wanted radians.
- **A configurable global clip convention** (`GLM_FORCE_DEPTH_ZERO_TO_ONE`, `GLM_FORCE_LEFT_HANDED`): every convention is a function name at the call site.
- **Quaternion slerp and Euler angles**: nlerp and the axis-angle factories cover rotation today, and Euler angles are left to the caller.
- **Component-wise math on vectors** (`abs`, `floor`, `fract`, `mod`, `step`, `smoothstep`, `sign`): apply the scalar function per component.
