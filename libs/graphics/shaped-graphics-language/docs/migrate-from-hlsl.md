# Migrating from HLSL

What you would write in HLSL, and what SGL has instead — one mapping per line, the familiar spelling on the left.
It exists for the search you were about to run: grep for the HLSL name you know, and the line it lands on names ours.
A construct that looks missing is usually here under another name, or deliberately absent with its replacement named.
Anything the compiler does not carry yet is the diagnostic `unsupported-yet`, never a guess, and a line that says so means it.
The [specification](spec/_index.md) is the language, and [porting-an-hlsl-renderer.md](porting-an-hlsl-renderer.md) the narrative guide to porting a renderer; this file only maps.
`uv run dev.py run sgl -- emit <file> --entry <name> --target hlsl-dx12` shows the HLSL any SGL entry point becomes.
Back to the [readme](../readme.md).

## Types

Blocks are indentation rather than braces, and a declaration is `name: type`.
Nothing converts implicitly but a literal.

```hlsl
float int uint bool float4 int3 uint2 bool4 -> same
half  min16float  float16_t         -> half                          // exactly 16 bits; require shader_f16
int16_t  uint16_t                   -> short  ushort                 // require shader_int16
int64_t  uint64_t  double           -> long  ulong  double           // require shader_int64, shader_f64
float3 position / direction         -> pos3  vec3                    // a mat4 or affine3 translates a pos3 and never a vec3
float4 clip-space position          -> hpos4
float4x4  float3x3  float2x2        -> mat4  mat3  mat2              // column-major, vector on the right: M * v
float3x4  (object-to-world rows)    -> affine3                       // affine3.from_rows(r0, r1, r2)
float4x3  float2x3  other shapes    -> none yet: unsupported-yet
row_major  column_major             -> none: every matrix is column-major in memory too
float a[4];  float a[3][5];         -> a: float[4]  a: float[3, 5]   // a[i, j] or a[i][j]
typedef float3 color;               -> type color = float3
struct S { float a; };              -> struct s:  with  a: float  indented below
enum class E { A, B };  E::A        -> enum e:  with one case per line;  e.a, or .a where the type is known
static const float k = 2;           -> const k = 2.0                 // a computed const may call your functions
static const float t[3] = {1,2,3};  -> const t = [1.0, 2.0, 3.0]
static (mutable global)             -> none: pass a mut parameter, or write through a binding
```

## Variables, vectors and matrices

```hlsl
float x = 1;                        -> let x = 1.0                    // immutable; let mut x = 1.0 to assign later
float x;                            -> let mut x: float               // assigned on every path before a read
(float)i  float(i)                  -> i as float  or  float(i)
float3 v = 1.0;                     -> float3(1.0)                    // no implicit scalar-to-vector
float3 v = someFloat4;              -> f.xyz                          // no implicit truncation
float4(v.xyz, 1)                    -> float4(..v.xyz, 1.0)           // `..` splats; float4(..(a + b), 1.0) for an operation
v.xyzw  v.rgba  v.xy = p            -> same                           // one alphabet per swizzle: v.xg is unknown-member
float4x4(r0, r1, r2, r3)            -> mat4(c0, c1, c2, c3)           // SGL takes COLUMNS, HLSL takes rows
m[i]  m[i][j]  m._m12               -> m.row(i)  m.row(i)[j]          // no matrix subscript; m.column(i) for a column
mul(M, v)  mul(A, B)                -> M * v  A * B
mul(v, M)                           -> transpose(M) * v
mul(M, float4(p, 1))                -> M * p  with  p: pos3           // gives hpos4
transpose  determinant              -> same                           // determinant takes a mat4 alone
inverse (hand-written)              -> none yet: write it, or upload the inverse
S s = { 1, 2 };                     -> let s: S = (1.0, 2.0)  or  S(1.0, 2.0)
S s; s.a = 1; s.b = 2;              -> let s: S = {a = 1.0, b = 2.0}  // a field may carry a default
(S)0                                -> none: give every field a value or a default
```

## Operators and math intrinsics

**Bit operators bind tighter than comparisons**, unlike HLSL: `a & mask == 0` is `(a & mask) == 0`.
Mixing two operators of one level needs parentheses: `(a & b) | c`, `a and (b or c)`.

