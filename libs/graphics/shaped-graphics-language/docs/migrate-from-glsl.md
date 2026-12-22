# Migrating from GLSL

What you would write in GLSL, Vulkan's or desktop OpenGL's, and what SGL has instead — one mapping per line, the familiar spelling on the left.
It exists for the search you were about to run: grep for the GLSL name you know, and the line it lands on names ours.
A construct that looks missing is usually here under another name, or deliberately absent with its replacement named.
Anything the compiler does not carry yet is the diagnostic `unsupported-yet`, never a guess, and a line that says so means it.
The [specification](spec/_index.md) is the language, and [migrate-from-hlsl.md](migrate-from-hlsl.md) the same map from HLSL; this file only maps.
`uv run dev.py run sgl -- emit <file> --entry <name> --target hlsl-vulkan` shows what any SGL entry point becomes for vulkan.
Back to the [readme](../readme.md).

## Types

Blocks are indentation rather than braces, and a declaration is `name: type`.
Nothing converts implicitly but a literal.
**GLSL's `vec3` is SGL's `float3`**: SGL's own `vec3` is a direction, which a translation leaves alone, and `pos3` a position.

```glsl
float int uint bool double          -> same
vec2  vec3  vec4                    -> float2  float3  float4         // vec3 in SGL is a direction, not a float3
ivec3  uvec2  bvec4  dvec3          -> int3  uint2  bool4  double3
vec3 position / direction           -> pos3  vec3                    // a mat4 or affine3 translates a pos3 and never a vec3
vec4 gl_Position-style clip position -> hpos4
float16_t  f16vec4                  -> half  half4                    // require shader_f16
int16_t  uint16_t                   -> short  ushort                  // require shader_int16
int64_t  uint64_t                   -> long  ulong                    // require shader_int64; double needs shader_f64
mat4  mat3  mat2                    -> same                           // column-major, vector on the right: M * v
mat4x3 (an affine transform)        -> affine3                        // affine3.from_rows(r0, r1, r2)
mat2x3  mat3x4  other shapes, dmat4 -> none yet: unsupported-yet
layout(row_major)                   -> none: every matrix is column-major in memory too
float a[4];  float a[3][5];         -> a: float[4]  a: float[3, 5]    // a[i, j] or a[i][j]
a.length()                          -> a.length
struct S { float a; };              -> struct s:  with  a: float  indented below
const float k = 2.0;                -> const k = 2.0                  // a computed const may call your functions
const float t[3] = float[](1, 2, 3); -> const t = [1.0, 2.0, 3.0]
global non-const variable           -> none: pass a mut parameter, or write through a binding
precision mediump float;  lowp      -> none: half is 16 bits where you want 16 bits
```

## Variables, vectors and matrices

```glsl
float x = 1.0;                      -> let x = 1.0                    // immutable; let mut x = 1.0 to assign later
float x;                            -> let mut x: float               // assigned on every path before a read
float(i)  int(f)  uint(i)           -> same, or  i as float           // int(f) truncates; a negative int as uint keeps its bits
vec3(1.0)                           -> float3(1.0)
vec3 v = someVec4;  vec3(v4)        -> v4.xyz                         // no implicit truncation
vec4(v.xyz, 1.0)                    -> float4(..v.xyz, 1.0)           // `..` splats; float4(..(a + b), 1.0) for an operation
v.xyzw  v.rgba  v.xy = p            -> same                           // one alphabet per swizzle
v.stpq                              -> none: xyzw or rgba
mat4(c0, c1, c2, c3)                -> same                           // columns, as in GLSL
m[i]  m[i][j]                       -> m.column(i)  m.column(i)[j]    // no matrix subscript; m.row(i) for a row
m * v  A * B                        -> same
v * m                               -> transpose(m) * v
m * vec4(p, 1.0)                    -> m * p  with  p: pos3           // gives hpos4
mat3(m4)                            -> mat3(m.column(0).xyz, m.column(1).xyz, m.column(2).xyz)
transpose  determinant              -> same                           // determinant takes a mat4 alone
inverse                             -> none yet: write it, or upload the inverse
matrixCompMult  outerProduct        -> none yet: build it from columns
S(1.0, 2.0)                         -> S(1.0, 2.0)  or  let s: S = (1.0, 2.0)
S s; s.a = 1.0; s.b = 2.0;          -> let s: S = {a = 1.0, b = 2.0}  // a field may carry a default
```