```hlsl
c ? a : b                           -> if c => a else b               // evaluates only the side it takes
select(c, a, b)                     -> select(c, a, b)                // evaluates both
&&  ||  !                           -> and  or  not                   // `!` is reserved
x++  ++x  x--                       -> x += 1  x -= 1
a == b  (vectors)                   -> equal(a, b)  not_equal(a, b)   // a == b of vectors is ONE bool, all equal
any(x)  all(x)                      -> any(m)  all(m)                 // bool vectors alone: any(equal(a, b))
0 <= i && i < n                     -> 0 <= i < n
fmod(a, b)  a % b                   -> a % b                          // truncates; mod(a, b) floors
lerp  frac  rsqrt                   -> mix  fract  inverse_sqrt
mad(a, b, c)                        -> fma(a, b, c)                   // rounded once on every target
rcp(x)                              -> 1.0 / x
sincos(x, s, c)                     -> sin(x)  cos(x)
modf  frexp  ldexp                  -> none yet: trunc(x) and x - trunc(x);  x * exp2(e)
isnan  isinf  isfinite              -> is_nan  is_inf  not (is_nan(x) or is_inf(x))
saturate clamp min max abs sign step smoothstep -> same          // sign gives the argument's type, never int
sqrt pow exp exp2 log log2 log10    -> same
sin cos tan asin acos atan atan2    -> same                           // radians, degrees and const pi too
dot cross length distance normalize reflect refract -> same       // geometric ones take vec3: n as vec3
faceforward                         -> none yet: select(dot(n, i) < 0.0, n, -n)
asfloat  asuint  asint              -> float.from_bits(u)  f.bits  int.from_bits(u)
f32tof16  f16tof32                  -> pack_half2x16(v)  unpack_half2x16(u)   // two halves per uint
countbits  reversebits              -> count_bits  reverse_bits
firstbitlow  firstbithigh           -> first_bit_low  first_bit_high
ddx  ddy  fwidth                    -> same                           // coarse on every target; ddx_fine for fine
precise                             -> @float(.precise) on the function
```

## Control flow

```hlsl
if (c) { } else { }                 -> if c:  and  else:              // one line: if c => return x
for (int i = 0; i < n; ++i)         -> for i in 0 ..< n:              // 0 ..= n includes n
for (i = 0; i < n; i += 4)          -> for i in (0 ..< n).by(4):      // .reversed counts down
while (c)                           -> while c:
do { } while (c);                   -> loop:  ending with  if not c => break
switch (x) { case 1: ... }          -> case x:  with arms  1 => ...  and  _ => ...   // no fallthrough
[unroll]  [unroll(n)]  [loop]       -> @unroll  @unroll(n)  @unroll(false)
[branch]  [flatten]                 -> none: an if runs one branch, select evaluates both
discard  clip(x)                    -> discard  if x < 0.0 => discard // a pixel stage alone
printf("%f", x)                     -> print x                        // one value; a string is unsupported-yet
```

## Functions and generics

```hlsl
float f(float x) { return x * 2; }  -> fun f(x: float) -> float => x * 2.0
out float r  /  inout float r       -> r: mut float, called as f(mut r)   // or return a struct
inline                              -> none: every call is inlined
default and named arguments         -> k: float = 1.0  and  f(x, k = 2.0)
template<typename T> T f(T x)       -> fun f[T](x: T) -> T            // deduced at the call
template<int N> float f(float v[N]) -> fun f[n: int](v: float[n])
template<typename T> struct Box     -> struct box[T]:  with  value: T
member function  this.x             -> fun at(self, d: float) in the struct's block, and self.x
static member function              -> a fun without self in the block, called on the type: affine3.from_rows(...)
operator+ (HLSL 2021)               -> @operator("+") fun add_pairs(a: pair, b: pair) -> pair
callback, function pointer          -> f: (float) -> float, handed a function's name or x => x + 1
```

**A function that reads a binding lists it**, `fun shade(n: vec3){frame} -> float3`, and so does every caller up to the entry point.

## Resources and bindings

**A binding carries no register.**
Its group is its position in the entry point's binding list, `{frame, work}`, and its slots are its members in declaration order, after one constant block of its plain members.
`sgl describe` reports every number.