## Operators and math built-ins

**Bit operators bind tighter than comparisons**, unlike GLSL: `a & mask == 0` is `(a & mask) == 0`.
Mixing two operators of one level needs parentheses: `(a & b) | c`, `a and (b or c)`.

```glsl
c ? a : b                           -> if c => a else b               // evaluates only the side it takes
&&  ||  !                           -> and  or  not                   // `!` is reserved
^^                                  -> a != b
x++  ++x  x--                       -> x += 1  x -= 1
a == b  (vectors)                   -> same                           // one bool: every component equal
equal  notEqual                     -> equal(a, b)  not_equal(a, b)   // the bool vector
lessThan  lessThanEqual  greaterThan greaterThanEqual -> a < b  a <= b  a > b  a >= b   // componentwise on vectors
any  all                            -> same                           // bool vectors alone
not(bvec)                           -> equal(b, bool2(false))         // `not` takes a bool alone
mod(a, b)                           -> mod(a, b)                      // floors, a - b * floor(a / b), as GLSL's does; floats alone
a % b  (int, uint)                  -> a % b                          // truncates: -7 % 3 is -1, the sign of a, where GLSL leaves a negative undefined
a % b  (float, not in GLSL)         -> a % b                          // truncates, a - b * trunc(a / b), as HLSL's fmod; mod floors
mix(x, y, a)                        -> same
mix(x, y, bvec)                     -> select(b, y, x)                // the condition first, its true value next
fract  inversesqrt                  -> fract  inverse_sqrt
atan(y, x)  atan(x)                 -> atan2(y, x)  atan(x)
round  roundEven                    -> round                          // ties to even on every target
fma                                 -> same                           // rounded once on every target
radians  degrees                    -> same                           // and const pi
sqrt pow exp exp2 log log2          -> same                           // log10 too
sin cos tan asin acos sinh cosh tanh -> same
asinh  acosh  atanh                 -> none yet: write them from log and sqrt
modf  frexp  ldexp                  -> none yet: trunc(x) and x - trunc(x);  x * exp2(e)
isnan  isinf                        -> is_nan  is_inf                 // .fast, the default, assumes none arises: state @float(.specials)
clamp min max abs sign step smoothstep floor ceil trunc -> same   // sign gives the argument's type
length distance dot cross normalize -> same
reflect  refract                    -> same, on vec3                  // reflect(i as vec3, n as vec3)
faceforward                         -> none yet: select(dot(n, i) < 0.0, n, -n)
floatBitsToUint  uintBitsToFloat    -> f.bits  float.from_bits(u)
floatBitsToInt  intBitsToFloat      -> int.from_bits(f.bits)  float.from_bits(i as uint)
packHalf2x16  unpackHalf2x16        -> pack_half2x16(v)  unpack_half2x16(u)
packUnorm4x8  packSnorm4x8          -> pack_unorm4x8(v)  pack_snorm4x8(v)   // unpack_unorm4x8 and unpack_snorm4x8 back
packUnorm2x16  packSnorm2x16        -> none yet: scale, round and shift by hand
bitCount  bitfieldReverse           -> count_bits  reverse_bits
findLSB  findMSB                    -> first_bit_low  first_bit_high
bitfieldExtract  bitfieldInsert     -> none yet: shifts and masks
uaddCarry  usubBorrow  umulExtended -> none yet: ulong arithmetic under require shader_int64
dFdx  dFdy  fwidth                  -> ddx  ddy  fwidth               // coarse on every target
dFdxFine  dFdxCoarse                -> ddx_fine  ddx_coarse           // ddy_fine and ddy_coarse likewise
precise                             -> @float(.precise) on the function
invariant                           -> none
```

## Control flow

```glsl
if (c) { } else { }                 -> if c:  and  else:              // one line: if c => return x
for (int i = 0; i < n; ++i)         -> for i in 0 ..< n:              // 0 ..= n includes n
for (i = 0; i < n; i += 4)          -> for i in (0 ..< n).by(4):      // .reversed counts down
while (c)                           -> while c:
do { } while (c);                   -> loop:  ending with  if not c => break
switch (x) { case 1: ... }          -> case x:  with arms  1 => ...  and  _ => ...   // no fallthrough
[[unroll]]  [[dont_unroll]]         -> @unroll  @unroll(false)        // @unroll(n) for a count
discard                             -> discard                        // a pixel stage alone; the pixel goes on as a helper of its quad
demote  (EXT_demote_to_helper_invocation) -> discard                 // SGL's discard already demotes
debugPrintfEXT("%f", x)             -> print x                        // one value; a string is unsupported-yet
```

## Functions

```glsl
float f(float x) { return x * 2.0; } -> fun f(x: float) -> float => x * 2.0
out float r  /  inout float r       -> r: mut float, called as f(mut r)   // or return a struct
in float x  /  const in float x     -> x: float                       // a parameter is immutable
recursion                           -> none: every call is inlined
callback, subroutine uniform        -> f: (float) -> float, handed a function's name or x => x + 1
```

**A function that reads a binding lists it**, `fun shade(n: vec3){frame} -> float3`, and so does every caller up to the entry point.

## Resources and bindings

**A binding carries no set or binding number.**
Its group is its position in the entry point's binding list, `{frame, work}`, and its slots are its members in declaration order, after one constant block of its plain members.
`sgl describe` reports every number.

```glsl
layout(set = 1, binding = 0)        -> none: the binding's position in the entry point's list
uniform Frame { float time; } f;    -> binding frame:  with  time: float   // plain members are the group's own constant block
uniform float time;  (loose uniform) -> a plain member of a binding
uniform View { ... } view;  (shared block) -> view: constants[view_params]   // T fills whole 16-byte rows
layout(std140)  layout(std430)  layout(scalar) -> none: natural alignment; @padding(.none) on the binding for C++'s layout
layout(offset = N)                  -> none: member order and @padding decide
layout(push_constant) uniform       -> @inline binding name:          // listed last
layout(constant_id = 0) const int N -> @option const n = 4            // the host sets it per compile, never a specialization constant
readonly buffer B { T data[]; };    -> data: buffer[T]
buffer B { T data[]; };             -> data: mut buffer[T]            // a buffer is never write-only
buffer with a header before T data[] -> none: the header as plain members, the array as its own buffer[T]
data.length()                       -> data.length
buffer of vec3, std430              -> @padding(.none) on the binding // SGL strides a float3 by 16 otherwise
buffer_reference  (device address)  -> none: a buffer or bytes member
atomic_uint  (desktop counter)      -> c: mut buffer[atomic[uint]]
sampler2D  (combined)               -> @sampler(smp) t: texture_2d[float4]  with  sampler smp:  in the binding   // or a texture and a sampler member
texture2D  sampler  (separate)      -> t: texture_2d[float4]  s: sampler
sampler2D(t, s)                     -> t.sample(uv, s)
isampler2D  usampler2D              -> texture_2d[int4]  texture_2d[uint4]   // any width from 1 to 4
sampler1D  sampler2DArray  sampler3D -> texture_1d  texture_2d_array  texture_3d
samplerCube  samplerCubeArray  sampler2DMS -> texture_cube  texture_cube_array  texture_2d_ms
sampler2DShadow  samplerCubeShadow  -> texture_2d_depth  texture_cube_depth   // sampled through a comparison_sampler
layout(rgba16f) image2D             -> mut image_2d[.rgba16_float]    // the format is sg's name: .rgba8_unorm, .r32_float, .r32_uint
readonly image2D  writeonly image2D -> image_2d[.F]  out image_2d[.F]
uimage2D  iimage2D                  -> image_2d[.r32_uint]  image_2d[.r32_sint]   // the format sets the texel type
coherent                            -> @coherent on the member        // require device_coherence
volatile  restrict                  -> none
uniform sampler2D t[64];  t[]       -> t: texture_2d[float4][64]  or  [] last   // require binding_arrays
nonuniformEXT(i)                    -> t[nonuniform i]                // an unmarked varying index is refused
accelerationStructureEXT            -> acceleration_structure[.triangles]   // .procedural or .mixed
```