```hlsl
cbuffer Frame { float time; }       -> binding frame:  with  time: float   // plain members are the group's own constant block
ConstantBuffer<View> view;          -> view: constants[view_params]  // T fills whole 16-byte rows
register(b0, space1)                -> none: the binding's position in the entry point's list
root constants, push constants      -> @inline binding name:          // listed last
StructuredBuffer<T>  RWStructuredBuffer<T> -> buffer[T]  mut buffer[T]   // a buffer is never write-only
StructuredBuffer<float3>            -> @padding(.none) on the binding // SGL strides a float3 by 16 otherwise
buf.GetDimensions(n, stride)        -> buf.length
ByteAddressBuffer  RWByteAddressBuffer -> bytes  mut bytes
Load  Load2  Load3  Load4  Store    -> b.load(o)  b.load4(o)  b.store(o, v)   // uint words, offset a multiple of 4
AppendStructuredBuffer              -> none: a mut buffer and an atomic[uint] counter
Texture2D<float4>  Texture2D<uint>  -> texture_2d[float4]  texture_2d[uint]
Texture1D  Texture2DArray  Texture3D -> texture_1d  texture_2d_array  texture_3d
TextureCube  TextureCubeArray  Texture2DMS -> texture_cube  texture_cube_array  texture_2d_ms
Texture2D<float> of depth           -> texture_2d_depth               // sample_compare needs one
RWTexture2D<float4>                 -> mut image_2d[.rgba16_float]    // names its format; out image_2d[.F] if only written
RasterizerOrderedTexture2D          -> none yet: unsupported-yet
globallycoherent                    -> @coherent on the member        // require device_coherence
SamplerState  SamplerComparisonState -> s: sampler  s: comparison_sampler
static sampler in the root signature -> sampler name:  with  filter = .linear  and  address = .clamp_edge
Texture2D t[64];  ResourceDescriptorHeap -> t: texture_2d[float4][64]  or  [] last   // require binding_arrays
NonUniformResourceIndex(i)          -> t[nonuniform i]                // an unmarked varying index is refused
RaytracingAccelerationStructure     -> acceleration_structure[.triangles]   // .procedural or .mixed
```

## Sampling and loading

Every argument after the coordinate that is not the sampler is named.

```hlsl
t.Sample(s, uv)                     -> t.sample(uv, s)                // coordinate first; a pixel stage alone
t.SampleLevel(s, uv, l)             -> t.sample(uv, s, level = l)
t.SampleBias  t.SampleGrad          -> t.sample(uv, s, bias = b)  t.sample(uv, s, grad_x = dx, grad_y = dy)
Sample with an int2 offset          -> t.sample(uv, s, offset = int2(1, -1))
Texture2DArray.Sample(s, float3(uv, i)) -> t.sample(uv, s, layer = i)
t.SampleCmp  t.SampleCmpLevelZero   -> t.sample_compare(uv, s, reference = r)  and  level = 0.0
t.Gather  t.GatherGreen  t.GatherCmp -> t.gather(uv, s)  component = texel_component.y  t.gather_compare
t.CalculateLevelOfDetail(s, uv)     -> t.lod(uv, s)                   // t.lod_unclamped for the unclamped one
t.Load(int3(xy, mip))  t[xy]        -> t.load(xy, mip)  t[xy]
Texture2DMS.Load(xy, s)             -> t.load(xy, sample = s)
t.GetDimensions                     -> t.size(mip)  t.level_count()  t.layer_count()  t.sample_count()
RWTexture2D u[xy] = v               -> img[xy] = v                    // img.store(xy, v), img.load(xy)
```

## Entry points and stage semantics

No semantic strings: a system value is an attribute, and an interface member's position is its location.