## Sampling and loading

Every argument after the coordinate that is not the sampler is named.

```glsl
texture(s, uv)                      -> t.sample(uv, s)                // coordinate first; a pixel stage alone
texture(s, uv, bias)                -> t.sample(uv, s, bias = b)
textureLod(s, uv, l)                -> t.sample(uv, s, level = l)
textureGrad(s, uv, dx, dy)          -> t.sample(uv, s, grad_x = dx, grad_y = dy)
textureOffset  textureLodOffset     -> t.sample(uv, s, offset = int2(1, -1))   // with level = l for the second
texture(arr, vec3(uv, layer))       -> t.sample(uv, s, layer = i)
texture(shadow, vec3(uv, ref))      -> t.sample_compare(uv, s, reference = r)   // level = 0.0 outside a pixel stage
textureProj                         -> none: t.sample(p.xy / p.w, s)
textureGather(s, uv, 1)             -> t.gather(uv, s, component = texel_component.y)
textureGather(shadow, uv, ref)      -> t.gather_compare(uv, s, reference = r)
textureQueryLod(s, uv).x  .y        -> t.lod(uv, s)  t.lod_unclamped(uv, s)
texelFetch(s, xy, lod)              -> t.load(xy, lod)
texelFetch(ms, xy, sample)          -> t.load(xy, sample = s)
textureSize(s, lod)                 -> t.size(lod)
textureQueryLevels  textureSamples  -> t.level_count()  t.sample_count()   // t.layer_count() for an array
imageLoad(img, xy)                  -> img[xy]                        // img.load(xy)
imageStore(img, xy, v)              -> img[xy] = v                    // img.store(xy, v)
imageSize(img)                      -> img.size()
```

## Entry points and stage variables

No `void main()` per file: a file holds any number of entry points, each a function with a stage attribute.
A `gl_` variable is an attribute on a parameter or a struct member, and a `layout(location = N)` is the member's position.