```hlsl
VSMain  PSMain                      -> @vertex fun main_vs(v: vertex_in) -> pixel_in:  and  @pixel fun main_ps(p: pixel_in) -> float4:
[numthreads(8, 8, 1)]               -> @compute(8, 8)                 // a bare @compute chooses a size
POSITION  TEXCOORD0  (vertex input) -> an @vertex struct, whose member order is the vertex layout
SV_Position                         -> @position position: hpos4      // the pixel stage reads the same member
SV_Target  SV_Target1               -> return a float4, or the members of an @pixel struct in order
SV_Depth  SV_DepthGreaterEqual      -> @depth depth: float  @depth(.greater_equal)
SV_VertexID  SV_InstanceID          -> @vertex_index v: int  @instance_index i: int   // int, not uint
SV_IsFrontFace  SV_SampleIndex  SV_Coverage -> @is_front_facing  @sample_index  @sample_mask
SV_PrimitiveID  SV_ViewID           -> @primitive_id  @view_index
SV_RenderTargetArrayIndex  SV_ViewportArrayIndex -> @layer  @viewport_index   // uint members
SV_ClipDistance                     -> @clip_distances d: float[N]
SV_CullDistance                     -> none yet: unsupported-yet
nointerpolation  noperspective      -> @interpolate(.flat)  @interpolate(.linear)
centroid  sample                    -> @interpolate(.perspective, .centroid)  @interpolate(.perspective, .sample)
[earlydepthstencil]                 -> @early_depth_test
pipeline state object               -> pipeline name:  with  vertex = main_vs, pixel = main_ps, cull = .back
[RootSignature(...)]                -> none: the binding lists are the layout
[maxvertexcount(N)]  Append         -> @geometry(max_vertices = N)  s.emit(v)  s.end_strip()
hull and domain shaders             -> @tessellation_control(partitioning = .integer, winding = .clockwise)  @tessellation_evaluation
SetMeshOutputCounts  DispatchMesh   -> @mesh(...)  o.set_counts(v, t)  and  @task(...)  dispatch_mesh(x, y, z, payload)
```

## Compute: thread ids, groupshared, barriers, atomics, wave ops

```hlsl
SV_DispatchThreadID  SV_GroupThreadID -> @thread_id id: int3  @local_thread_id lt: int3   // int3, not uint3
SV_GroupID  SV_GroupIndex           -> @workgroup_id g: int3  @local_thread_index li: int
groupshared float tile[256];        -> @workgroup binding tile:  with  values: float[256]   // listed like a binding
GroupMemoryBarrierWithGroupSync()   -> workgroup_barrier()
DeviceMemoryBarrierWithGroupSync()  -> storage_barrier()              // texture_barrier() for images
RWStructuredBuffer<uint> + Interlocked -> c: mut buffer[atomic[uint]]
InterlockedAdd(c[i], v, old)        -> let old = c[i].add(v)          // every update gives the value before
InterlockedMin  InterlockedMax      -> c[i].min(v)  c[i].max(v)
InterlockedAnd  InterlockedOr  InterlockedXor -> c[i].bit_and(v)  c[i].bit_or(v)  c[i].bit_xor(v)
InterlockedExchange                 -> c[i].exchange(v)
InterlockedCompareExchange          -> c[i].compare_exchange_strong(e, d)   // or compare_exchange_weak in a retry loop
atomic plain read / write           -> c[i].load()  c[i].store(v)
InterlockedAdd on a float           -> atomic[float] and add          // never in a pixel stage
WaveGetLaneCount  WaveGetLaneIndex  -> @subgroup_size  @subgroup_invocation_id   // require subgroups for every wave line
WaveIsFirstLane  WaveActiveBallot   -> subgroup_elect()  subgroup_ballot(b)
WaveActiveAnyTrue  WaveActiveAllTrue -> subgroup_any(b)  subgroup_all(b)
WaveActiveSum  WaveActiveProduct   -> subgroup_add(x)  subgroup_mul(x)
WaveActiveMin  WaveActiveMax       -> subgroup_min(x)  subgroup_max(x)
WaveActiveBitAnd  WaveActiveBitOr  WaveActiveBitXor -> subgroup_bit_and(x)  subgroup_bit_or(x)  subgroup_bit_xor(x)
WaveActiveCountBits(b)              -> subgroup_add(if b => 1u else 0u)
WavePrefixSum  WavePrefixProduct    -> subgroup_exclusive_add(x)  subgroup_exclusive_mul(x)
WaveReadLaneFirst  WaveReadLaneAt   -> subgroup_broadcast_first(x)  subgroup_shuffle(x, lane)
WaveActiveAllEqual  WaveMatch       -> none yet: unsupported-yet
QuadReadAcrossX  QuadReadAcrossY  QuadReadAcrossDiagonal -> quad_swap_x(x)  quad_swap_y(x)  quad_swap_diagonal(x)
QuadReadLaneAt  QuadAny  QuadAll    -> quad_broadcast(x, i)  quad_any(b)  quad_all(b)   // the votes require quad_control
[WaveSize(32)]                      -> @preferred_subgroup_size(32)   // a request, never a promise
```