```glsl
void main()  (vertex, fragment)     -> @vertex fun main_vs(v: vertex_in) -> pixel_in:  and  @pixel fun main_ps(p: pixel_in) -> float4:
layout(location = 0) in vec3 pos;  (vertex input) -> an @vertex struct, whose member order is the vertex layout
layout(location = 0) out/in vec2 uv; (varyings) -> one struct the vertex stage returns and the pixel stage takes
gl_Position                         -> @position position: hpos4      // a member of that struct
gl_FragCoord                        -> the same @position member, read in the pixel stage
gl_FragCoord.w                      -> 1.0 / p.position.w             // SGL's w is clip-space w
layout(location = 0) out vec4 color; -> return a float4, or the members of an @pixel struct in order
gl_FragDepth                        -> @depth depth: float            // @depth(.greater_equal) for layout(depth_greater)
gl_VertexIndex  gl_InstanceIndex    -> @vertex_index v: int  @instance_index i: int   // both include the draw's base, as Vulkan's do
gl_VertexID  gl_InstanceID  (desktop) -> @vertex_index  @instance_index   // the instance counts from the first one: subtract @first_instance
gl_BaseInstance                     -> @first_instance f: int         // require first_instance
gl_BaseVertex  gl_DrawID            -> none yet: pass it in a constant
gl_FrontFacing  gl_SampleID         -> @is_front_facing f: bool  @sample_index s: int
gl_SampleMaskIn  gl_SampleMask      -> @sample_mask m: uint  as a parameter, and as an @pixel struct member
gl_PrimitiveID  gl_ViewIndex        -> @primitive_id  @view_index
gl_Layer  gl_ViewportIndex          -> @layer  @viewport_index        // uint members of the vertex stage's struct
gl_ClipDistance[]                   -> @clip_distances d: float[N]
gl_CullDistance  gl_PointSize  gl_PointCoord -> none yet
gl_HelperInvocation  gl_SamplePosition -> none yet
flat  noperspective                 -> @interpolate(.flat)  @interpolate(.linear)
centroid  sample                    -> @interpolate(.perspective, .centroid)  @interpolate(.perspective, .sample)
interpolateAtSample  interpolateAtOffset -> none yet
layout(early_fragment_tests) in;    -> @early_depth_test
render state in the API             -> pipeline name:  with  vertex = main_vs, pixel = main_ps, cull = .back
layout(triangle_strip, max_vertices = N) out;  (geometry) -> @geometry(max_vertices = N)
gl_in[i]  (geometry)                -> the first parameter, an array of the vertex stage's struct
EmitVertex()  EndPrimitive()        -> s.emit(v)  s.end_strip()
layout(vertices = 3) out;  (tessellation control) -> @tessellation_control(partitioning = .integer, winding = .counter_clockwise)
gl_TessLevelOuter  gl_TessLevelInner -> @edge_factors  @inside_factors members of the struct the control stage returns
gl_InvocationID  (tessellation control) -> none: the control stage returns factors alone, and the patch passes through
gl_TessCoord                        -> @domain_location uvw: float3   // in @tessellation_evaluation
SetMeshOutputsEXT(v, p)             -> o.set_counts(v, t)             // in @mesh(32, vertices = 64, triangles = 126)
gl_MeshVerticesEXT[i]  gl_PrimitiveTriangleIndicesEXT[i] -> o.vertex(i, v)  o.triangle(i, t)
perprimitiveEXT outputs             -> mesh_output[T, F]  and  o.primitive(i, f)
EmitMeshTasksEXT  taskPayloadSharedEXT -> dispatch_mesh(x, y, z, payload)  in a @task stage
```

## Compute: invocation ids, shared memory, barriers, atomics, subgroups

```glsl
layout(local_size_x = 8, local_size_y = 8) in; -> @compute(8, 8)  // a bare @compute chooses a size
local_size_x_id  gl_WorkGroupSize   -> @compute(n)  with  const n = 64,  or  @option const n = 64
gl_GlobalInvocationID  gl_LocalInvocationID -> @thread_id id: int3  @local_thread_id lt: int3   // int3, not uvec3
gl_WorkGroupID  gl_LocalInvocationIndex -> @workgroup_id g: int3  @local_thread_index li: int
gl_NumWorkGroups                    -> none yet: pass the count in a constant
shared float tile[256];             -> @workgroup binding tile:  with  values: float[256]   // listed like a binding
barrier()  groupMemoryBarrier()  memoryBarrierShared() -> workgroup_barrier()   // every SGL barrier also waits for the workgroup
memoryBarrierBuffer()               -> storage_barrier()
memoryBarrierImage()                -> texture_barrier()
memoryBarrier() without barrier()   -> none: a barrier always waits for the workgroup
atomicAdd(buf.c[i], v)              -> let old = c[i].add(v)          // c: mut buffer[atomic[uint]]; every update gives the value before
atomicMin  atomicMax                -> c[i].min(v)  c[i].max(v)
atomicAnd  atomicOr  atomicXor      -> c[i].bit_and(v)  c[i].bit_or(v)  c[i].bit_xor(v)
atomicExchange                      -> c[i].exchange(v)
atomicCompSwap(m, compare, data)    -> c[i].compare_exchange_strong(compare, data)   // or compare_exchange_weak in a retry loop
atomicLoad  atomicStore             -> c[i].load()  c[i].store(v)
atomicAdd on a float                -> atomic[float] and add          // never in a pixel stage
imageAtomicAdd(img, xy, v)  imageAtomicMax -> img[xy].add(v)  img[xy].max(v)   // @atomic on a .r32_uint or .r32_sint member; require image_atomics
gl_SubgroupSize  gl_SubgroupInvocationID -> @subgroup_size  @subgroup_invocation_id   // require subgroups for every subgroup line
gl_NumSubgroups  gl_SubgroupID      -> none yet: li / subgroup size
subgroupElect  subgroupBallot       -> subgroup_elect()  subgroup_ballot(b)   // a uint4
subgroupAny  subgroupAll            -> subgroup_any(b)  subgroup_all(b)
subgroupAdd  subgroupMul            -> subgroup_add(x)  subgroup_mul(x)
subgroupMin  subgroupMax            -> subgroup_min(x)  subgroup_max(x)
subgroupAnd  subgroupOr  subgroupXor -> subgroup_bit_and(x)  subgroup_bit_or(x)  subgroup_bit_xor(x)
subgroupInclusiveAdd  subgroupExclusiveAdd -> subgroup_inclusive_add(x)  subgroup_exclusive_add(x)   // _mul likewise
subgroupBroadcast  subgroupBroadcastFirst -> subgroup_broadcast(x, lane)  subgroup_broadcast_first(x)
subgroupShuffle  subgroupShuffleXor -> subgroup_shuffle(x, lane)  subgroup_shuffle_xor(x, mask)
subgroupShuffleUp  subgroupShuffleDown -> subgroup_shuffle_up(x, delta)  subgroup_shuffle_down(x, delta)
subgroupBallotBitCount(subgroupBallot(b)) -> subgroup_add(if b => 1u else 0u)
subgroupAllEqual  subgroupBarrier   -> none yet
subgroupQuadSwapHorizontal  subgroupQuadSwapVertical  subgroupQuadSwapDiagonal -> quad_swap_x(x)  quad_swap_y(x)  quad_swap_diagonal(x)
subgroupQuadBroadcast               -> quad_broadcast(x, i)           // quad_any and quad_all require quad_control
```

## Preprocessor and modules

SGL has no preprocessor.
A branch on a constant leaves the text, and the binding footprint, with only what that branch used.

```glsl
#version 460                        -> none: SGL has one version
#extension GL_EXT_ray_query : require -> require ray_query            // a feature by sg's name: subgroups, shader_f16, binding_arrays
#include "common.glsl"              -> use common                     // that file starts with: module common
names of an included file           -> common.name                    // a use brings no unqualified name
#define N 16                        -> const N = 16
#define SQ(x) ((x) * (x))           -> fun sq(x: float) => x * x      // fun sq[T](x: T) -> T for every type
#ifdef USE_FOG  and  -DUSE_FOG      -> @option const use_fog = false, then if use_fog:   // set per compile by the host
#if on a device capability          -> const if has(.subgroups):
#pragma  __LINE__                   -> none
```

## Ray tracing

`require ray_query` grants inline traces, and `require raytracing_pipeline` the pipeline stages.

```glsl
origin, tmin, direction, tmax arguments -> ray(origin = o, direction = d, t_min = 0.001, t_max = 100.0)   // pos3 and vec3
gl_RayFlagsOpaqueEXT  gl_RayFlagsNoOpaqueEXT -> ray_flags.force_opaque  ray_flags.force_non_opaque
gl_RayFlagsTerminateOnFirstHitEXT   -> ray_flags.accept_first_hit_and_end_search
gl_RayFlagsSkipClosestHitShaderEXT  -> ray_flags.skip_closest_hit
gl_RayFlagsCullBackFacingTrianglesEXT  gl_RayFlagsCullFrontFacingTrianglesEXT -> ray_flags.cull_back_facing  ray_flags.cull_front_facing
gl_RayFlagsCullOpaqueEXT  gl_RayFlagsCullNoOpaqueEXT -> ray_flags.cull_opaque  ray_flags.cull_non_opaque
gl_RayFlagsSkipTrianglesEXT  gl_RayFlagsSkipAABBEXT -> ray_flags.skip_triangles  ray_flags.skip_procedural
rayQueryEXT q;  rayQueryInitializeEXT -> let q = world.query(r, flags = f, mask = 0x01)
while (rayQueryProceedEXT(q))       -> for c in q.candidates:
rayQueryGetIntersectionTypeEXT(q, false) -> c.is_triangle  c.is_procedural
rayQueryConfirmIntersectionEXT  rayQueryGenerateIntersectionEXT(q, t) -> c.commit()  c.commit(t)
rayQueryGetIntersectionTEXT(q, false) -> c.t
rayQueryTerminateEXT                -> break
rayQueryGetIntersectionTypeEXT(q, true)  rayQueryGetIntersectionTEXT(q, true) -> q.hit.is_hit  q.hit.t   // read after the loop
rayQueryGetIntersectionBarycentricsEXT(q, true) -> q.hit.barycentrics.yz   // three weights in SGL
inline trace without a loop         -> world.trace(r)  or  is_occluded(world, r)
rayGen  miss  closestHit  shaders   -> @raygen  @miss  @closest_hit   // the payload is p: mut T
anyHit  intersection  callable      -> @any_hit  @intersection  @callable
rayPayloadEXT  rayPayloadInEXT      -> a let mut of the payload in the caller, p: mut T in the stage
traceRayEXT(tlas, f, m, sbt..., o, tmin, d, tmax, 0) -> trace(world, r, path_rays.surface, mut p, flags = f)   // a ray set, no indices
hitAttributeEXT vec2 barycentrics   -> h.barycentrics                 // three weights, in a closest hit or any hit
ignoreIntersectionEXT  terminateRayEXT -> return hit_decision.ignore  return hit_decision.accept_and_end_search
reportIntersectionEXT(t, kind)      -> return report(t = t, attributes = a)
executeCallableEXT(i, 0)  callableDataEXT -> table[i](mut p)  with  callables table = (f, g)
gl_LaunchIDEXT  gl_LaunchSizeEXT    -> @launch_id id: int3  @launch_size size: int3
gl_HitTEXT  gl_RayTminEXT           -> h.t  h.ray.t_min
gl_WorldRayOriginEXT  gl_WorldRayDirectionEXT -> h.ray.origin  h.ray.direction
gl_ObjectRayOriginEXT               -> h.to_object(h.ray.origin)
gl_InstanceCustomIndexEXT  gl_InstanceID -> h.instance_id  h.instance_index
gl_PrimitiveID  gl_GeometryIndexEXT -> h.primitive_index  h.geometry_index
gl_HitKindEXT                       -> h.is_front_face
gl_ObjectToWorldEXT  gl_WorldToObjectEXT -> h.object_to_world  h.world_to_object   // affine3; h.to_world(p) applies it
shader binding table, hit groups    -> hit_group name for path_rays:  and  @raytracing pipeline name:
reorderThreadNV  hitObjectNV        -> maybe_reorder(hint, bits)  trace_hit(...)  h.invoke(mut p)
```

## Deliberately absent

- **The preprocessor and `#version`**: `use`, `const`, `@option`, `require` and `const if` cover what `#include`, `#define`, `#extension` and `#if` did.
- **Set and binding numbers**: a binding's group is its place in the entry point's list, and `sgl describe` gives the host every number.
- **Layout qualifiers**: `std140`, `std430` and `offset` give way to the compiler's natural layout, and `@padding(.none)` promises C++'s.
- **Combined image samplers as a type**: a texture and a sampler are two members, and `@sampler(name)` pairs them where every call would.
- **Implicit conversions**: a value changes type only through `as` or a constructor.
- **`?:`**: `if c => a else b` is the expression, and `select` the form that evaluates both sides.
- **A matrix subscript**: `m.column(i)` and `m.row(i)` name what they read.
- **`out` and `inout`**: a mut parameter takes a place marked `mut` at the call.
- **Global `in` and `out` variables**: an entry point takes and returns structs, member order is the location, and an attribute names each `gl_` value.
- **Global mutable state**: a function reaches data through a parameter or a binding it lists.
- **An unmarked non-uniform index**: `nonuniform i` is required wherever the compiler cannot prove an index uniform.
- **Precision qualifiers**: a type says its width, `half` where 16 bits are meant.