## Preprocessor and modules

SGL has no preprocessor.
A branch on a constant leaves the text, and the binding footprint, with only what that branch used.

```hlsl
#include "common.hlsli"             -> use common                     // that file starts with: module common
names of an included file           -> common.name                    // a use brings no unqualified name
#define N 16                        -> const N = 16
#define SQ(x) ((x) * (x))           -> fun sq(x: float) => x * x      // fun sq[T](x: T) -> T for every type
#ifdef USE_FOG  and  -D USE_FOG     -> @option const use_fog = false, then if use_fog:   // set per compile by the host
#if on a device capability          -> const if has(.subgroups):
#pragma  __LINE__                   -> none
```

## Ray tracing

`require ray_query` grants inline traces, and `require raytracing_pipeline` the pipeline stages.

```hlsl
RayDesc                             -> ray(origin = o, direction = d, t_min = 0.001, t_max = 100.0)   // pos3 and vec3
RAY_FLAG_CULL_BACK_FACING_TRIANGLES -> ray_flags.cull_back_facing    // DXR's names without the prefix
RayQuery<F>  q.TraceRayInline       -> let q = world.query(r, flags = f, mask = 0x01)
q.Proceed()                         -> for c in q.candidates:
CommitNonOpaqueTriangleHit  CommitProceduralPrimitiveHit -> c.commit()  c.commit(t)
q.Abort()                           -> break
CommittedStatus  CommittedRayT      -> q.hit.is_hit  q.hit.t          // read after the loop
CommittedTriangleBarycentrics       -> q.hit.barycentrics.yz          // three weights in SGL
inline trace without a loop         -> world.trace(r)  or  is_occluded(world, r)
raygeneration  miss  closesthit     -> @raygen  @miss  @closest_hit   // the payload is p: mut T
anyhit  intersection  callable      -> @any_hit  @intersection  @callable
TraceRay(scene, f, m, ..., r, p)    -> trace(world, r, path_rays.surface, mut p, flags = f)   // a ray set, no indices
IgnoreHit  AcceptHitAndEndSearch    -> return hit_decision.ignore  return hit_decision.accept_and_end_search
ReportHit(t, kind, attr)            -> return report(t = t, attributes = a)
CallShader(i, p)                    -> table[i](mut p)  with  callables table = (f, g)
DispatchRaysIndex  DispatchRaysDimensions -> @launch_id id: int3  @launch_size size: int3
RayTCurrent  WorldRayOrigin         -> h.t  h.ray.origin
InstanceID  PrimitiveIndex  GeometryIndex -> h.instance_id  h.primitive_index  h.geometry_index
HitKind()                           -> h.is_front_face
ObjectToWorld3x4                    -> h.object_to_world              // an affine3; h.to_world(p) applies it
shader table, hit groups            -> hit_group name for path_rays:  and  @raytracing pipeline name:
MaybeReorderThread  HitObject       -> maybe_reorder(hint, bits)  trace_hit(...)  h.invoke(mut p)
```

## Deliberately absent

- **The preprocessor**: `use`, `const`, `@option` and `const if` cover what `#include`, `#define` and `#if` did.
- **Register numbers**: a binding's group is its place in the entry point's list, and `sgl describe` gives the host every number.
- **Implicit conversions**: a value changes type only through `as` or a constructor.
- **`?:`**: `if c => a else b` is the expression, and `select` the form that evaluates both sides.
- **A matrix subscript**: `m.row(i)` and `m.column(i)` name what they read, where HLSL's `m[i]` is a row and the other targets' a column.
- **`out` and `inout`**: a mut parameter takes a place marked `mut` at the call.
- **Semantic strings**: member order is the location, and an attribute names each system value.
- **Global mutable state**: a function reaches data through a parameter or a binding it lists.
- **An unmarked non-uniform index**: `nonuniform i` is required wherever the compiler cannot prove an index uniform.
- **Platform `#if`s**: a non-portable form is granted by `require`, and `has(.feature)` branches where both paths exist.
