# Emitting

*Tracer: deliberately thin.*

An emitter writes the text a graphics API compiles, from one flat tree of a [checked module](checking.md#the-flat-tree).
It carries what [cube.sgl](../../../tests/samples/cube.sgl) needs, and compute entry points, groups, buffers, enums and `case` besides; every other construct is `unsupported`.
The cube's text has met its readers: DXC compiles both HLSL targets, and WebGPU compiles the WGSL.
[sgl-cube](../../../../../../examples/graphics/sgl-cube/sgl_cube.cc) draws the same picture on all three, and no rule below had to change for it.
**The MSL text has met its reader too**: slib's Metal compiler compiles it, and sg's tier-1 tests draw and dispatch with it on a Metal device.
Back to the [semantics](_index.md); the reasons are in [why/emitting.md](why/emitting.md).

## Targets

* **EMIT-1** A **target** is a text format together with the addressing rules of the backend that reads it.
* **EMIT-2** The targets are `hlsl-dx12`, `hlsl-vulkan`, `wgsl` and `msl` ([why](why/emitting.md#emit-2)).
* **EMIT-3** Every target's text carries its final addresses: no later pass numbers a binding, a location or an offset.
* **EMIT-4** No target depends on a flag of the compiler that reads its text for its meaning ([why](why/emitting.md#emit-4)).
  A text means what it says under every flag, or it fails to compile without the one it needs, and never means something else.
  HLSL that names a 16-bit type needs DXC's `-enable-16bit-types`, which slib's SGL edge passes on every compile.
  MSL that holds a coherent member or an image atomic needs the language version that has it (EMIT-150, EMIT-151).
  slib's SGL edge has a metallib compiled against MSL 3.2, and the driver compiles source at the newest version the device has.
* **EMIT-5** One emission writes one entry point: that entry point, and exactly the structs and the binding it needs.
* **EMIT-6** Nothing in the text of one entry point depends on the text of another ([why](why/emitting.md#emit-6)).
* **EMIT-7** An emitter reads the flat tree, the module's types and the module's bindings, and never an AST.
* **EMIT-65** An emitter reads a tree in the [core form](legalization.md#the-core-form), and it transforms nothing: the legalizer runs in front of it.
* **EMIT-72** Emitting an entry point of a checked module legalizes it first, since the check pass writes the structured form; a tree handed over by itself is core, or it is EMIT-66.
* **EMIT-8** Emitting is deterministic: one checked module, one entry point and one target give one text.

## Errors

* **EMIT-9** Emitting is total: its result is the text, or a list of errors and no text.
* **EMIT-10** A module that reported an error is the error `module-has-errors`, whichever entry point is asked for.
* **EMIT-11** An entry point the module does not hold is `unknown-entry-point`.
* **EMIT-283** An entry point whose tree the check decided by its target is written for that target alone, and for any other is `flattened-for-another-target`, naming both.
  A decision is a `const if` on `target_api` or `target_language`, a `has`, a text type or a target's text (CHK-426); a check with no target decides them for `.sgl`.
  A tree that decided none of them is every target's.
* **EMIT-12** A construct that no emitter carries yet is `unsupported`, and its detail names the construct; an emitter never guesses an address.
* **EMIT-13** An entry point is written for every target or for none ([why](why/emitting.md#emit-13)).
  No error depends on the target but EMIT-109's, EMIT-122's, EMIT-128's, EMIT-261's, EMIT-265's, EMIT-283's and EMIT-284's.
* **EMIT-284** CHK-345's traversal entry points and `sgl_empty_closest_hit` are metal's: HLSL for dx12 and for vulkan refuses each as `unsupported`, as SGL's own DXIL and SPIR-V do.
  An HLSL intersection takes no parameters, and an HLSL hit stage takes its payload; sg builds these groups there from their own intersection and any hit.
* **EMIT-109** An entry point that needs a feature no device of the target has is `target-lacks-feature`, and its detail names the feature.
  Today that is `wgsl` against `binding_arrays`, `multisampled_array_textures`, `raytracing_pipeline`, `geometry_shader` and `tessellation_shader`.
  It is also `wgsl` against `shader_int16`, `device_coherence`, `image_atomics`, `first_instance` and `helper_lane_query`, which core WebGPU has none of.
  And it is `wgsl` against `shader_int64`, `shader_f64` and `shader_int64_atomics`, which no WebGPU has.
  It is `wgsl` against `vertex_pipeline_stores` too, which only a native vertex stage needs there, since WebGPU draws the others as compute (CHK-531).
  It is `wgsl` and `msl` against `readwrite_norm16_image_formats`, a `mut` image of a 16-bit normalized format, whose read-write tiers 2 both leave the six out.
  It is `wgsl` against `early_depth_test`, a pixel stage whose early tests change a result, since WGSL has no such attribute (CHK-567).
  `ray_query` is none of them: WGSL writes a trace's emulated form (EMIT-135).
  The shader chose it by `require`, so a portable shader still meets EMIT-13's promise.
* **EMIT-66** A tree that is not core is the error `not-core`, and its detail names the first node that offends.
* **EMIT-67** A `print` is `unsupported` without diagnostics, which is why the driver legalizes every entry point without them there (LEGAL-63).
  A description holds whichever a compile asks for, so no print keeps `sgl describe` from writing one.

## Names

* **EMIT-14** Every name an emitter writes comes from the entry point's mint ([CHK-104](checking.md#the-flat-tree)).
* **EMIT-15** Each target has a list of **reserved words**: its keywords and its predeclared types, together with every name a builtin writes in that target (EMIT-74).
  That is the function a call is written as, and every name a writer of its own calls, declares or reaches into, which its record lists per target.
* **EMIT-16** The reserved words of the target are taken in the mint before anything else is minted.
* **EMIT-17** A struct, a binding or a local whose name is reserved in a target is minted from that name and a trailing underscore, in that target only.
  Every target reserves each name that starts with `sgl_`, which is where an emitter's own names stand, so `sgl_data` is written `sgl_data_`.
  An entry point the check pass adds under such a name keeps it (CHK-345).
* **EMIT-96** Two structs of one name, which the program's file shadowing one of the prelude's gives ([CHK-188](checking.md#symbols)), are written under two names: the one written later is minted.
  The same holds for the cases of two enums of one name.
* **EMIT-18** A member whose name is reserved gets trailing underscores until it is free among its siblings, in that target only.
* **EMIT-312** `layouts` names each value of a constant block or a buffer's element twice: `name` as the output spells it, and `source_name` as the program does.
  So `look.tone.bias` has the `source_name` `tone.bias` on every target, where MSL's `name` is `tone.bias_` (EMIT-18).
  `name` is what a compiler reflecting the text reports, and `source_name` what a host that fills the block by name looks up.
  A value the output writes as its scalars (EMIT-112) is one field per scalar, each with the value's `source_name`.
  It is empty where the program names nothing: padding, the value of a buffer of a builtin, and a block SGL declares itself.
* **EMIT-19** A `@builtin` declaration is never written by its name: each target spells it as its record in the builtin registry says (EMIT-74).
* **EMIT-20** An entry point keeps its name where the target allows it, and where the target reserves it, it is minted like any other name (EMIT-17); the text reports the name it declares.
* **EMIT-21** *Retired:* `reserved-entry-point-name` is no longer reported, since EMIT-20 renames the entry point instead ([why](why/emitting.md#emit-21)).

The struct `target` of the cube is reserved in WGSL and nowhere else.

```wgsl
struct target_ {
    @location(0) color: vec4f,
}
```

## Types

* **EMIT-22** A struct of the program keeps its name, and a builtin type is spelled as its record says, which today is the table below.
* **EMIT-179** An instance of a generic struct is named after its template and its arguments, `pair_float_int` for `pair[float, int]`, with every character no identifier holds written `_` (CHK-339).
  Instances of one template whose members came out alike are one struct, named after the first a tree needs: after the front end nothing tells them apart.
* **EMIT-23** A struct is declared after every struct it holds.
  It is declared where something the body reaches holds one, or where a binding or the stage edge does: a struct LEGAL-61 split into its fields is declared nowhere.
* **EMIT-106** A field of type `void` holds nothing, so no target declares it, and a construction writes no argument for it.
* **EMIT-107** A struct whose every field is `void` is `unsupported`, since it would be a struct of no member, which WGSL has no spelling for.
* **EMIT-118** An array is `array<T, N>` in WGSL and MSL, and in HLSL its element type with the lengths after the declared name, `float weights[3]`.
  A square literal is WGSL's constructor, and in HLSL and MSL a local assigned element by element, as a struct is (EMIT-55).
* **EMIT-230** In HLSL, a `let` array whose every element is a literal, or a vector or an array of them, is `static const` with an initializer: `static const float kernel[5] = {0.0625, ...};`.
  Each invocation filling a local of its own costs a store per element where an index into it is dynamic, which DXC's SPIR-V keeps.
* **EMIT-231** `T[N].filled(v)` (CHK-289) of at most 64 elements in all is an assignment per element at a constant index, and a larger one a loop per level.
  A loop's dynamic index keeps the array in memory wherever the target's compiler does not unroll it, as DXC's SPIR-V backend does not.
* **EMIT-119** Each member of a `@workgroup` binding is a variable of its own, minted `<binding>_<member>`: `groupshared` in HLSL and `var<workgroup>` in WGSL at file scope,
  and `threadgroup` at the top of the kernel in MSL, which has it nowhere else.
  It takes no group, so the groups after it in a list keep their numbers.
* **EMIT-120** An atomic is `atomic<u32>` in WGSL and `atomic_uint` in MSL, updated by `atomicAdd(&a, v)` and `atomic_fetch_add_explicit(&a, v, memory_order_relaxed)`.
  HLSL declares the plain integer, and its `Interlocked*` gives the value before through an out parameter, so a local declared ahead of the statement holds it.
  A load is `InterlockedOr` with 0, and a store `InterlockedExchange`, so that no plain access races an update.
* **EMIT-161** A compare-exchange is HLSL's `InterlockedCompareExchange(a, expected, desired, before)`, which is strong, for either form.
  The weak form fills `exchange_result[T]`, a struct every target declares as the program's own, from it with `exchanged` as `before == expected`.
  WGSL's `atomicCompareExchangeWeak` and MSL's `atomic_compare_exchange_weak_explicit` are weak, and the weak form is one call of it ([why](why/emitting.md#emit-161)).
  WGSL fills the struct from its result's `old_value` and `exchanged`, and MSL from its `bool` and the value it wrote back into `expected`.
  The strong form there is a loop over that call, which retries a failure that read `expected` and stops at any other.
  The atomic's place, `expected` and `desired` are each evaluated once, in that order, ahead of any loop.
  An `@atomic` image's texel is the same in MSL, over its texture's `atomic_compare_exchange_weak`, with the coordinate in place of the pointer.
* **EMIT-162** In a pixel stage, the strong form's loop keeps a helper invocation from spinning on what its atomics read, which is undefined ([why](why/emitting.md#emit-162)).
  MSL's loop tests `simd_is_helper_thread()` first, so a helper never enters it.
  HLSL's has no loop, and WGSL cannot tell a helper (EMIT-163).
  A compute and a ray-tracing stage have no helpers, so their loop has no such test.
* **EMIT-163** A pixel stage that reaches `compare_exchange_strong` needs `helper_lane_query`, which the check pass judges on every target as any feature (CHK-322).
  WGSL has no test for a helper invocation, so no loop it holds could keep one out, and EMIT-109 refuses the stage by naming the feature ([why](why/emitting.md#emit-163)).
  A weak compare-exchange is one call, which a helper leaves at once, and a compute stage has no helpers, so neither needs the feature.
* **EMIT-131** A barrier is the target's own execution barrier with one kind of memory, and MSL's one `threadgroup_barrier` names it by its `mem_flags`.
  `workgroup_barrier` is `GroupMemoryBarrierWithGroupSync` in HLSL, `workgroupBarrier` in WGSL and `mem_threadgroup` in MSL.
  `storage_barrier` is `DeviceMemoryBarrierWithGroupSync`, `storageBarrier` and `mem_device`.
  `texture_barrier` is `DeviceMemoryBarrierWithGroupSync`, `textureBarrier` and `mem_texture`.
* **EMIT-121** A binding array is its element's declaration with the length after the name, at its first slot, and the resources after it start `count` slots later.
  HLSL wraps an index marked `nonuniform` in `NonUniformResourceIndex`, which DXC carries into SPIR-V as `NonUniform`.
  MSL needs no mark, and every target writes an index marked `uniform` as the plain index (CHK-400).

| SGL | HLSL | WGSL | MSL |
|---|---|---|---|
| `float` | `float` | `f32` | `float` |
| `float3`, `vec3`, `pos3` | `float3` | `vec3f` | `float3` |
| `float4`, `hpos4` | `float4` | `vec4f` | `float4` |
| `mat4` | `float4x4` | `mat4x4f` | `float4x4` |
| `mat3` | `float3x3` | `mat3x3f` | `float3x3` |
| `int` | `int` | `i32` | `int` |
| `bool` | `bool` | `bool` | `bool` |
| `half`, `half3` | `float16_t`, `float16_t3` | `f16`, `vec3h` | `half`, `half3` |
| `short`, `ushort` | `int16_t`, `uint16_t` | none: WGSL lacks `shader_int16` | `short`, `ushort` |

* **EMIT-140** HLSL writes a 16-bit float as `float16_t` and never as `half`, which without `-enable-16bit-types` silently means a 32-bit float (EMIT-4).
  A literal of a 16-bit type is a construction of its type around it on every target, `float16_t(0.5)`, `f16(0.5)` and `half(0.5)`.
  MSL's bare `0.5` is a 32-bit float, and would widen the expression it stands in.
* **EMIT-190** HLSL writes a 64-bit integer as `int64_t` and `uint64_t` and a double as `double`, MSL as `long` and `ulong`.
  A 64-bit literal carries its width's suffix, `5LL` and `5ULL` in HLSL and `5L` and `5UL` in MSL, so no target reads it as 32 bits; the most negative long is `(-9223372036854775807LL - 1LL)`.
  A double literal is suffixed `L` in HLSL, whose bare `0.1` is a float rounded to 24 bits.
  A shift of a 64-bit value masks a count that is no literal to its low six bits, which HLSL and MSL leave undefined past 63.
* **EMIT-191** A constant block's array of one value per row (EMIT-172) is one of two-vectors for a 64-bit scalar, `int64_t2` in HLSL, since a 16-byte row holds two.
* **EMIT-192** `msl` refuses an entry point that needs `shader_f64`, `shader_int64_atomics` or `shader_shared_int64_atomics` as `target-lacks-feature`, as EMIT-109 says.
  `shader_int64_min_max_atomics` alone it writes (EMIT-218).
  MSL has no double, and its 64-bit atomics are a ulong's min and max alone.
* **EMIT-141** WGSL enables what its text uses ahead of every declaration: `enable f16;` where it names a 16-bit float, and `enable subgroups;` where it holds a subgroup operation or stage input.

## Enums

* **EMIT-76** An enum is one named constant per case, minted as `<enum>_<case>`, of the target's `int`, and the constants stand in front of the structs.
* **EMIT-108** A `@builtin` enum is none of that: it is written as its record spells it, and a case of `bool` is the literal `false` or `true`.
* **EMIT-77** An entry point writes the whole constant set of every enum it mentions, in declaration order ([why](why/emitting.md#emit-77)).
* **EMIT-81** An enum member of an edge struct or of an `@inline` binding is `unsupported`, as `int` and `bool` are by EMIT-33 and EMIT-39.

```hlsl
static const int light_kind_point = 0;
static const int light_kind_spot = 1;
static const int light_kind_sun = 2;
```

```wgsl
const light_kind_point: i32 = 0;
const light_kind_spot: i32 = 1;
const light_kind_sun: i32 = 2;
```

## Addresses

* **EMIT-24** The struct of an entry point's parameter and the struct of its result are its **edge structs**.
* **EMIT-25** What an edge struct is comes from where it stands in the signature, by the table below.
* **EMIT-26** Member order is the address: the **location** of a member is its position among the members that carry no `@position`.
* **EMIT-27** A member with `@position` is `SV_Position` in HLSL and `@builtin(position)` in WGSL, and it takes no location.
* **EMIT-290** A `@clip_distances` field (CHK-571) is the target's clip distances, in lane order ([why](why/emitting.md#emit-290)).
  It is written alike on each of CHK-571's stages: a vertex or a domain stage's output, each vertex a geometry stage appends, and each vertex a mesh stage writes.
  HLSL writes it a lane at a time, `float planes_0 : SV_ClipDistance0` to `SV_ClipDistanceN-1`.
  DXC packs those into the rows a `float4` and the rest take, and concatenates them into one `ClipDistance` array for vulkan.
  A native route declares what that text compiles to: on DXIL a signature element of the system value `ClipDistance` per lane, packed as EMIT-235 packs a system value.
  As DXC packs them, the lanes share a row with lanes alone, whatever ordinary member leaves room in a row before them.
  On SPIR-V it is one `Output` variable of `float[N]` decorated `BuiltIn ClipDistance`, with the capability `ClipDistance`.
  A mesh stage's is that array per vertex, `float[N][V]` for `V` vertices, and a lane written is `[vertex][lane]`.
  MSL writes the field `float planes [[clip_distance]] [N];`, filled a lane at a time, in a mesh stage's vertex too.
  WGSL writes `@builtin(clip_distances) planes: array<f32, N>` behind `enable clip_distances;`.
* **EMIT-310** An `@invariant` position (CHK-581) is written so that no target reorders or contracts what it is computed from.
  HLSL writes the member `precise float4 position : SV_Position`, and DXC keeps every operation that reaches it exact, in DXIL and in SPIR-V alike.
  WGSL writes `@builtin(position) @invariant`, and MSL `[[position, invariant]]`.
  MSL's holds only where the library is compiled preserving invariance: `-fpreserve-invariance`, or `MTLCompileOptions::preserveInvariance`.
  sg's metal backend and the MSL compiler always ask for it, which constrains nothing an `[[invariant]]` does not mark.
  A native route raises every operation the position is computed from to the `precise` guarantee (CHK-435) before any pass runs.
  So its DXIL carries no fast-math flag on them, and its SPIR-V marks them `NoContraction`.
  Native SPIR-V decorates the position's variable `Invariant` besides.
* **EMIT-28** A member of a vertex input at location i has the dx12 semantic of its name in upper case, `[[vk::location(i)]]` in vulkan, and `@location(i)` in WGSL.
  A name that ends in a digit gets a `_` after it, `uv1` -> `UV1_`, since HLSL reads a trailing number as the semantic's index.
  A semantic an earlier member of the struct took, ignoring case, gets a `_` after it until it is its own: `uv1` then `uv1_` is `UV1_` then `UV1__`.
  `sgl describe` states each member's semantic, which is what the host's input layout names the member by.
* **EMIT-29** A member of a stage link at location i has the generated semantic `SGLi`, `[[vk::location(i)]]` in vulkan, and `@location(i)` in WGSL.
* **EMIT-30** A member of a render target struct at location i is `SV_Targeti` in HLSL and `@location(i)` in WGSL.
* **EMIT-235** A DXIL signature is packed as DXC's default `-pack-prefix-stable` packs it, so a stage of SGL's own DXIL links against a stage DXC compiled from the same plan, in either direction.
  An element takes the first row, and the lowest free columns, that hold it, in declared order: a struct's members, then the stage inputs.
  A row holds one interpolation mode, and an ordinary element never follows a system one in it.
  A vertex input takes a row of its own, a render target the row of its index, and `SV_TessFactor` and `SV_InsideTessFactor` their fixed places.
* **EMIT-286** A pixel stage's inputs a mesh stage writes per primitive start on the row after every other input's, as the mesh spec says, where DXC's packer may share one.
  A mesh pipeline links its stages by semantic, so this departs from EMIT-235 without parting a link.
  AMD's D3D12 driver draws a shared row wrong.
  [dxc-pixel-signature-packs-primitive-into-vertex-row](../../../../../../docs/bugs-external/dxc-pixel-signature-packs-primitive-into-vertex-row/readme.md) reproduces it.
* **EMIT-31** A semantic is made from the name as the program writes it, whatever EMIT-18 made of the member.
* **EMIT-32** A vertex input member whose semantic would start with `SV_` is `system-value-semantic`.
* **EMIT-33** A member of an edge struct is of a builtin type whose record says it crosses an edge, which `mat4`, `int` and `bool` do not, or it is `unsupported`.
* **EMIT-34** `@position` anywhere but in a stage link, a second `@position`, and one struct as both edges are `unsupported`.
* **EMIT-91** `@per_instance` and `@stream` on a member of anything but a vertex input are `unsupported`.
* **EMIT-92** A vertex input member's **stream** is the name `@stream` gives it, else `per_instance` where it carries `@per_instance`, else `per_vertex`.
* **EMIT-93** The members of one stream agree on `@per_instance`, or the struct is `unsupported`.
* **EMIT-94** A stream changes nothing in the text: it is which buffer the host reads a member from, and a location stays the member's position ([why](why/emitting.md#emit-94)).
* **EMIT-95** The text of an entry point comes with the pair of every resource and constant buffer it declares, samplers included.
  The pair is the name it minted, and the host name CHK-171 gives ([why](why/emitting.md#emit-95)).
* **EMIT-268** An entry point's description and its compiled text name its **vertex input** ([why](why/emitting.md#emit-268)).
  That is a vertex entry point's stage struct, the `@vertex struct` it draws from (CHK-88, CHK-89).
  It is `vertex_input` on `described_entry_point`, on `emitted_source` and on each entry point `sgl describe` writes.
  It names the struct by its **host name**, which is how the description names every struct.
  That is `m.name` for a module's (CHK-348), whatever alias the program's `use` gave the module, and bare for the program's own.
  An instance of a generic struct is named as EMIT-179 names it, qualified by its template's module.
  So the program's own struct and a module's of the same bare name are never named alike, here, in EMIT-269's and EMIT-270's fields, or anywhere else the description names a struct.
  It is empty for a vertex entry point that takes no stage struct, which draws from no vertex buffer, and for every other stage.
  A polyfilled compile reports the entry point as written, not the form its polyfill made of it, and so do EMIT-269 and EMIT-270.
  Beside it, `vertex_attributes` states every attribute the struct hands the entry point, in location order, in the same places: what an input layout is built from.
  An attribute is a member, or a piece of a matrix or array member (EMIT-174), which takes the member's semantic at its own index and the member's location plus that index.
  Each states the member's bare `name`, and its `type` as SGL spells it, the piece's for a piece: `float4` for a column of a `mat4`.
  Each states its `semantic` (EMIT-28), `semantic_index` and `location`, its `format` where `@format` states one, its `stream` (EMIT-92), and whether it `is_per_instance`.
  A piece repeats its member's `format`, `stream` and rate.
  `stream` is never empty: without `@stream` it is `per_instance` or `per_vertex`, as EMIT-92 names the buffer.
  `sgl describe` writes `per_instance` for the rate, and leaves `format` out where it is empty.
  Like `vertex_input`, they describe the entry point as written, so a polyfilled vertex stage, whose form reads its vertices otherwise, reads none of them.
  They are the same on every target, and the entry point states them wherever the struct is declared: in the source, in a module it uses, dotted or not, or in another file of the module it joins.
  The struct itself is described once, in the description of the file that declares it, which is where a host generates its type from.
  Both are empty for a vertex entry point that takes no stage struct and for every other stage.
  A `pipeline` declaration's `vertex_input` is its vertex stage's.

| stage | parameter | result |
|---|---|---|
| `@vertex` | vertex input | stage link |
| `@tessellation_control` | an array of stage links, the patch | patch constants |
| `@tessellation_evaluation` | the patch, and the patch constants | stage link |
| `@geometry` | an array of stage links, and the stream's element as a stage link | none |
| `@pixel` | stage link | render targets |

* **EMIT-122** `msl` refuses a geometry and a tessellation entry point as `target-lacks-feature`, naming the stage's feature as EMIT-109 says.
  Metal has neither stage, and tessellates by a compute kernel instead.
* **EMIT-205** HLSL writes a mesh stage as `[outputtopology("triangle")]` and `[numthreads(x, y, z)]` over `void`.
  Its output `o` is two parameters, `out vertices T o_vertices[N]` and `out indices uint3 o_triangles[M]`.
  `set_counts` is `SetMeshOutputCounts`, and `vertex` and `triangle` are writes to those arrays.
  A mesh stage of `lines` is `[outputtopology("line")]` over `out indices uint2 o_lines[M]`, which `line` writes.
* **EMIT-207** HLSL writes a task stage as `[numthreads(x, y, z)]` over `void`, and declares `groupshared P sgl_payload` for its payload's struct `P`.
  `dispatch_mesh` stores its payload there and calls `DispatchMesh(x, y, z, sgl_payload)`, since HLSL hands a payload over from groupshared memory alone.
* **EMIT-208** A mesh stage's payload parameter is `in payload P p`.
* **EMIT-209** A mesh output's `F` is a third array, `out primitives F o_primitives[M]`, and `primitive` writes to it.
  `F`'s locations follow the vertex struct's, in the one space the pixel stage reads both from, and the pixel stage takes it as a parameter of its own.
  There its members are `nointerpolation`; for vulkan each also carries SPIR-V's `PerPrimitiveEXT`, as `[[vk::ext_decorate(5271)]]`.
  The entry point then declares `SPV_EXT_mesh_shader` and its `MeshShadingEXT` capability, which DXC leaves out of a pixel stage.
* **EMIT-206** MSL writes a mesh entry point as a `[[mesh]]` function of a `metal::mesh<V, F, N, M, topology>` output, F `void` where nothing is written per primitive.
  It writes a task entry point as an `[[object]]` function; WGSL refuses both by EMIT-109.
* **EMIT-261** WGSL refuses a pixel entry point that takes a mesh stage's per-primitive struct (CHK-489) as `target-lacks-feature`, naming `mesh_shader`.
* **EMIT-262** MSL states its entry point's math mode above its includes: `#pragma METAL fp math_mode(fast)` at `.fast`, and `#pragma METAL fp math_mode(safe)` at any stricter level (EMIT-185).
  At `.precise` a second line follows, `#pragma METAL fp contract(off)`: safe math alone still fuses a multiply into an add (EMIT-281).
  The Metal compiler takes the text's pragma over its own `-fmetal-math-mode` and `MTLCompileOptions::mathMode`, so a metallib and a source compile keep the same level whatever they were handed.
  A compile of any other MSL keeps the safe math sg and ssc::msl hand it.
  Only the pipeline of a polyfilled mesh stage hands it one there, and that pipeline's pixel stage is written in the form CHK-524 gives it, which takes no such struct.
  Metal counts the primitives alone, so `set_counts` is `set_primitive_count` of its second argument, and `triangle` and `line` set one index per corner.
  The object stage writes its payload and its grid of mesh workgroups from its first invocation, and a pixel stage's per-primitive struct arrives in one `[[stage_in]]` beside the link.
* **EMIT-123** HLSL writes the stages as dx12 and vulkan both take them:
  * a geometry stage is `[maxvertexcount(N)]` over `void`, taking `triangle T tri[3]` and last `inout TriangleStream<T>`, and `emit` and `end_strip` are `Append` and `RestartStrip`;
  * a control stage is a passthrough hull function that returns `patch[point_index]`, named by its `domain`, `partitioning`, `outputtopology`, `outputcontrolpoints` and `patchconstantfunc`;
  * the SGL body is that patch-constant function, `<name>_patch`, taking the `InputPatch`;
  * a stated `max_factor` (CHK-304) is `[maxtessfactor(N)]`, and every return of the body caps each factor at it;
  * an evaluation stage is `[domain(…)]` over the function, taking the `const OutputPatch`, the patch constants, and `SV_DomainLocation`;
  * in patch constants, `@edge_factors` is `SV_TessFactor` and `@inside_factors` `SV_InsideTessFactor`;
  * the other members of patch constants take the locations after those the control point's members and pieces take, so vulkan's two never collide.
* **EMIT-134** A control stage's `.counter_clockwise` is HLSL's `triangle_cw` and `.clockwise` its `triangle_ccw`.
  HLSL names the winding in its domain's own orientation, which mirrors the patch the domain location weighs (CHK-304).

```hlsl
struct pixel_input
{
    float4 position : SV_Position;
    [[vk::location(0)]] float3 normal : SGL0;
    [[vk::location(1)]] float3 color : SGL1;
};
```

## Bindings

* **EMIT-35** The bindings an emitter writes are the ones the entry point's binding list names.
* **EMIT-36** An `@inline binding` is a struct of its members and one global of that struct, which has the binding's name.
* **EMIT-37** The global is where `sg` expects inline constants, by the table below.
* **EMIT-38** A second `@inline` binding is `unsupported`, and so is one a group of the list follows.
  `@workgroup` memory is bound by no host, so it may stand on either side of it.
* **EMIT-39** A plain member of a binding, and a buffer's element, is a value that can stand in GPU memory, or it is `unsupported`.
  That is a builtin whose record has a size there, or a struct of such values; `bool` has no size, and the detail names `bool32`, which has one.
* **EMIT-40** Every value in GPU memory is placed by [the layout rules](#layout), and `hlsl-vulkan` states each offset as `[[vk::offset]]` ([why](why/emitting.md#emit-40)).
* **EMIT-41** Retired: every target is made to follow the layout rules (EMIT-112), so no offset differs between them, and `layout-mismatch` is reported by nothing.

| target | the global |
|---|---|
| `hlsl-dx12` | `ConstantBuffer<T> name : register(b0, space9);` |
| `hlsl-vulkan` | `[[vk::push_constant]] ConstantBuffer<T> name;` |
| `wgsl` | `@group(3) @binding(0) var<uniform> name: T;` |
| `msl` | no global: the parameter `constant T& name [[buffer(4)]]` (EMIT-58) |

A binding that is not `@inline` is a group.

* **EMIT-82** A group's number is its position in the entry point's binding list, the `@inline` binding skipped.
* **EMIT-83** A group's plain members are a struct of their own and one constant buffer of it, named after the binding, at slot 0.
* **EMIT-84** A group's plain members are placed by EMIT-39 and EMIT-40, as the members of an `@inline` binding are.
* **EMIT-85** A buffer member is one global whose name is minted from `<binding>_<member>`, and a group's constant buffer is named after the binding, as any declaration is.
  A second binding of that name in the list, another module's, is minted a name of its own, `frame_1`.
* **EMIT-86** HLSL writes each declaration of a group at file scope, under the name EMIT-85 minted for it, and each carries its address by EMIT-104 ([why](why/emitting.md#emit-86)).
* **EMIT-87** The struct of a group's constant buffer stands ahead of the group's declarations ([why](why/emitting.md#emit-87)).
  `hlsl-vulkan` states every member's offset on it, as EMIT-40 says.
* **EMIT-88** WGSL writes each resource of a group as `@group(N) @binding(slot)`: the constant buffer as `var<uniform>`, a buffer as a `var<storage>` array, `read` or `read_write`.
* **EMIT-89** MSL writes a group as an argument buffer: a struct minted from `<binding>_arguments`, whose member `[[id(n)]]` is slot n of the group.
  The entry point takes it as `constant T& <binding>_group [[buffer(N)]]` for group N, and [bindings.md](../bindings.md#how-a-group-reaches-sg) shows one.
  The constant block is a pointer at slot 0, and a binding array is a C array over as many ids as it has elements.
  The body reads each resource and the block through a local the top of the function binds under the name EMIT-85 minted, so it reads as the other targets' does.
* **EMIT-90** A group's resources — buffers, textures, images and samplers — take the slots after its constant buffer, in declaration order, from 1, or from 0 when it has no plain member.
  A `constants[T]` (CHK-539) takes its slot among them in the same order.
* **EMIT-274** A `constants[T]` is a constant buffer of its own: a struct minted from `<binding>_<member>_data` whose one member is the `T`, and a block of it minted from `<binding>_<member>`.
  Every target declares it as it declares the block of a group's plain members, at its own slot.
  That is HLSL's `ConstantBuffer`, WGSL's `var<uniform>` and a `constant` pointer of MSL's argument buffer.
  SGL's own SPIR-V writes a `Uniform` variable of a `Block` struct, and its own DXIL a CBV.
  So a read of `binding.m.f` is `<binding>_<member>.m.f`, and a read of the whole is `<binding>_<member>.m`.
  `T` stands at offset 0, so the buffer the host binds is `T`'s bytes, and MSL's argument buffer lists the slots in slot order.
  A `T` whose size is no whole number of 16-byte rows is `unsupported`, and the detail names the size to pad it to: sg binds a constant buffer in rows, and the host's view of `T` is `T` itself.
* **EMIT-97** A texture, an image and a sampler member are each one global minted as a buffer's is, by EMIT-85, and each has its target's own type by the table below.
* **EMIT-98** `hlsl-vulkan` states an image's format as `[[vk::image_format]]`, in DXC's spelling, which DXC makes a typed image of.
  `hlsl-dx12` states none, since dx12 takes the format from the view, and neither does `bgra8_unorm` on vulkan, which SPIR-V has no name for.
  SGL's own SPIR-V writes that one's format `Unknown`, with `StorageImageWriteWithoutFormat` where the entry point stores to it and `StorageImageReadWithoutFormat` where it reads it.
  Its own DXIL writes it as it writes any other float format, a UAV of `F32`.
* **EMIT-280** HLSL's texel of a 16-bit normalized image says its normalization, `RWTexture2D<unorm float2>` and `RWTexture2D<snorm float4>`, on both HLSL targets ([why](why/emitting.md#emit-280)).
  SGL's own DXIL states the view's component type as DXC does of that text, `UNormF32` or `SNormF32`, and its own SPIR-V names the format as `[[vk::image_format]]` does.
  Every other format's texel is its plain type.
* **EMIT-99** A static sampler of a group is its `SamplerState`, or `SamplerComparisonState` where it has a `compare`, with its address and nothing else.
  Its settings reach the layout from `sgl describe`, never from the text, so every target writes it as it writes a sampler the host binds.
* **EMIT-100** WGSL and MSL write a 1D texture or image as a 2D one and a 1D array as a 2D array, since sg's webgpu and metal backends create every 1D texture that way (the bindings file, "Shapes").
* **EMIT-101** A call of a builtin that gives nothing is a statement as it stands, with no `_ =` in WGSL.
* **EMIT-102** A builtin a target cannot write as one expression declares a helper function ahead of the entry point, once per text, and the call names it.
  HLSL's `GetDimensions` writes through out parameters, so `size` is an overload of `sgl_size` per texture type the entry point passes.
* **EMIT-273** A level-of-detail query (CHK-535) is each target's own call, and WebGPU's is a helper EMIT-102 declares.

| SGL | HLSL | MSL | WGSL | SPIR-V, DXIL |
|---|---|---|---|---|
| `t.lod(uv, smp)` | `t.CalculateLevelOfDetail(smp, uv)` | `t.calculate_clamped_lod(smp, uv)` | `sgl_lod_2d(t, uv)` | `OpImageQueryLod`'s x, `calculateLOD` clamped |
| `t.lod_unclamped(uv, smp)` | `t.CalculateLevelOfDetailUnclamped(smp, uv)` | `t.calculate_unclamped_lod(smp, uv)` | `sgl_lod_unclamped_2d(t, uv)` | `OpImageQueryLod`'s y, `calculateLOD` unclamped |

  An array's helper is `sgl_lod_2d_array` or `sgl_lod_unclamped_2d_array`, since WGSL has no overloads, and no target takes the layer.
  The helper takes no sampler: it is `0.5 * log2(max(dot(dx, dx), dot(dy, dy)))`, `dx` and `dy` being `dpdx(uv)` and `dpdy(uv)` times the size of level 0.
  `lod`'s clamps that to `0.0` and `textureNumLevels(t) - 1`.
* **EMIT-103** WGSL text that takes a derivative opens with `diagnostic(off, derivative_uniformity);`, and text that enables `subgroups` with `diagnostic(off, subgroup_uniformity);`.
  The check pass has judged both already, by rules that reconverge after a loop where Tint's do not (CHK-284), so Tint's verdict would only refuse what the pass accepted.
  A barrier has no such switch in WGSL, which is why the pass judges a barrier by WGSL's rules.
* **EMIT-104** A resource at slot i of group N is `register(<class>i, spaceN)` in `hlsl-dx12` and `[[vk::binding(i, N)]]` in `hlsl-vulkan`, which is the address sg's backends give that slot.
  The class is `b` for the constant buffer, `u` for an image and a `mut` buffer, `s` for a sampler, and `t` for every other resource.
* **EMIT-105** An entry point that lists more than three groups is `too-many-groups` on every target, since sg binds three besides the inline constants.
  Only the entry point's list counts: a function that is no entry point takes the groups its caller hands it, which are no addresses of their own.
* **EMIT-133** A file-scope sampler the entry point's code reaches is one global named as the sampler is, and one the code does not reach is not declared.
  Its index i is its position among every file-scope sampler the program and the modules it reaches declare ([why](why/emitting.md#emit-133)).
  The modules stand in the order of its callable section's (CHK-562), each module's samplers in declaration order, so the program's own come last.
  How the program is checked, and the modules of the library it does not reach, change no index.
  So every entry point and every stage states the same one, and a module's is described to the host beside the program's, by its qualified name.
  Under a link, the group's numbering ([LINK-6](linking.md#the-numbering)) replaces the program's.
  It stands where sg binds a pipeline layout's static sampler of index i: `register(s<i>, space10)` in `hlsl-dx12`, and `[[vk::binding(i + 1, 3)]]` in `hlsl-vulkan`.
  WGSL writes it as `@group(3) @binding(i + 1)`, since binding 0 of sg's own group is the inline constants', and MSL as the entry point's parameter `sampler name [[sampler(i)]]`.
  A ray-tracing stage's is a `constexpr sampler` of its settings in MSL instead, since a visible or an intersection function has no sampler slot to read.
  A `mip_lod_bias` other than 0 is `unsupported` there, since a `constexpr sampler` has no bias.
  Its type is EMIT-99's, and its settings reach the layout from `sgl describe` as a group's static sampler's do.
  An entry point that reaches one of index 16 or more is `too-many-samplers` on every target, since Metal's argument table and WebGPU's default `maxSamplersPerShaderStage` hold 16.
  Every sampler placed before it counts toward that index, reached or not, so the limit is on the program and not on what one stage uses.
  So a library file holding more than 16 samplers splits into several, or whatever reaches its seventeenth is refused.

| SGL | HLSL | WGSL | MSL |
|---|---|---|---|
| `texture_2d[float4]` | `Texture2D<float4>` | `texture_2d<f32>` | `texture2d<float>` |
| `texture_2d_depth` | `Texture2D<float>` | `texture_depth_2d` | `depth2d<float>` |
| `image_2d[.rgba8_unorm]` | `RWTexture2D<float4>` | `texture_storage_2d<rgba8unorm, read>` | `texture2d<float, access::read>` |
| `out image_2d[.r32_float]` | `RWTexture2D<float>` | `texture_storage_2d<r32float, write>` | `texture2d<float, access::write>` |
| `out image_2d[.rg16_unorm]` | `RWTexture2D<unorm float2>` | `texture_storage_2d<rg16unorm, write>` | `texture2d<float, access::write>` |
| `sampler`, `comparison_sampler` | `SamplerState`, `SamplerComparisonState` | `sampler`, `sampler_comparison` | `sampler`, `sampler` |

The other shapes follow the same pattern: HLSL's `Texture2DArray`, `TextureCube`, `Texture2DMS`, and WGSL's `texture_2d_array`, `texture_cube`, `texture_multisampled_2d`.
MSL's are `texture2d_array`, `texturecube` and `texture2d_ms`.
MSL's texture takes the scalar it holds rather than the vector, and a buffer is `device T*`, `const` where the shader only reads it.
An image's HLSL element is the texel of its format, one to four wide, and a load gives that; WGSL always loads and stores four channels, so its writer narrows a load and pads a store.

```sgl
binding affine:
    scale: float
    bias: float
    values: mut buffer[float]

@compute(64) fun affine_map(@thread_id id: int3){affine}:
    affine.values[id.x] = affine.values[id.x] * affine.scale + affine.bias
```

* **EMIT-155** `bytes` is `ByteAddressBuffer` in HLSL and `RWByteAddressBuffer` where it is `mut`, a `var<storage>` array of `u32` in WGSL, and a `device uint*` in MSL.
  A call is HLSL's `Load`, `Load2` to `Load4` and `Store` to `Store4`, and elsewhere words of the array at the offset over 4, the index of several bound once.

## Matrices

* **EMIT-42** A matrix is column-major, and a vector stands to its right.
* **EMIT-43** HLSL states the order of every matrix it declares, and writes a product `mul(a, b)` ([why](why/emitting.md#emit-43)).
  WGSL writes `a * b`, for a matrix times a vector and for a matrix times a matrix.
  A `mat2`, `mat3` and `mat4` are `column_major`, in whatever HLSL type holds them (EMIT-168, EMIT-175), and an `affine3` is `row_major float3x4` (EMIT-259).
  That holds of a struct's member, packed or not and in memory or not, a memory form's field, a local, and a variable of workgroup memory.
  So the text means the same under DXC's `-Zpr` and `-Zpc` and any `#pragma pack_matrix` (EMIT-4).
  A helper's parameter is a value no memory holds, and is written without one.
* **EMIT-44** `transform_position(m, p)` is the product of `m` and the four-vector `(p, 1.0)`.
* **EMIT-45** `transform_direction(m, v)` is the `xyz` of the product of `m` and `(v, 0.0)`.
* **EMIT-166** `m * h` of a `mat4` and an `hpos4` is their product, an `hpos4`, so a chain of projective matrices keeps the type a position took on its first.
* **EMIT-156** `mat4(c0, c1, c2, c3)` is the matrix of those columns: WGSL's and MSL's constructor of columns, and HLSL's constructor of rows under a `transpose`.
* **EMIT-160** `mat3(c0, c1, c2)` is `transpose(float3x3(c0, c1, c2))` in HLSL, whose constructor takes rows, and the target's own constructor of three columns in WGSL and MSL.
  A product of a `mat3` is written as EMIT-43 writes a `mat4`'s, and no memory holds one, so no declaration of a block or a buffer names it (CHK-397).

## The text

* **EMIT-46** The text is meant to be read: real names, one statement per line, four spaces per level ([why](why/emitting.md#emit-46)).
* **EMIT-47** The text starts with a comment that names the stage, the entry point and the target.
* **EMIT-48** An immutable local is a named constant: `const T name = value;` in HLSL and `let name: T = value;` in WGSL.
* **EMIT-311** A local declared with no value that must read as a zero of its type, LEGAL-68's, and one of a struct with padding fields (EMIT-112), is declared zeroed.
  HLSL writes `T name = (T)0;`, MSL `T name = {};`, which value-initializes a scalar, a vector, a struct and an array alike, and WGSL `var name: T;`, which WGSL zeroes.
* **EMIT-180** An inlined call's argument is bound to a local unless it is a literal or an immutable local, and that local is written into its one read where the body reads it once.
  Only where the read stands outside every loop, and the argument is stable: literals, immutable locals and pure operations over them, which nothing the body writes can change.
  So `max(v, 0.0)` of a generic reads as the vector call it inlines to, `max(a * b, float3(0.0))`, rather than binding `a * b` first.
* **EMIT-49** A float literal is the shortest decimal text that reads back as its value, always with a decimal point, and without a suffix.
  A `float`'s reads back as that float also where a target reads it as a double first, as HLSL's literal and WGSL's abstract float are.
* **EMIT-50** A literal is finite, since CHK-312 refuses a constant that arithmetic makes non-finite, and a non-finite value is a named constant, which EMIT-287 writes.
* **EMIT-287** A non-finite constant (CHK-563) is written through its bits on every target, at each use, a module `const` holding one included ([why](why/emitting.md#emit-287)).
  HLSL writes `asfloat(0x7fc00000u)`, `asfloat16(uint16_t(0x7e00u))` and `asdouble(0x00000000u, 0x7ff80000u)`, and MSL `as_type<float>(0x7fc00000u)` and `as_type<half>(ushort(0x7e00))`.
  WGSL calls a helper EMIT-102 declares once per bit pattern, which holds the bits in a `let` and returns their `bitcast`, `bitcast<f32>(bits)` or a half's `bitcast<vec2<f16>>(bits).x`.
  SGL's own DXIL and SPIR-V write a constant of the bits, which both take in any pattern.
* **EMIT-51** An `@operator` builtin is its operator: `+`, `-`, `*`, `/`, `%`, the six comparisons, and the prefix `-`; the products of a matrix are EMIT-43.
  Parentheses follow the tree, and an operand of equal precedence on the right keeps them.
* **EMIT-125** An operand of `&`, `|`, `^`, `<<` or `>>` is parenthesized unless it is a name, a call, a literal or a prefix expression, since WGSL takes nothing else there.
  The operation itself is parenthesized wherever it is embedded.
  WGSL writes an `int` count as `u32(count)`, and MSL masks the count, `x << (count & 31)`, since a count past 31 is undefined there.
* **EMIT-297** HLSL writes `a and b` as `and(a, b)` and `a or b` as `or(a, b)` where `b` is **pure**, and as `a && b` and `a || b` otherwise ([why](why/emitting.md#emit-297)).
  `b` is pure where evaluating it whether or not `a` decides cannot be told from EVAL-18's skipping it.
  Every node of it is a value, no resource; it is a literal, a local, a member of a constant block, or a member access, a construction, a `not`, an `and`, an `or` or a builtin call over pure operands.
  The call has no effect, and it has a value for every argument: no EVAL-84 or EVAL-87 builtin, no conversion that may have none, no load of `bytes`.
  It takes no derivative and asks nothing of the invocations beside it: no subgroup or quad operation, no uniform load, nothing that differs between invocations, no texture call.
  An element of an array or a buffer at any index is not pure (EVAL-90), nor is a read of workgroup memory, which another invocation writes.
  So `selected and s.mode > 0` of a struct `s` copied out of a constant block is `and(selected, s.mode > 0)`, and `d != 0 and 100 / d > 1` stays `d != 0 && 100 / d > 1`.
  `and` and `or` are HLSL 2021's, DXC's default language version: the text fails to compile under an older one, as EMIT-4 allows, and never means something else.
  They take SGL's `bool` operands (CHK-116); a vector's comparison reaches them through `any` or `all`.
  WGSL, MSL and both native routes write the short circuit as they did.
* **EMIT-302** A workaround for a DXC bug, to retire once DXC writes such a loop in DXIL's types ([why](why/emitting.md#emit-302)).
  The bug's entry is [dxc-loop-sum-closed-form-emits-i33](../../../../../../docs/bugs-external/dxc-loop-sum-closed-form-emits-i33/readme.md).
  HLSL for dx12 writes `x = min(x ± e, T(largest))` for an assignment, inside a loop, that adds `e` to a scalar integer local `x` or subtracts it.
  It does so only where `e` is a polynomial the loop changes: literals and locals combined by `+`, `-`, `*`, `<<` and `as` alone.
  One of those locals must be one that the body of some loop around the assignment writes or declares, a `for`'s index included.
  `T` is `x`'s type and `largest` that type's largest value, so the `min` changes no value.
  So `total += i` in a loop over `i` is `total = min(total + i, int(2147483647));`, while `total += 5`, `total += data[i]`, `total += i & 3` and `total += abs(i)` stay as they are.
  A vector, a float, an assignment outside every loop and any other operation are written as they were.
  HLSL for vulkan, WGSL, MSL and both native routes write the sum as it is.
* **EMIT-308** A workaround for a DXC bug, to retire once DXC stores a `const row_major` local as its rows.
  The bug's entry is [dxc-const-row-major-local-stored-transposed](../../../../../../docs/bugs-external/dxc-const-row-major-local-stored-transposed/readme.md).
  HLSL declares a local `affine3`, the one `row_major` type (EMIT-43), without `const`, however SGL declared it.
  Every other local keeps its `const`.
* **EMIT-126** A maths builtin is the target's function of its name, with these exceptions.
  `inverse_sqrt` is `rsqrt` in HLSL and MSL and `inverseSqrt` in WGSL; `fract` is `frac` in HLSL; `round` is `rint` in MSL, whose `round` is ties-away.
  `ddx` and `ddy` are coarse (EVAL-144): `ddx_coarse` and `ddy_coarse` in HLSL and `dpdxCoarse` and `dpdyCoarse` in WGSL, since the plain names leave coarse or fine to the implementation.
  `fwidth` is `sgl_fwidth_coarse`, a helper over those, in HLSL and `fwidthCoarse` in WGSL; `ddx_fine` and `ddy_fine` are `ddx_fine` and `ddy_fine` in HLSL and `dpdxFine` and `dpdyFine` in WGSL.
  MSL has neither spelling, and its `dfdx` and `dfdy` are coarse or fine as Apple's backend picks, so MSL builds every derivative from the quad's lanes in helpers, at every `@float` level.
  `sgl_ddx_coarse(x)` is `quad_shuffle(x, 1) - quad_shuffle(x, 0)` and `sgl_ddy_coarse(x)` lanes 2 and 0, since a quad's lane holds its column in bit 0 and its row in bit 1.
  `sgl_ddx_fine` and `sgl_ddy_fine` take the pixel's own row or column, its lane the count of lanes before it, `quad_prefix_exclusive_sum(1u)`, which holds since a derivative has all four active.
  `fwidth` is `sgl_fwidth_coarse` over the coarse two.
  HLSL's `sign`, `countbits`, `firstbithigh` and `firstbitlow` give an int or a uint whatever they take, so the writer converts back, and `reversebits` of an int goes through a uint.
  `is_nan` and `is_inf` are a test of the float's bits on every target: `(bits & 0x7fffffff)` above `0x7f800000` is a NaN, and equal to it an infinity.
  No target may be handed the value, since a test of it could fold to false where a test of its bits cannot.
  Vulkan may assume neither arises unless a module declares `SignedZeroInfNanPreserve`, which DXC's SPIR-V does not; and WGSL may assume it outright.
  Metal's own default is fast math, so sg and `ssc::msl` compile MSL in its safe mode, which keeps both.
  A half is tested as the float it widens to, which keeps a NaN and an infinity exactly, since WGSL bitcasts no lone `f16`.
  WGSL writes a reinterpretation as `bitcast<T>`, MSL as `as_type<T>` and HLSL as `asuint`, `asint` or `asfloat`.
  MSL's `first_bit_*` and HLSL's packing functions are helpers the text declares (EMIT-102).
* **EMIT-294** `pow(x, y)` whose `y` is a constant exact integer `n` from 0 to 256, both included, is a chain of multiplications ([why](why/emitting.md#emit-294)).
  That holds on every target and both native routes, and none of them writes a `pow` for it.
  It holds however `y` is spelled: `3`, `3.0`, `1 + 2`, `0.5 + 2.5`, a `const`, or an argument an inlined call bound to a constant.
  A vector `y` qualifies where every lane is the same `n`, and its chain multiplies whole vectors.
  The chain squares and multiplies from the top bit of `n` down: `x * x`, `(x * x) * x`, each longer square bound to a `let`, so `n` below 256 takes at most 14 multiplications and 256 takes 8.
  `n` of 0 is 1 and `n` of 1 is `x`, whose operand is still evaluated once.
  Above 256, or for a `y` that is no such integer, which a target computes is unspecified, its own `pow` or a chain.
  The meaning does not change: a negative base, or a zero one to a power that is not positive, still has no value (EVAL-87), and a profile's guard tests it ahead of the chain (LEGAL-65).
* **EMIT-300** `pow(x, y)` of a constant `y` of `-n`, `n + 0.5` or `-(n + 0.5)` is EMIT-294's chain of `n` with a square root and a division ([why](why/emitting.md#emit-300)).
  `n` is an exact integer, 1 to 256 in `-n` and 0 to 256 in the other two, and a vector `y` qualifies as in EMIT-294.
  `-n` is `1 / chain(n)` at every level: the chain first, then one division.
  `0.5` is `sqrt(x)`, and `n + 0.5` above it is `chain(n) * sqrt(x)`.
  At `.ieee` each is that plus 0, `sqrt(x) + 0` and `chain(n) * sqrt(x) + 0`, so `pow(±0, n + 0.5)` is `+0` for every `n`; the other levels may give `-0`.
  `-0.5` is `rsqrt(x)` at `.fast` and `.specials`, and `1 / sqrt(x)` at `.precise` and `.ieee`.
  `-(n + 0.5)` above it is `(1 / chain(n)) * rsqrt(x)` at `.fast` and `.specials`, and `1 / (chain(n) * sqrt(x))` at `.precise` and `.ieee`.
  A division is marked as its level marks any: a native route lets `.fast` and `.specials` take an approximate reciprocal, and divides fully at `.precise` and `.ieee` (EMIT-281).
  Every route and the interpreter compute these operations, none of them a `pow`; any other `y`, `0.25` and `-257` among them, is as EMIT-294 leaves one above 256.
  The meaning does not change: a negative base, or a zero one to a power that is not positive, still has no value (EVAL-87).
* **EMIT-127** A stage input is a parameter of the target's entry point, handed over as the target's own type, and converted to SGL's where the body reads it.
  HLSL marks it with a semantic (`SV_VertexID`, `SV_DispatchThreadID`, …), WGSL with `@builtin(…)` and MSL with an attribute (`[[vertex_id]]`, …).
  One the body never reads stays a parameter, and has no line converting it.
  WGSL's `primitive_index` is an extension, which the text enables ahead of every declaration.
* **EMIT-128** HLSL counts a vertex and an instance from the draw's base, on dx12 and on vulkan through DXC alike, so the text adds where the draw started back.
  vulkan reads it as `[[vk::builtin("BaseVertex")]]` and `[[vk::builtin("BaseInstance")]]`, which every shader model has, and so does `@first_instance`.
  dx12 reads it as `SV_StartVertexLocation` and `SV_StartInstanceLocation`, Shader Model 6.8's, under the `native` fill of `draw_start`, the default (EMIT-265).
  Under its `root_constant` fill dx12 reads it from `sgl_draw_start`, a block of root constants at `register(b1, space9)`, on both routes, at Shader Model 6.6.
  The block holds the first vertex at byte 0 and the first instance at byte 4, each a `uint`, and EMIT-271 is how a host writes them.
  `@vertex_index` is `SV_VertexID` plus the first vertex, `@instance_index` `SV_InstanceID` plus the first instance, and `@first_instance` the first instance itself.
  The first vertex is what `SV_StartVertexLocation` would hold: a draw's first vertex, and an indexed draw's base vertex.
  A polyfill form under that fill is `unsupported`, naming the form and the fill, since sg draws one, indirectly too.
* **EMIT-129** A stage link's member carries its interpolation: HLSL's `nointerpolation`, `noperspective`, `centroid` and `sample`, and WGSL's `@interpolate(…)`.
  MSL names each combination as one attribute: `flat`, `centroid_perspective`, `center_no_perspective` and their like.
  The default, perspective at the centre, is written by none of them.
* **EMIT-130** A `@depth` member is `SV_Depth` in HLSL, `@builtin(frag_depth)` in WGSL and `[[depth(any)]]` in MSL.
  A `@sample_mask` member is `SV_Coverage`, `@builtin(sample_mask)` and `[[sample_mask]]`.
  The conservative forms are `SV_DepthGreaterEqual` / `SV_DepthLessEqual` and `[[depth(greater)]]` / `[[depth(less)]]`; WGSL has none, and drops the promise, which changes no result.
  On dx12 a pixel stage writing `.greater_equal` or `.less_equal` takes its `@position` as `noperspective centroid`, which DXIL requires of one.
* **EMIT-117** A `discard` is `discard;` in HLSL and WGSL, and `discard_fragment();` in MSL.
  HLSL's goes on as a helper rather than ending the function, so an entry point with a value whose path may end in one ends in `return (T)0;`, which only such a path reaches, past all its work.
* **EMIT-296** On dx12, an `if` with no `else` whose one effect is a `discard` discards on its condition with no branch, as DXC writes HLSL's `clip`.
  It does so where nothing costly may follow it ([why](why/emitting.md#emit-296)).
  Costly is what may run after the discard, on any path to the entry point's end: a texture's sample, load, gather or level-of-detail query, a read of a buffer's element or of `bytes`.
  So are an atomic, a ray query, a body in the target's own text, and a loop, the one around the discard included.
  A read of a binding's plain member, an element of a constant array among them, is not, nor a texture's size or counts, arithmetic, a derivative, a subgroup operation, or the stores of the result.
  A path goes on past another `discard`, since a lost pixel goes on as a helper.
  A loop whose body ends in a `break` or a `return` and holds no `continue` of its own runs at most once, and is no loop.
  Each such `if` is judged on its own, on the program its route writes: SGL's DXIL after the passes that move operations, and the text as written.
  SGL's DXIL writes `dx.op.discard(i32 82, i1 %c)` in place of the branch, where the arm holds nothing else but what a branch's flattening already runs on either path.
  A discard so written in an arm of another such `if` takes the `and` of both conditions, and one on a branch's false way the `not` of its condition.
  HLSL for dx12 writes an `if` whose one statement is a `discard` as `clip(c ? -1.0 : 1.0);`, which DXC writes as that same operation.
  An `if` with costly work after it, an arm with another effect, or an `if` whose `else` has work keeps its branch.
  So do SPIR-V, HLSL for vulkan, WGSL and MSL, which have one form of a discard: SPIR-V's demote takes no condition.
  The meaning is EMIT-117's either way: DXIL's discard of a condition is its discard of `true` behind a branch on it, and the invocation goes on as a helper after both.
* **EMIT-289** `@early_depth_test` (CHK-564) is `[earlydepthstencil]` in HLSL and `[[early_fragment_tests]]` on MSL's fragment function, and WGSL writes nothing (CHK-567).
  A native route states it as DXC compiles the attribute: the `ForceEarlyDepthStencil` shader flag on DXIL, and `OpExecutionMode EarlyFragmentTests` on SPIR-V.
* **EMIT-124** A float `%` LEGAL-75 leaves is `fmod(a, b)` in MSL, which has no `%` of floats, and `%` in HLSL and WGSL: the target's own remainder, which EVAL-83 licenses at `.fast` alone.
* **EMIT-309** A float `%` is written out at each float guarantee in one of four forms, on every target and both native routes alike ([why](why/emitting.md#emit-309)).
  `.fast` writes the textbook form, `a - b * trunc(a / b)`, each operation as its level marks any, so a target may fuse or approximate it.
  `.specials` writes it too, with two selects after: a zero result is `a * 0.0`, a zero of `a`'s sign, and an infinite `b` beside a finite `a` gives `a`.
  `.precise` writes the corrected quotient: with `x = |a|`, `y = |b|` and `q = trunc(x / y)`, `r` is `(x - hi) - lo`.
  Where `y` is past 2^64 both are first scaled by 2^-64, and `r` back by 2^64, so no step overflows.
  `hi + lo` is `q * y` exactly, Dekker's product of the two, each operand split at 4097.
  Where `r` is negative `q` is one less, and where `r` is `y` or more one more, and `r` is computed again from it.
  The result is `r` with `a`'s sign bit, or `a` itself where `x` is below `y`, an infinite `b` beside a finite `a` among them.
  It is exact where `|a / b|` is below 2^22 and no partial product is a denormal, as `.precise` marks every operation exact and uncontracted (EMIT-281).
  There a division of 2.5 ULP truncates to a quotient at most one away, which the one correction mends.
  `.ieee` writes what is exact for every pair: a NaN where EVAL-83 has one, and `a` where `|a|` is below `|b|`.
  Where `|b|` is at least 2^-102 and `|a / b|` below 2^22 it is `.precise`'s corrected quotient.
  Everywhere else it divides the mantissas in integers, the implicit bit of a normal's and none of a denormal's, 8 bits of the exponents' difference a step.
  What remains is built as a float, a denormal included, with `a`'s sign.
* **EMIT-263** A signed integer `%` is `a - (a / b) * b` wherever it becomes SPIR-V, since Vulkan leaves `OpSRem` undefined for a negative operand and defines `OpSDiv`.
  The native route writes those three operations, and HLSL for vulkan calls the helper `sgl_srem<T>`; every other target's `%` already means EVAL-83's remainder.
* **EMIT-52** Every other builtin function is a call of the target's function of that name, and `mix` is `lerp` in HLSL, with a scalar `t` or a vector one alike.
* **EMIT-53** A construction of a builtin type is a call of the target's type, on one line: `float3(x, y, z)`, `vec3f(x, y, z)`.
* **EMIT-157** Arguments of a vector's construction that are every field of one vector local, in order, are that local whole: `float4(..lit, 1.0)` is `float4(lit, 1.0)`.
* **EMIT-73** The operand of a prefix `-` that is no name, call or member stands in parentheses, so `-(-0.4)` never reads as a decrement.
* **EMIT-74** How a builtin is written is a field of its registry record: a call under a name per target, an infix or a prefix operator, or a writer of its own ([why](why/emitting.md#emit-74)).
  No emitter holds a list of builtins, and the size and alignment the layout rules and each target's own rule place a value by are fields of the type's record.
* **EMIT-75** A value that is evaluated and dropped is a statement of its own: `value;` in HLSL, `_ = value;` in WGSL, and `(void)(value);` in MSL ([why](why/emitting.md#emit-75)).
* **EMIT-54** A construction of a struct of the program is `name(a, b)` in WGSL.
* **EMIT-55** In HLSL it is a local that is declared and then assigned member by member; a returned one is minted from `result` ([why](why/emitting.md#emit-55)).
* **EMIT-68** Control flow is written by [the table of the core form](legalization.md#the-table), and a nested body is one level deeper.
* **EMIT-69** The C-like targets put a brace on a line of its own and a condition in parentheses; WGSL puts the brace behind the head and writes the condition bare.
* **EMIT-70** An `int` literal is its decimal text, and the one that does not fit behind a minus is `(-2147483647 - 1)`.
* **EMIT-158** An integer literal or `const` written in hex stays hex, in lowercase and without its `'` separators, since a bit pattern reads as one only there.
  A negative `int` is the exception and keeps its decimal text, as does a value an operator over literals folded to.
* **EMIT-71** A `while` whose condition builds a struct member by member is written as a loop that tests at its top, so the struct is built before every test.
  So is one whose condition calls a builtin the target writes as statements of its own, such as HLSL's atomics or the uniform load of EMIT-149 outside WGSL.
* **EMIT-78** A `switch` is the target's own, by the table of the core form, and a label is the constant of EMIT-76 where its value is a case and its decimal text otherwise.
* **EMIT-79** In the C-like targets the emitter ends each arm with `break;`, and writes none after a body that already exits.
  Each holds an arm in braces of its own, since C++ and DXC's HLSL refuse a label that jumps past a local's initialization.
* **EMIT-80** WGSL writes an arm's values as one comma list, and the C-like targets as one label per value.
* **EMIT-142** A swizzle of a prelude vector is the target's own, `v.zyx` on every target, since every prelude vector is a vector of every target ([why](why/emitting.md#emit-142)).
  A swizzle of a struct of the program is a construction of its vector, one member access per letter, with an operand that is no local bound to a temporary first, as CHK-103 binds one.
  A splat of a swizzle of a local is one member access of it per letter, so `float4(..v.xyz, 1.0)` binds no temporary.
* **EMIT-143** HLSL and MSL assign through a swizzle of a prelude vector as it stands, `v.xz = v.xz + d;`.
  WGSL assigns one component at a time, and so does every target through a swizzle of a struct of the program.
  The new value goes into a temporary first, which reads the old value and the right side once, and each component is stored from it.
* **EMIT-144** `==` and `!=` over two vectors are `all(a == b)` and `any(a != b)` on every target, and `equal` and `not_equal` are the targets' componentwise `==` and `!=`.
  An operator between a vector and its scalar, a one-value constructor, `any`, `all` and `fwidth` are each the target's own.
  HLSL's constructor takes every component, so its one-value constructor is a cast, `(float3)x`.
  Where a target takes no scalar beside a vector, the scalar is written as that vector: WGSL's `&`, `|`, `^` and shifts, and MSL's `fmod`.
* **EMIT-145** `select(cond, if_true, if_false)` is `select(cond, if_true, if_false)` in HLSL, and `select(if_false, if_true, cond)` in WGSL and MSL.
  MSL takes a `bool` condition beside scalars alone, so one beside vectors is spread, `select(f, t, bool3(c))`.
  Where that order would evaluate an argument with an effect ahead of one SGL evaluates first, the arguments are bound to locals in SGL's order.

In WGSL, `v.xz += d` over a `float4` local `v` and a `float2` `d` reads so:

```wgsl
let sgl_t: vec2f = v.xz + d;
v.x = sgl_t.x;
v.z = sgl_t.y;
```

```hlsl
pixel_input main_vs(cube_vertex v)
{
    pixel_input result;
    result.position = mul(constants.view_projection, float4(v.position, 1.0));
    result.normal = v.normal;
    result.color = v.color;
    return result;
}
```

```wgsl
@fragment
fn main_ps(p: pixel_input) -> target_ {
    let n: vec3f = normalize(p.normal);
    let key: f32 = saturate(dot(n, normalize(vec3f(0.45, 0.8, -0.4))));
    let fill: f32 = saturate(dot(n, normalize(vec3f(-0.7, 0.15, 0.6))));
    let lit: vec3f = p.color * (0.25 + 0.8 * key + 0.25 * fill);
    return target_(vec4f(lit.x, lit.y, lit.z, 1.0));
}
```

## SPIR-V

* **EMIT-232** Where a compile asks, `hlsl-vulkan` is written as a SPIR-V 1.6 module by SGL itself rather than as text for DXC: `text_request::native`, `sgl emit --target spirv`.
  The plan is the text's, so every name, address and layout the host reads is the same on either route.
  `require` makes an entry point with no lowering yet the error `unsupported`, naming what it holds, and `prefer` writes the text and says why in `emitted_source::native_gap`.
  Every stage lowers, and what does not yet is named by [feat-sgl-native-compute-gaps](../../issues/feat-sgl-native-compute-gaps.md); a target's own text never does.
  Float `!=` is unordered, a shift's count is masked to its width, and `and` and `or` branch where their right side could go wrong; nothing here widens what a program may do.
* **EMIT-233** A float operation at `precise` or `ieee` is decorated `NoContraction`, an entry point past `fast` states `SignedZeroInfNanPreserve` per float width, and one at `ieee` `DenormPreserve`.
  At `specials` an operation stays undecorated, since that level may contract and reassociate; DXC's `-Gis` cannot say so and decorates it too, which is stricter and allowed.
  The decoration is per operation in the layer, so a guarantee narrower than an entry point needs no change to the form.
* **EMIT-234** Where a compile asks, `hlsl-dx12` is written as a DXIL container by SGL itself: `text_request::native`, `sgl emit --target dxil`.
  It takes what EMIT-232 says of a plan, of `require` and `prefer`, and of what a program may do.
  The container states the shader model EMIT-264 gives.
  Its digest is DXBC's checksum of it, as a validator writes one when it signs, so D3D12 loads it although no validator ran.
  The retail bypass digest would load too, but every container would share it, and AMD's shader cache crashes a ray query on that.
  A `fast` float operation carries LLVM's fast flags, and one past it carries none, which is what `-Gis` writes; only a `fast` addition may reorder.
  `ieee` states `fp32-denorm-mode` on the entry point, as `-denorm preserve` does.
* **EMIT-236** A vertex or pixel entry point of a native route reads each element of its edge ahead of its body, and each `return` stores each output element.
  So a stage of either route links against a stage of the text route, in both directions.
  A pixel stage's `@position.w` on SPIR-V is the reciprocal of `FragCoord.w`, as `-fvk-use-dx-position-w` writes it.
  `@vertex_index` and `@instance_index` add the draw's base on DXIL alone (EMIT-128), since `VertexIndex` and `InstanceIndex` already hold it.
  DXIL reads that base through `startVertexLocation` and `startInstanceLocation` under the `native` fill, and as lanes 0 and 1 of row 0 of `sgl_draw_start` under the `root_constant` fill.
  A 64-bit link crosses as its words on DXIL (EMIT-196) and as itself on SPIR-V, and a pixel stage's second struct is what a mesh stage wrote per primitive (CHK-489), `PerPrimitiveEXT` on SPIR-V.
  A link of 16-bit numbers is `unsupported` so far.
* **EMIT-237** DXIL's `dx.viewIdState` and `PSV0` state that every declared input lane reaches every declared output lane.
  A table may say too much and never too little, and the validator takes this one.
  A signature's usage masks are read off the module's final operations, so a lane the passes dropped is no use.
  A stage that reads `@view_index` also states that every output lane depends on the view, which may say too much in the same way.
* **EMIT-238** A native route writes a pixel stage's surface as its target's own operations, and `discard` terminates on neither.
  It is `OpDemoteToHelperInvocation` and `dx.op.discard(true)`, and the invocation goes on as a helper, so a neighbour's derivatives stay whole.
  `ddx`, `ddy` and `fwidth` are `OpDPdxCoarse`, `OpDPdyCoarse` and `OpFwidthCoarse` under `DerivativeControl`, and on DXIL `derivCoarseX`, `derivCoarseY` and the sum of their absolute values.
  `ddx_fine` and `ddy_fine` are `OpDPdxFine` and `OpDPdyFine`, and `derivFineX` and `derivFineY`.
  `@depth` is `FragDepth` with `DepthReplacing`, plus `DepthGreater` or `DepthLess`, and DXIL's three depth elements.
  `@sample_mask` is SPIR-V's array of one on both sides of the stage, and on DXIL an output element with no row or `dx.op.coverage`.
  `@sample_index` stands in a signature with no row, and DXIL reads it with `dx.op.sampleIndex`; such an element is unallocated in `PSV0`.
  `@view_index` is `dx.op.viewID` and in no signature, and `@layer` from a vertex stage is `ShaderLayer` and DXIL's shader flag for it.
  Every built-in a pixel stage reads but `FragCoord` is `Flat` on SPIR-V.
  A sample's offset is EMIT-253's.
* **EMIT-239** A binding array is one global of an array of resources, an unbounded one of a runtime array, and an `access_chain` picks the element.
  On DXIL that element's handle is made where the chain stands, `createHandleFromBinding` over the array's whole range, since no handle exists ahead of its index.
  `nonuniform i` marks the chain and what reads through it.
  SPIR-V decorates the index, the chain, the load and the sampled image `NonUniform`, and DXIL sets `createHandleFromBinding`'s last argument.
* **EMIT-240** A geometry or tessellation entry point of a native route keeps the shape of the stage it stands for, so it links against the text route's in either direction.
  A parameter's array stays where the stage holds it: `tri[i]` reads that vertex's elements at `i`, whatever `i` is, and only the array read whole loads every vertex.
  `emit` stores the output elements and is `OpEmitVertex` or `dx.op.emitStream`; `end_strip` is `OpEndPrimitive` or `dx.op.cutStream`.
  A control stage's body is one function, EMIT-123's patch-constant function, and each writer generates the rest from the elements.
  On DXIL the entry point is the function that hands control point `outputControlPointID` on, and the patch-constant function is named in the entry's hull state.
  On SPIR-V the entry point hands point `InvocationId` on, then `OpControlBarrier`, then calls the body where that id is 0.
  A patch's elements are `Patch` on SPIR-V, `storePatchConstant` and `loadPatchConstant` on DXIL, read in an evaluation stage.
  `@edge_factors` and `@inside_factors` are one element per factor.
  SPIR-V holds them in `TessLevelOuter` of four and `TessLevelInner` of two, always that long, and DXIL states each array as one element of as many rows.
  `@domain_location` is `TessCoord`, three lanes on any domain, or `dx.op.domainLocation`, and `@primitive_id` outside a pixel stage is `dx.op.primitiveID`.
  `ISG1`, `OSG1` and `PSG1` list elements by register and then by the offset of the name, so a factor that declares first leads a link standing before it in its row.
  EMIT-237's table reaches across patch constants too: every input to every patch constant in a control stage, and every patch constant to every output in an evaluation stage.
* **EMIT-241** A native route has no `print` of its own: it lowers what LEGAL-70 wrote, so sg reads a binary's records as it reads a text's, and one pipeline may mix the routes.
  `DXIL` states `UAVs at every shader stage` wherever a vertex, geometry or tessellation stage declares a UAV.
* **EMIT-242** A mesh or task entry point of a native route writes what its text writes, in its target's own operations, so it links against the text route's in either direction.
  `set_counts` is `OpSetMeshOutputsEXT` or `dx.op.setMeshOutputCounts`.
  `vertex` and `primitive` store each element at their index, through `storeVertexOutput` and `storePrimitiveOutput` on DXIL and an access chain on SPIR-V.
  `triangle` and `line` are `dx.op.emitIndices`, a line's third index zero, or a store into `PrimitiveTriangleIndicesEXT` or `PrimitiveLineIndicesEXT`, an array no element holds.
  Per-primitive elements are `PerPrimitiveEXT` on SPIR-V, and stand in `PSG1` on DXIL, a part it holds only where it writes any.
  A task stage stores its payload whole in one global, and `dispatch_mesh` ends the stage on both targets: `OpEmitMeshTasksEXT`, or `dx.op.dispatchMesh` and a return.
  A mesh stage reads the payload through that place, so reading an element of an array copies no array.
  On SPIR-V the payload is `TaskPayloadWorkgroupEXT` of the struct itself, and a workgroup of more than one invocation has an `OpControlBarrier` ahead of the dispatch, as DXC writes.
  On DXIL it is a struct of the shape DXC gives it, whatever the route: a vector or a matrix is an array of scalars, a `bool` an `i32`, and each lies at its natural alignment with no 16-byte rule.
  So `float` then `float4` takes 20 bytes, the size the entry's metadata and `PSV0` both state, and a mesh stage reads it with `getMeshPayload`.
* **EMIT-243** An inline trace of a native route holds one query, which its target's text would hold, and reads it by the operations that text compiles to.
  On SPIR-V the query is an `OpVariable` of `Function` at the top of the body, however deep it begins.
  On DXIL it is one `dx.op.allocateRayQuery` where it begins, with the flags every trace of it states but `skip_procedural`, which EMIT-295 leaves to the trace.
  A read of a query gives a value and goes where nothing uses it, but it neither moves nor merges, since each is valid only in the state the query is in where it stands.
  A row of a hit's transform is taken from the whole transform, which SPIR-V hands over by column and DXIL by row and column.
  An `affine3` is a value of three rows, and GPU memory holds one as EMIT-259 writes it.
  A query of an entry point that states opacity micromaps is EMIT-184's.
  What is undefined on one way into a merge takes the other way's value, since DXIL's validator refuses `undef` in a `select`.
* **EMIT-288** A native route lowers `|` and `&` of `ray_flags` as an `int`'s `bit_or` and `bit_and`, whether their operands are constant or not ([why](why/emitting.md#emit-288)).
  It lowers `flags.has(f)` as `(flags & f) == f`.
  A trace hands its flags to the target as the value, a run-time operand on every target.
  Those are `dx.op.traceRay`'s and `OpTraceRayKHR`'s for a pipeline trace, and `rayQuery_TraceRayInline`'s and `OpRayQueryInitializeKHR`'s for an inline one.
  A query whose flags are no constant is allocated with none, as EMIT-159's template is `RAY_FLAG_NONE`: `dx.op.allocateRayQuery` with 0.
  What EMIT-184 says of such a query holds on both routes: on vulkan it states the micromap capability, and under dx12's `nvapi` fill it is `unsupported`.
* **EMIT-244** A ray-tracing stage of a native route is one entry point of its target's own, so a pipeline may take each stage from either route.
  A payload, a callable's parameter and a hit's attributes are each one variable of the stage, and a trace or a call copies into a variable of the caller's, one per type, and back.
  An any hit's decision ends the stage: `OpIgnoreIntersectionKHR` or `OpTerminateRayKHR`, `dx.op.ignoreHit` or `dx.op.acceptHitAndEndSearch`.
  An intersection stores what it reports, then `OpReportIntersectionKHR` or `dx.op.reportHit`, with hit kind 0.
  On SPIR-V what a stage reads of its launch, ray and hit is a `BuiltIn`, and on DXIL an operation of each.
  On DXIL a stage is a library of one export under its own name, its payload and attributes parameters by pointer.
  A resource there is an external handle a function loads, through `createHandleForLib`.
  The container holds `SFI0`, `RDAT` and `DXIL`, and `RDAT` states what the module implies, since the validator compares the two.
  An intersection fused with its any hit is metal's alone (EMIT-139), and `unsupported` here, and so is a closest hit of no payload on DXIL.
  A hit object and a reordering trace are EMIT-246's.
* **EMIT-304** A SPIR-V any hit loads its payload and stores it back as its body begins, whatever the body reads: a workaround for a driver defect rather than a lowering of choice.
  AMD's vulkan driver on its LLPC compiler ignores a hit an any hit accepts where the any hit never touches its payload and another of the pipeline's payloads is larger.
  The ray then counts as a miss, so an occlusion ray reports nothing in the way.
  The load and the store are DXC's own shape for every any hit, and run right there.
  [amd-vulkan-any-hit-untouched-small-payload-ignores-hit](../../../../../../docs/bugs-external/amd-vulkan-any-hit-untouched-small-payload-ignores-hit/readme.md) reproduces it.
* **EMIT-245** A source a host compiles at run time takes the context's options as a package's shader does: what the device has, its float guarantees and its native route.
  So a generated hit group, a host's callable and a generated kernel lower where the context prefers SGL's binary, and `has` answers for the device.
* **EMIT-246** A hit object of a native route is the value of its trace and nothing else, so EMIT-225's rule holds of the program and not only of its text.
  No local, global or member holds one, and no phi, `select`, load, store or composite moves one, which `ir::verify` refuses after every pass.
  Only `op::hit_object_trace` and `op::trace_reorder_execute` give one; only a read, a regrouping and an invocation take one.
  A `let` of a trace names that value, and a parameter stands for it as EMIT-225 says.
  On SPIR-V it is a `Function` variable of `OpTypeHitObjectEXT` at the top of the body, reached by its pointer, and a trace and an invocation hand their payload over in a `RayPayloadKHR` variable.
  A trace with `reorder` is `OpHitObjectTraceReorderExecuteEXT`, and `maybe_reorder` is `OpReorderThreadWithHintEXT`.
  On DXIL it is a value of `%dx.types.HitObject`, from `hitObject_TraceRay`, at Shader Model 6.9.
  A trace with `reorder` is that, `maybeReorderThread` and `hitObject_Invoke`, and `maybe_reorder` regroups a `hitObject_MakeNop`.
  A regrouping with no hint states an undefined hint of 0 bits, as DXC's does.
* **EMIT-292** After each call point, a native route computes again a value it would keep across it that reads nothing a call can change ([why](why/emitting.md#emit-292)).
  A call point is a trace, a callable call, a reported hit, a hit object's trace or invocation, and a regrouping.
  Such a value reads only constant blocks, the launch's index and size, and constants, through arithmetic, comparisons, conversions, `select`s, composites and addresses into memory.
  A use the walk from the value can reach past a call point reads a copy of the value's whole chain, at the start of its block's stretch between two call points; one copy serves that stretch.
  What the shader or a called shader can write is read where the source reads it, never again: a writable buffer, a payload, a callable's parameter.
  A phi and a resource handle stay as they are, and so does a read of a buffer the shader cannot write, as DXC's DXIL keeps them.
  On DXIL a copy reads its constants with a `cbufferLoadLegacy` of its own and the launch with a `dispatchRaysIndex` or `dispatchRaysDimensions` of its own.
  On SPIR-V it reads each with an `OpLoad` of its own.
  The DXIL writer's own sharing joins no read ahead of a call point with one after it, but what one stretch reads twice it reads once.
  Asked for `full`, a copy states again each variable that names its value, at the copy, as EMIT-267 has a variable follow its value.
  It does so only where the variable holds that value on every way from its debug value to the copy; one given another value on any way between keeps that one.
* **EMIT-247** A native route's atomic on a 64-bit integer is its target's own, as an `i32` one is.
  On DXIL it is the `i64` form of `dx.op.atomicBinOp` and `dx.op.atomicCompareExchange` on a buffer, and an `atomicrmw` or `cmpxchg` of `i64` in workgroup memory.
  A resource it reaches carries Atomic64Use in its metadata, and `PSV0` flags it `UsedByAtomic64`, since the validator compares the two.
  One in workgroup memory states the shader flag for 64-bit atomics on group-shared memory, and one on a buffer needs nothing past 64-bit integers.
* **EMIT-248** A native route declares LEGAL-69's shadow as one workgroup global `sgl_written` of a `uint` per 32 scalars, and a word of it is that global's element.
  What reads, marks and clears it is LEGAL-71's statements, which it lowers as any other, so neither writer knows of a prologue.
* **EMIT-249** DXIL writes each subgroup and quad operation as the operations HLSL's text compiles to.
  A shuffle by an offset reads `waveReadLaneAt` at the lane it computes from `waveGetLaneIndex`, as EMIT-146's text does.
  An inclusive sum or product is `wavePrefixOp` and then this invocation's own value folded in, since DXIL's prefix is exclusive alone.
  A ballot is `waveActiveBallot`'s four words, a quad swap `quadOp` of its axis, and a quad broadcast `quadReadLaneAt`.
* **EMIT-291** A loop written `@unroll(false)` (CHK-414) reaches both native routes, as HLSL's `[loop]` reaches DXC's ([why](why/emitting.md#emit-291)).
  DXIL attaches `!llvm.loop` to every branch that goes back to the loop's header, a distinct node of the loop's own naming `llvm.loop.unroll.disable`, as DXC's compile of `[loop]` does.
  SPIR-V states `DontUnroll` as the loop control of the loop's `OpLoopMerge`, which SPIR-V 1.0 has.
* **EMIT-299** A native route marks a signed integer's sum, difference, product and negation that a program wrote as never overflowing ([why](why/emitting.md#emit-299)).
  Its overflow has no value (EVAL-150).
  A signed left shift's has none either (EVAL-86), but no route marks a shift: that waits for the overflow checks.
  That holds for an `int`, a `short` and a `long`, and their vectors, whoever wrote the operator: the program, a prelude function, or a lowering that writes one.
  DXIL marks each `nsw`: an `add`, `sub` and `mul`, and a negation, which is `sub nsw` from 0, as DXC marks HLSL's `+`, `-`, `*` and unary minus.
  SPIR-V decorates each `NoSignedWrap`: an `OpIAdd`, `OpISub`, `OpIMul` and `OpSNegate`, a decoration of SPIR-V 1.4's core, under the SPIR-V 1.6 SGL writes.
  An unsigned operation is never marked, nor SGL's own arithmetic that may wrap: an inclusive range's step (EVAL-101), `abs`, the address and lane arithmetic a writer forms.
  An operation the routes run where the program did not, ahead of the branch that guarded it or once for several, is not marked, nor a multiply written as a shift.
  So no operation that the program's run never overflows is marked.
* **EMIT-293** DXIL holds a variable, workgroup memory or a table holding an array of structs, vectors or matrices as DXC does ([why](why/emitting.md#emit-293)).
  That is one array per scalar field and lane.
  Each such array holds that leaf of every element, in order, so an index known at run time alone steps it by one element's share of it.
  A member that is an array is a dimension of its leaves' arrays, and so is a vector or a matrix that one of the variable's indices picks a lane of at run time.
  Anything else is one array per scalar type it holds, laid out as the value is.
  SPIR-V keeps the variable's own type, as DXC's SPIR-V does, and the driver splits it.
  A loop nested in it, or around it, asks nothing unless it is written so too.
  A loop that asks nothing carries no metadata on DXIL and `None` on SPIR-V, an unrolled one past CHK-389's limit among them, and both loops of CHK-578's `@unroll(n)`.
* **EMIT-298** A native route reads of a storage buffer's value only the members, elements and lanes the program reads of it ([why](why/emitting.md#emit-298)).
  A value read only through its parts, and not through all of them, is read part by part where the source reads it: each part it reads, through an access chain of its own, in the order the parts lie.
  A part every one of whose parts is read is read whole, and so is a value the program reads whole and a constant block's.
  It narrows at `full` as without debug info: a variable that names the value, or a part of it, is stated by the parts loaded.
  A debugger sees the parts not loaded as optimized out, each stated undefined where EMIT-267 states a part so.
  DXIL's `rawBufferLoad` asks for the lanes read alone, at the offset of the first, since DXIL joins neighbouring reads into one of up to four lanes, as it joins any.
  SPIR-V's `OpLoad` gives the member read, and a vector's lane where it is the one lane read; a vector of which more lanes are read is read whole, since no pointer names a run of lanes.
  A read on one way of a branch is read where the value is, so a narrower read moves nothing past a branch, a barrier or a write.
  Every part lies in the element the source names, at the address its index gives, so a robustness profile's guard of that index (LEGAL-66) guards each part's read.
* **EMIT-285** DXIL branches on what a `not` negates, with the branch's two ways swapped, as DXC writes it.
  AMD's D3D12 driver takes the compared value on the wrong side of a branch on a negated equality.
  [amd-d3d12-negated-equality-branch-substitutes-constant](../../../../../../docs/bugs-external/amd-d3d12-negated-equality-branch-substitutes-constant/readme.md) reproduces it.
* **EMIT-303** DXIL writes a bool's `not` as `icmp eq b, false`, never as LLVM's `xor b, true`: a workaround for a driver defect rather than a lowering of choice.
  AMD's RDNA 4 D3D12 driver reads `xor b, true` of a bool a raygen's loop carries as true where `b` is true, once the pipeline's closest hit traces a ray of its own.
  A branch, a select and a stored value of it are all wrong, and `icmp eq b, false` runs right.
  [amd-d3d12-raygen-negated-loop-bool-reads-true](../../../../../../docs/bugs-external/amd-d3d12-raygen-negated-loop-bool-reads-true/readme.md) reproduces it.
* **EMIT-250** A native route's `atomic[float]` held as a `uint`'s bits is that `uint`'s atomic, bitcast either side, in shared lowering.
  Its add is the text's loop: a compare-exchange of the bits of the sum, retried with what it read until no other update came between.
  The first guess is an atomic load where the text reads plainly, since either is only a guess the exchange checks.
* **EMIT-251** A native route holds a `bool32` as a `uint` of 0 or 1, in memory and as a value alike.
  `x as bool32` is a `select` of 1 and 0, and `x as bool` is a comparison with 0, so any word but 0 reads as `true`, as the text's does.
* **EMIT-252** A native route updates an `@atomic` image's texel through a place of its own, the image and the coordinate, with an array's layer as the coordinate's last lane.
  On SPIR-V it is `OpImageTexelPointer` of the image's variable, sample 0, in `Image` storage, which the atomics take as they take any pointer.
  On DXIL it is `atomicBinOp` or `atomicCompareExchange` of the image's handle, the coordinate's lanes as its offsets and `undef` past them.
* **EMIT-253** A native route takes the offset of a `sample`, of a sample at a `level` and of a `gather` as the constant CHK-280 makes it.
  On SPIR-V it is the `ConstOffset` image operand of an `OpConstantComposite`, after `Lod` at a level.
  On DXIL it is the immediate offsets of `sample`, `sampleLevel` and `textureGather`, `undef` past its lanes.

## Lines

* **EMIT-181** Each line of the function body maps to the source line it writes, and to every call it was inlined through, innermost first.
  A line belongs to the statement being written, so a brace, an `else` and a let the emitter hoisted map to their statement's line.
  The prelude's frames are left out wherever another frame remains: a builtin written in SGL maps to the line that called it, which is a line its author wrote.
  A statement a pass rewrites keeps its own line and calls, never those of a statement in its body: a candidate loop maps to its `for`, in the function that wrote it.
  The table is the emitter's result, written when the caller hands it the source files; a line is counted as the text holds it, directives included.
* **EMIT-182** Asked for directives, HLSL and MSL write `#line n "file"` before a statement's first line wherever the compiler would otherwise take it for another line.
  So the target's compiler and debugger name the SGL line themselves, and a run of statements on consecutive lines takes one directive.
  Where the inlined calls change, a comment names them first, `// inlined from shade.sgl:12 > main.sgl:40`, each file by its name alone.
  The file name is a string literal, so a backslash or a quote in it is escaped.
  A body in a target's own text names its own first line, and keeps its empty lines, so the compiler names the `.sgl` line of an error inside it.
  After the text, a directive names the statement's line again.
  WGSL has no such directive, and its messages map back through the table (EMIT-181).
* **EMIT-257** Asked for a native line table, a native route writes each operation's line of EMIT-181 into its binary, and nothing else changes.
  It is opt-in, `text_request::native_debug_info` at `lines` or above, since it carries the text of each file a line names.
  SPIR-V states an `OpString` and an `OpSource` with the text per file, and an `OpLine` before an operation whose line differs from the last in its block.
  Core SPIR-V has no inlined calls, so an `OpLine` names the innermost line, where the operation stands.
  The files' ids are the module's last, so every other id is the one it has without the table.
  DXIL keeps its `DXIL` part byte for byte and writes DXC's `-Zi` form beside it: an `ILDB` part and an `ILDN` part naming `<entry>.pdb`.
  `ILDB` is the module again, each instruction with a `DILocation`, an inlined statement's in a `DISubprogram` of its file with the chain of `inlinedAt` calls.
  A line inlined through no call stands in the entry point's own `DISubprogram`, which names the entry point's file, as LLVM's verifier asks of a location with no `inlinedAt`.
  One of another file among them, as the prelude's that makes a pipeline stage's parameter, stands in a `DILexicalBlockFile` of it naming that file.
  It holds `dx.source.contents`, so a debugger shows each line without the file, and no variable is described.
  A function's expression inlines into the statement that calls it, so only a function's own statements keep an inlined line.
* **EMIT-267** Asked for `full`, a native route writes EMIT-257's lines and describes each local the source wrote: a `let`, a `var`, a parameter and a `for` counter.
  A local a pass introduced is not described.
  Each is described under its name as written, with its type, in the scope of the function it was written in, inlined calls included.
  A variable declared in an `if` arm, a loop's body or a case's arm is scoped to that body, a lexical block of its function.
  Its value is stated where the source gives it one, and follows it wherever a pass moves or splits it; where the value no longer exists, it reads as optimized out.
  A part of it optimized out is stated undefined from there on, so a debugger shows no value an earlier statement gave that part.
  That holds wherever a pass drops a part: one EMIT-298 does not load, one a dead construct held, or a whole value nothing reads.
  It holds below them too, where DXIL's module removes a lane of a value it computes lane by lane that nothing reads.
  A variable stated in one place alone is stated nothing for such a part, since that one statement states the same parts each time it runs.
  Where two paths meet with different values of a variable, it takes the one they meet with from there on.
  Asking for `full` changes no instruction but the debug ones, as `lines` changes none, with no exception: a variable keeps no value or part of one alive that the program does not read.
  DXIL states each lane of a value as DXC's `-Zi` does, a `llvm.dbg.value` in the `ILDB` part.
  Its location stands in the variable's own function, as LLVM's verifier asks: a value a function inlined into the variable's computes is stated at the call the variable's function makes.
  It is a `DW_OP_bit_piece` of the packed variable where the variable has more than one lane, and each variable a `DILocalVariable` of its function's `DISubprogram`.
  A part stated undefined is a `llvm.dbg.value` of an `undef` of each of its lanes' types, which only the `ILDB` part holds.
  SPIR-V carries `NonSemantic.Shader.DebugInfo.100` as DXC's `-fspv-debug=vulkan-with-source` does, and its `DebugLine` stands in place of EMIT-257's `OpLine`.
  Each variable is a `DebugLocalVariable` of its function's `DebugFunction`, and each value a `DebugValue`, indexed down to the part of the variable it gives.
  A part stated undefined is a `DebugValue` of an `OpUndef` of the part's type, one per type, declared with the debug info's constants.
  Every id the debug info takes comes after every other, so the module's own instructions keep theirs.
  That holds for its `OpConstant`s and `OpUndef`s too: they are core instructions, but only the debug info names them.

## Diagnostics

* **EMIT-183** Asked for diagnostics, a compile writes each `print` into sg's debug window as one record, and describes its site to the host.
  No target and no route holds this: the tree must keep its prints and lower its asserts (LEGAL-64), LEGAL-70 writes them as statements, and a target writes those like any others.
  Without diagnostics the driver drops both (LEGAL-63).
  The window, its record and its address on each target are [the contract with sg](../../reserved-bindings.md).
  A compile declares the window only where a statement reaches it.
  A stage the contract says cannot reach it drops its prints and declares none.
  That is WebGPU's vertex stage, and vulkan's vertex, geometry and tessellation stages without `vertex_pipeline_stores`, which a program names for its own writes there (CHK-531).
  On metal a ray-tracing pipeline's raygen takes the window and hands it on in `sgl_context`, since every other stage of it is a function the raygen calls.
  It takes it whether it prints or not, and each stage that prints reads it from there.
  A site's id hashes the entry point's name, the message and the line it stands on, so one site has one id on every target.


The rules above say HLSL and WGSL by name; these say what `msl` writes in the same places.

* **EMIT-56** After the comment of EMIT-47, the text is `#include <metal_stdlib>`, `using namespace metal;` and an empty line.
* **EMIT-57** MSL's reserved words also hold every name the Metal toolchain declares at global scope or in `metal`, its macros included, and `main` ([why](why/emitting.md#emit-57)).
  They hold the intersection tags `instancing` and `triangle_data` too, which a ray-tracing stage's `using namespace raytracing;` brings in.
* **EMIT-58** An `@inline binding` is a struct of its members and the parameter `constant T& name [[buffer(4)]]` of the entry point ([why](why/emitting.md#emit-58)).
* **EMIT-59** The entry point is a `vertex`, `fragment` or `kernel` function, and its SGL parameter carries `[[stage_in]]`.
  MSL has no spelling for a kernel's workgroup, so the text states none, and the shape reaches sg from what SGL states alone.
* **EMIT-60** A member with `@position` is `[[position]]`.
* **EMIT-61** A member at location i is `[[attribute(i)]]` in a vertex input, `[[user(sgli)]]` in a stage link, and `[[color(i)]]` in a render target struct.
* **EMIT-62** MSL's own rule places `float3` at a multiple of 16 and gives it 16 bytes, so a block's `float3` is `packed_float3` in its memory form (EMIT-113) ([why](why/emitting.md#emit-62)).
* **EMIT-63** The product is `m * v`, an immutable local is `const T name = value;`, and a struct is built as EMIT-55 builds it ([why](why/emitting.md#emit-63)).
* **EMIT-64** A float literal has no suffix in MSL either ([why](why/emitting.md#emit-64)).

```cpp
vertex pixel_input main_vs(cube_vertex v [[stage_in]], constant constants_data& constants [[buffer(4)]])
{
    pixel_input result;
    result.position = constants.view_projection * float4(v.position, 1.0);
    result.normal = v.normal;
    result.color = v.color;
    return result;
}
```

So `{float3; float}` is written with `packed_float3`: the `float` is at byte 12 on every target, as the layout rules say.

## Ray tracing

[raytracing](../raytracing.md) is the model; these say what each target writes of it.

* **EMIT-138** A member whose name is the name of a struct type one of its struct's members has is minted with trailing underscores, on every target ([why](why/emitting.md#emit-138)).
  In HLSL and MSL the member would hide the type from the members after it, so `ray: ray` is written `ray ray_;`.
* **EMIT-135** A trace's native form is what HLSL and MSL write, and its emulated form what WGSL writes: the legalizer keeps the one its target has ([why](why/emitting.md#emit-135)).
  A compile with `software_trace` keeps the emulated form on HLSL and MSL too, an MSL entry point taking the pool and the roots at their argument-table slots.
  An MSL pipeline trace stays native, with the motion tags (EMIT-139) and its ray's time, since Metal's intersector places what moves and its query does not.
  An acceleration member is `RaytracingAccelerationStructure` in HLSL and `instance_acceleration_structure` in MSL, and WGSL declares none: it keeps its slot and takes no binding.
  An entry point whose code reads sg's acceleration pool declares it and the dispatch's roots in sg's reserved group, beside the inline constants:
  `@group(3) @binding(17) var<storage, read> sg_acceleration_pool: array<vec4u>;` and `@group(3) @binding(18) var<uniform> sg_acceleration_roots: array<vec4u, 4>;`.
  The root of the entry point's k-th acceleration member (CHK-325) is `sg_acceleration_roots[k / 4][k % 4]`.
  So WGSL traces the first 16 acceleration members, and a trace of a later one is `too-many-acceleration-structures`.
  HLSL's are the same pool and roots, as a `StructuredBuffer<uint4>` and a `cbuffer` holding `sg_acceleration_roots`.
  dx12 places them at `register(t0, space12)` and `register(b0, space12)`, and vulkan at `[[vk::binding(17, 3)]]` and `[[vk::binding(18, 3)]]`.
  The member stays declared there, and takes the same 16-member limit.
* **EMIT-159** HLSL's `RayQuery` takes a trace's flags as its template where they are a constant, each by its `RAY_FLAG_` name, and `RAY_FLAG_NONE` where they are not.
  A local given a constant and never assigned again is that constant, which is how a mixed world's trace hands its flags on.
  The template is ORed with the trace's own flags, so naming them there changes nothing but what a driver may specialize on.
  Forced opaque, the native form only steps the query to its end, since the target commits every candidate itself and none is left to decide.
* **EMIT-295** On dx12 a query's constant flags leave out `skip_procedural`, which its trace's flags state, on both routes ([why](why/emitting.md#emit-295)).
  HLSL's `RayQuery` template drops it, and DXIL's `dx.op.allocateRayQuery` or `allocateRayQuery2` states every other constant flag and `rayQuery_TraceRayInline` the skip.
  It is a **workaround** for NVIDIA's D3D12 driver up to 610.88 (32.0.16.1088), to be undone once a fixed driver is out.
  [nvidia-d3d12-ray-query-loop-value-lost](../../../../../../docs/bugs-external/nvidia-d3d12-ray-query-loop-value-lost/readme.md) reproduces it.
  SPIR-V has no constant flags of a query, so vulkan's template keeps the skip and its SPIR-V is unchanged.
* **EMIT-184** An HLSL compile for a device with `opacity_micromap` writes every `RayQuery` with `RAYQUERY_FLAG_ALLOW_OPACITY_MICROMAPS`, so its traces see the micromaps their BLASes hold.
  The entry point then states the feature, which no program names, and is compiled at Shader Model 6.9.
  vulkan sees micromaps without the flag, so it writes the flag only on a query whose flags force 2 states or are no constant, since DXC takes a forced ray only beside it.
  An entry point with such a query declares `SPV_EXT_opacity_micromap`'s capability, which DXC leaves out.
  Either one on a query that needs neither makes DXC take minutes over a large kernel and can make it write invalid SPIR-V.
  `ray_flags.force_omm_2_state` is in a `RayQuery`'s template only there, since only 6.9 names it; elsewhere the template leaves it out.
  Elsewhere the trace's flags leave it out too, `& ~1024u` in HLSL, on both routes: a query that sees no micromap has nothing to force, and DXC refuses the flag without the template's.
  A native route states the same: `SPV_EXT_opacity_micromap`'s capability on SPIR-V, whose traces see micromaps with no flag of their own.
  On DXIL `dx.op.allocateRayQuery2` with the flag that allows them, at Shader Model 6.9, a library's function row included.
  dx12's `nvapi` fill of the feature states none of it, at 6.6: NVIDIA's driver applies a structure's micromaps to every trace itself (EMIT-265).
  NVAPI has no flag that forces a query's trace to 2 states, so under that fill a trace whose flags force them, or are no constant, is `unsupported`, naming that.
* **EMIT-269** An entry point's description and its compiled text state its **payload**, a ray-tracing stage's `mut` parameter or a callable's parameter (CHK-328) ([why](why/emitting.md#emit-269)).
  They are `payload`, `payload_shape` and `payload_size` on `described_entry_point`, on `emitted_source` and on each entry point `sgl describe` writes.
  That is its host name (EMIT-268), its structural hash and its bytes.
  The bytes count a word per scalar and per enum, as a ray set's `payload_sizes` do.
  A stage without a payload states an empty name and shape, and 0 bytes.
* **EMIT-270** An entry point's description and its compiled text state its **hit attributes** ([why](why/emitting.md#emit-270)).
  They are `attributes`, `attributes_shape` and `attribute_size`, in the same places as its payload.
  A closest or any hit that takes a `triangle_hit` or a `triangle_candidate` states 8 bytes, a triangle's barycentrics, and no name.
  One that takes a `procedural_hit[A]` or a `procedural_candidate[A]`, and an intersection that returns `report[A]`, states `A`.
  That is its host name (EMIT-268), its structural hash and its bytes, counted as a payload's are (CHK-342).
  Every other stage states an empty name and shape, and 0 bytes.
  A host building its own ray-tracing pipeline takes the largest `attribute_size` of its shaders as the pipeline's, which is what a `@raytracing pipeline` derives from its groups.
* **EMIT-264** A `hlsl-dx12` compile reports the DXIL shader model its output needs, `emitted_source::dxil_shader_model`, on both routes.
  It is the highest that `check::dxil_shader_model_of` gives of each feature the entry point needs in its fill, and of each core construct written natively; 6.6 where none needs more.
  Natively `shader_execution_reordering` and `opacity_micromap` need 6.9 and `clustered_geometry` 6.10, and the `draw_start` and `wave_size` core constructs 6.8; every other fill needs 6.6.
  A host targeting 6.6 asks `core = {.draw_start = root_constant, .wave_size = none}`, and grants a feature past 6.6 in a fill that needs no more, or not at all.
  It compiles the text at that model's profile, and SGL's own DXIL states it in its container.
  `emitted_source::dxc_args` is what DXC needs beside the text at that model, which a host passes on unchanged.
  It is `-enable-payload-qualifiers` where the text states a payload's access qualifiers (EMIT-137) below 6.7, from which DXC takes them by default.
* **EMIT-265** A compile names how it writes each granted feature and each core construct for its target, its **fill** ([why](why/emitting.md#emit-265)).
  `text_request::fills` holds a `check::feature_fill` per feature, and `text_request::core` the fills of `draw_start` (EMIT-128) and `wave_size` (EMIT-148).
  A granted feature that names no fill, and either core construct by default, is `native`: the target's own form.
  `emit::fills_of` lists the fills a target offers, most demanding first, and asking another is `unsupported`, naming the fill.
  So is a fill of a feature `device_features` does not grant, and two fills of one feature.
  `compile_all_to_text` hands each target the fills it offers and `native` for the rest, so one request serves every target; a fill none of them offers is `unsupported`.
  dx12 offers `nvapi` for `shader_execution_reordering` and `opacity_micromap`, `root_constant` for `draw_start` and `none` for `wave_size`; every other target offers `native` alone.
  `nvapi` writes through NVAPI's HLSL shader extensions, which NVIDIA's driver runs at Shader Model 6.6 on a device the host enabled them on.
  Its reordering is `NvHitObject`, `NvTraceRayHitObject`, `NvReorderThread` and `NvInvokeHitObject`, and a hit's `t` is its `GetRayDesc().TMax`, as vulkan reads it.
  Its text defines `NV_SHADER_EXTN_SLOT` as `u0` and `NV_SHADER_EXTN_REGISTER_SPACE` as `space13`, and includes `nvHLSLExtns.h`: `emitted_source::needs_nvapi_header`.
  The host puts that header on DXC's include path; SGL's own DXIL needs none, and writes the protocol the pinned NVAPI's header does: R615's, under its MIT notice.
  That protocol is counter bumps and stores into the records of the UAV `g_NvidiaExt`, and a `TraceRay` by the handle they hand back.
  Both routes list that UAV in `bindings` as `is_reserved`, at space 13 and register 0, a structured buffer of 256-byte records with a counter.
  The host covers it in its root signature as a UAV in a descriptor table, since no root descriptor has a counter, binds a null or a valid buffer there, and enables the slot on its device.
  NVAPI invokes a hit object by tracing it again, so `h.invoke(mut p)` names the acceleration structure of the `trace_hit` that made `h`.
  A hit object is the `let` its trace gave (CHK-434), so that holds through a loop and through a call, which is inlined.
  The trace pins the structure it took in a constant, `RaytracingAccelerationStructure` in the text and the trace's own value in SGL's DXIL, and the invocation names that.
  So an element of an array of structures is the one the trace took, whatever its index is or does after it: a `let mut`, a buffer's value.
  A hit object more than one trace may have made is `unsupported` under `nvapi`, naming that.
  The `nvapi` fill of `opacity_micromap` writes nothing: NVIDIA's driver applies a structure's micromaps itself (EMIT-184).
* **EMIT-266** A compile reports what an entry point's output varies with, `emitted_source::axes`: each feature it consulted, granted or not, with the fills its target offers.
  It consults a feature where `has` asks for it (CHK-426), where a trace may reorder (CHK-433) and where a ray query may see micromaps (EMIT-184).
  It consults one in a branch its compile does not take too, however deep, where some grant of its target's device would take it.
  A branch whose condition the target, an option or a constant decides, with no `has` in it, is no variant, nor is anything inside it: `const if target_api == .vulkan` on dx12.
  The flattening records those before it drops the branches, without judging them (CHK-356); a branch is read once per place it is inlined at.
  The conditions of the preambles of each file it writes a body in target text from consult what they name (CHK-529), and so do a text type's (CHK-432).
  So one compile, for its target and its options, tells a bake every variant there is.
  A bake compiles a variant per choice on each axis, each fill or the feature not granted, and a host runs the first its device takes, most demanding first.
  `sgl::variant_key::of` names one variant, its fills in feature order whatever order they came in, so two keys of one variant are equal; a feature named twice is an error.
  Its `to_string` is `feature=fill` for each granted feature in feature order, then `draw_start=` and `wave_size=` where not `native`, joined by `;`.
* **EMIT-271** Under the `root_constant` fill of `draw_start`, a dx12 vertex entry point that takes the draw's start lists one slot no binding declares ([why](why/emitting.md#emit-271)).
  It takes the draw's start where it takes `@vertex_index`, `@instance_index` or `@first_instance` (EMIT-128).
  It is `is_reserved`, with `reserved = reserved_slot::draw_start`, of kind `constant`, at group 9 and slot 1, the space and register of `b1, space9`, and `block_size` 8.
  `layouts` lays out `sgl_draw_start`: `first_vertex` at offset 0 and `first_instance` at offset 4.
  It is listed wherever the entry point takes one of them, and `is_used` where its body reads one; an entry point that takes none lists none, so no pixel or compute stage does.
  NVAPI's slot (EMIT-265) is `reserved_slot::nvapi_extension`, so a host tells the two apart, and one that knows neither refuses both by `is_reserved`.
  The host lays the slot out as 32-bit root constants, two of them, in the root signature of every pipeline whose stages list it.
  Before every direct draw of such a pipeline it writes the draw's first vertex and its first instance there: `StartVertexLocation` and `StartInstanceLocation` for `DrawInstanced`.
  For `DrawIndexedInstanced` the first vertex is `BaseVertexLocation`, the base vertex written as its bits, and not the first index.
  That is because `@vertex_index` is vulkan's `VertexIndex`, which counts the base vertex in, and D3D12's `SV_VertexID` of an indexed draw leaves it out.
  A draw from vertex 0 writes `{0, 0}` all the same, since a root constant nobody wrote is undefined.
  A host refuses an indirect draw of such a pipeline, since SGL describes no draw and cannot.
* **EMIT-272** On `hlsl-vulkan`, an entry point whose output declares `sg_acceleration_addresses` lists it as one slot no binding declares ([why](why/emitting.md#emit-272)).
  Every vulkan trace of SGL's reads its acceleration structure by device address from that block, pipeline traces and ray queries alike (the reserved bindings page).
  It is `is_reserved`, with `reserved = reserved_slot::acceleration_addresses`, of kind `constant`, at group 3 and slot 22, vulkan's set and binding, and `block_size` 128.
  `emitted` and `layouts` name it as the output does: the text's `cbuffer sg_acceleration_addresses_block`, its array `sg_acceleration_addresses` at offset 0.
  SGL's own SPIR-V names the global `sg_acceleration_addresses` and its array `values`, at offset 0.
  The text declares it wherever the entry point lists an acceleration member, and SGL's own SPIR-V only once a trace reads it; the slot is listed exactly there.
  It is `is_used` where the code traces through it, so SGL's own SPIR-V never lists it unused.
  The host fills it before every dispatch, draw and trace of a pipeline whose stages use it, with the device address of each acceleration member.
  An acceleration binding is one of the entry point's `bindings`, not reserved, of kind `acceleration_structure`: a member, or a binding array of them.
  Its position k is the number of acceleration bindings ordered before it, by `group` and then by `slot`.
  A binding array takes one position, whatever its `count`, and no trace reads the address there: a trace of its element reads the element's descriptor.
  The address of position k is the `uint4` at k / 2, `.xy` for an even k and `.zw` for an odd one, each address's low word first.
  The stages of one pipeline list the same binding at every position they share (CHK-184), so a position means the same member in each of them.
  So the host fills one block per pipeline, from the longest list, its layout's, and writes 0 at a position nothing is bound at, as sg does.
  16 positions fit: a trace of a member past them reads its descriptor in the text and is a native gap in SGL's own SPIR-V, as a trace of a binding array's element is.
  `hlsl-dx12` traces through the structure's descriptor on both routes, and lists no such slot; nor does any other target.
  sg lays the block out and fills it itself wherever a vulkan layout holds an acceleration member, so slib passes the slot over.
* **EMIT-260** A hit's `cluster_id` is read only where the device builds a BLAS from clusters, `clustered_geometry`, and is -1 everywhere else.
  The prelude asks with `has`, so no program names the feature, and an entry point on any other device needs nothing of it.
  SGL's SPIR-V writes `OpRayQueryGetIntersectionClusterIdNV` and `ClusterIDNV`, with `SPV_NV_cluster_acceleration_structure`'s capability.
  HLSL for vulkan reaches them through inline SPIR-V, a template over both of a `RayQuery`'s parameters and a builtin input, which DXC has no names for.
  HLSL for dx12 writes Shader Model 6.10's `CandidateClusterID`, `CommittedClusterID` and `ClusterID`, and DXIL refuses it as `unsupported-yet` until then.
* **EMIT-276** A query of the native form is EMIT-243's one query, and its candidate loop steps it.
  The loop declares the query, starts the trace and is a loop over the target's proceed, and its body reads the candidate.
  The `let` of `world.query` evaluates its arguments where it stands, and nothing between it and its loop can tell where the trace starts.
  HLSL writes `RayQuery<flags> q;`, a `RayDesc` and `TraceRayInline` (EMIT-159), and `while (q.Proceed())` for the loop.
  MSL writes `intersection_query<instancing, triangle_data>`, `reset` and `while (q.next())`.
  A `.procedural` query writes `skip_triangles` and a `.triangles` one `skip_procedural` beside its flags, as a trace does.
  `c.is_triangle` is the candidate's type, each member its target's candidate read, and `q.hit` the committed reads, built as a trace builds its result.
  A query whose hit nothing reads writes no committed read.
  `c.commit(t)` is the range test of CHK-558 around the target's commit, and on `.mixed` both commits test the candidate's type first.
* **EMIT-277** A query of the emulated form is the walk of sg's acceleration pool, with the candidate loop's body inlined where the walk meets a candidate.
  The walk commits an opaque triangle itself, as a target's traversal does, and hands the body every non-opaque triangle and every box the ray enters.
  `c.commit()` and `c.commit(t)` set the walk's committed hit, and `t_current` reads it.
  `break` ends the walk, and `continue` goes on with it; the body's own loops keep their own `break` and `continue`.
  The interpreter runs this form (EVAL-95), so a `test` steps through a query against a pool its driver binds.
* **EMIT-278** Every exit that leaves a candidate loop before the traversal is done writes the target's abort ([why](why/emitting.md#emit-278)).
  Those are a `break`, a `return`, a `yield` out of a value block around the loop, and a commit that ends the search.
  The abort comes after the value the exit hands on, which may read the candidate, and before the exit itself.
  A `discard` writes no abort: the invocation goes on as a helper (EMIT-238), which writes nothing, and its traversal with it.
  A commit that ends the search marks it, and the abort follows once the candidate's body is done, so the body still reads its candidate.
  So a query is ended wherever it is left, and no target keeps a traversal live past the loop.
* **EMIT-185** A text keeps its entry point's float guarantee (CHK-435), or the compile refuses with `float-guarantee-not-kept`, naming the function that asked.
  Where the compile's floor raised the guarantee, the refusal names the floor instead.
  `hlsl-dx12` keeps every level: DXC compiles from `.specials` on with `-Gis`, and at `.ieee` with `-denorm preserve` too.
  `msl` keeps up to `.precise`, since Metal's safe math keeps the special values and the order and flushes denormals, read and written (measured on an M4).
  `hlsl-vulkan` keeps every level through the same flags: DXC writes `SignedZeroInfNanPreserve` and `NoContraction` on every float operation for `-Gis`, and `DenormPreserve` for `-denorm preserve`.
  Each mode needs its device property, so a vulkan entry point needs the feature `float_specials` from `.specials` on, and `float_denormals` at `.ieee`.
  `wgsl` keeps `.fast` alone.
  A host may weaken a guarantee on WGSL alone, which compiles at `.fast` with the warning `float-guarantee-weakened`.
  SGL's DXIL and SPIR-V keep each operation's own guarantee (CHK-435): an operation drops DXIL's fast-math flags, or takes SPIR-V's `NoContraction`, where its own scope asks.
  What no single operation can say, the denormal and special-value modes of the entry point, they state at its strictest level.
* **EMIT-281** Where the float guarantee is `.precise` or `.ieee` (CHK-435), every route computes the same operations in the same order ([why](why/emitting.md#emit-281)).
  Each `+`, `-`, `*` and `/` of floats is one IEEE operation of its type, in source order, rounded on its own: none is fused, reassociated or folded into another.
  A dot product, and each component of a matrix product, is its scalar products summed left to right, `((a0*b0 + a1*b1) + a2*b2) + a3*b3`.
  So no route writes a target's `mul`, `dot`, `OpDot`, `OpMatrixTimesVector` or `OpMatrixTimesMatrix` there.
  `smoothstep(e0, e1, x)` is `t * (t * (3 - 2t))` of `t = saturate((x - e0) / (e1 - e0))`, each operation its own, and never a target's `smoothstep`.
  The geometry and the blend are their definitions over that dot, each step its own, and never a target's own call.
  `length(v)` is `sqrt(dot(v, v))`, and `distance(a, b)` is `length(a - b)`.
  `normalize(v)` is `v * (1 / length(v))`, a division of a square root, where DXC's own multiplies by `rsqrt`.
  `reflect(i, n)` is `i - n * k` of `k = 2 * dot(n, i)`, the scalar factor first.
  `refract(i, n, eta)` is `eta * i - (eta * d + sqrt(k)) * n` of `d = dot(n, i)` and `k = 1 - (eta * eta) * (1 - d * d)` where `k >= 0`, and zero elsewhere, a NaN `k` included.
  `mix(a, b, t)` is `a + t * (b - a)`, DXC's lowering of `lerp`.
  `cross(a, b)` is `(a1*b2 - a2*b1, a2*b0 - a0*b2, a0*b1 - a1*b0)`, as DXC writes it.
  The text routes write these as helpers of their own: `sgl_ordered_mul`, `sgl_ordered_dot`, `sgl_ordered_smoothstep`, and `sgl_ordered_` before each other name.
  These are the forms of `float` and `half`.
  A `double`'s builtins are bodies of the prelude, the same operations on every route but `sqrt` and `inverse_sqrt`, which are each API's own (EVAL-108).
  The interpreter keeps a float's exact meaning (EVAL-6), from which these forms depart by their roundings (EVAL-96).
  A fold of constants is none of these departures: it computes the same operations, as EVAL-153 says.
  A transcendental keeps the target's own precision, which no level makes alike across vendors.
  `determinant` stays each target's own.
  A subgroup's float reduction or scan, and a float atomic, add in the order the hardware picks.
  From `.specials` on, a call of a target's operation in the text carries its precise mark, as DXC's `-Gis` writes it, which holds `.specials` stricter than it asks.
  SGL's own routes mark only what the level keeps.
  Their DXIL writes no fast-math flag at `.precise` and `.ieee`, and marks each call of a DXIL operation that gives a float `!dx.precise`, naming one `!{i32 1}`.
  At `.specials` it writes `arcp` alone and marks no call: LLVM 3.7's `fast` would give NaNs away with contraction, so DXIL cannot state a contraction that keeps them.
  Their SPIR-V decorates each float arithmetic instruction `NoContraction` at `.precise` and `.ieee` (EMIT-233), and an extended instruction stays undecorated, as DXC writes it.
  At `.fast` and `.specials` the targets' own products, `smoothstep`, geometry, `mix` and `cross` stay, and at `.fast` nothing is marked.
  What no single operation states, the denormals and SPIR-V's float execution modes, stays the entry point's.
  How a route keeps the guarantee of a scope narrower than its entry point is its own.
* **EMIT-301** SGL's own DXIL and SPIR-V fold what lowering leaves of constants as EVAL-153 says, the same on both.
  At every level a 32-bit float's `+`, `-`, `*`, `/` and negation is one IEEE operation of floats.
  A conversion of a constant to a float of any width is rounded once to nearest from its exact value, at every level too.
  F1 has folded a transcendental of literals on the tree at every level (LEGAL-58); one lowering leaves of constants folds at `.fast` alone.
  At `.fast` a builtin folds through SGL's soft maths, as precisely as a target states, and an operation of a known zero or one, or a product of constants that cancel, is the other operand.
  A division by a constant is a product by its reciprocal, as EMIT-305 says.
  A text route leaves what the tree has to its target's compiler.
  DXC folds a transcendental of a literal at every level from its host's maths, as EVAL-153 allows, so its last bit may differ from SGL's own fold.
* **EMIT-305** SGL's own DXIL and SPIR-V write a float division by a constant as a product by its reciprocal, the same on both ([why](why/emitting.md#emit-305)).
  The reciprocal is `1 / c` of each lane `c` of the divisor, rounded once to nearest in its type, a `half`'s, a `float`'s or a `double`'s, from the exact value, as EVAL-153 folds.
  A divisor is constant where it is after EMIT-301's folds: a literal, a `const`, an inlined call's argument bound to one, or a vector of such.
  A vector's lanes may differ: `v / float3(3.0, 5.0, 7.0)` is `v * float3(r3, r5, r7)`, each lane's reciprocal rounded on its own.
  At `.fast` and `.specials` every such divisor takes it.
  At `.precise` and `.ieee` only an exact one does: a power of two, whose reciprocal is exact, so the product is the quotient to the bit, a zero's sign, a NaN and an infinity included.
  `v / 4.0` is `v * 0.25` at every level, and `v / 5.0` stays a division at `.precise` and `.ieee`.
  The division stays at every level where a lane's divisor is zero, a denormal, a NaN or an infinity, or where its rounded reciprocal is no normal number of its type.
  So a divisor past `2^126` for a float, `2^14` for a half or `2^1022` for a double stays a division.
  A vector with one such lane stays a division whole, and so does one with a lane that is no power of two at `.precise` and `.ieee`.
  A dividend that is constant too folds as one division (EVAL-153).
  A divisor that is not constant stays a division at every level, `x * (1 / y)` written by neither route: DXIL's carries the level's flags and SPIR-V's `OpFDiv` its marks (EMIT-281).
  An integer's division never takes this form, and SGL has no division of a matrix.
  A text route writes the division, and its target's compiler decides, so the routes may differ there.
  DXC writes the product at `.fast`; from `-Gis` on, which the text routes pass from `.specials` on, it keeps every division but a power of two's on DXIL.
  The interpreter keeps a float's exact meaning (EVAL-6): the quotient.
* **EMIT-306** SGL's own DXIL and SPIR-V write a float comparison of an integer converted to a float with a constant as a comparison of the integer, at every level ([why](why/emitting.md#emit-306)).
  `float(i) <= c` is `i <= floor(c)`, `float(i) < c` is `i < ceil(c)`, `float(i) >= c` is `i >= ceil(c)` and `float(i) > c` is `i > floor(c)`.
  `float(i) == c` is `i == c` where `c` is an integer, and false where it is not; `!=` is its negation.
  The constant may stand on either side: `c < float(i)` is `float(i) > c`.
  The integer is signed or unsigned, a `short` or `ushort` to a `half`, an `int` or `uint` to a `float`, a `long` or `ulong` to a `double`, and the comparison a scalar's.
  The constant is finite, no denormal, and within `2^p` of zero, `p` the float's significand bits: `|c| < 2^11` for a half, `2^24` for a float and `2^53` for a double.
  A bound past the type's integers decides the comparison: `float(u) < -0.5` of a `uint` is false, and `float(u) >= -0.5` true.
  A NaN, an infinity, a denormal, a constant at or past `2^p`, and a vector's comparison stay as they are.
  A text route writes the comparison as the source has it, and its target's compiler decides.
  The interpreter keeps the float comparison, which this form equals.
* **EMIT-282** At `.precise` and `.ieee`, a float converted to a narrower float is written where the device's driver cannot fold it with a conversion back ([why](why/emitting.md#emit-282)).
  It is so where `has(.float_round_trip_workaround)` holds, which sg's vulkan backend grants where the driver is Mesa's; elsewhere a conversion is written as it is.
  SGL's own SPIR-V decorates that `OpFConvert` `NoContraction`.
  HLSL for vulkan writes a conversion to a half as `float16_t(f16tof32(f32tof16(x)))`, which DXC writes as a pack and an unpack, and leaves a conversion to a float as it is.
  An entry point at those levels that uses halves or doubles consults the feature, so a bake keeps one variant for the devices that have it.
* **EMIT-307** SGL's own SPIR-V writes a table whose rows hold a three-lane member followed by a scalar one a row at a time, where the device's driver needs it ([why](why/emitting.md#emit-307)).
  It is so where `has(.float3_table_workaround)` holds, which sg's vulkan backend grants on NVIDIA hardware after release 610.88.
  There the table's `Private` variable takes no initializer, and the entry point stores each row through an access chain before its body.
  Every other table, and every table elsewhere, keeps its initializer; an entry point whose SPIR-V holds such a table consults the feature.
* **EMIT-186** HLSL writes `!=` of float or half lanes as `!(a == b)`, and a whole vector's as `any(!(a == b))`, which is true where either is a NaN.
  DXC lowers HLSL's own float `!=` to SPIR-V as `OpFOrdNotEqual`, false for a NaN, where DXIL's is unordered; the negated `==` is unordered on both.
  WGSL and MSL write `!=`, which is unordered in both.
* **EMIT-210** HLSL writes an unbounded binding array (CHK-490) as `name[]`, at the register or vulkan binding its slot gives, and the pipeline layout leaves its range open.
* **EMIT-211** An entry point that needs `unbounded_binding_arrays` is `target-lacks-feature` in WGSL, which has no binding arrays.
  MSL takes no unsized member in an argument buffer, so an unbounded array's slot is a `constant <name>_table*` to a table its group sizes.
  The table is its element count, then `entries[1]` its elements are read through, then each element's byte length, which a length reads (EMIT-195).
* **EMIT-195** HLSL reads a buffer's length (CHK-460) through `GetDimensions`, in a helper per buffer, and WGSL through `arrayLength`, four bytes per word of a `bytes`.
  A Metal buffer is a pointer, so each argument buffer ends in `uint sgl_lengths[n]`, one per slot, which sg fills with the byte length of each slot's buffer view.
  MSL reads a buffer's length as its slot's entry, plus the element of a binding array, divided by the element's size, and a `bytes`' as the entry itself.
  An element of a binding array takes a helper with the index as its parameter, and one per mark, since `NonUniformResourceIndex` must stand inside it.
* **EMIT-196** Neither MSL nor DXIL carries a 64-bit value between stages, so on `hlsl-dx12` and MSL a link's 64-bit scalar crosses as a `uint2` of its words.
  A two-vector crosses as a `uint4`, each low word first, and either keeps the member's one location.
  A three- or four-vector crosses as two `uint4`s at its two locations, the second holding its last one or two lanes; a three-vector's last two words are zero.
  The member is declared as its piece `<name>_0`, and an array of them as one per element, as EMIT-174 declares a link's array.
  A write splits the value, through `asuint` for a double in HLSL and `as_type` in MSL, and a read joins the words back, so the program never sees them.
  SPIR-V carries the value itself, so `hlsl-vulkan` writes it as declared, a three- or four-vector at the first of its two locations.
* **EMIT-218** MSL writes a buffer's `atomic[ulong]` as `atomic_ulong`, and its `min` and `max` as `atomic_min_explicit` and `atomic_max_explicit`, which give nothing back.
  So each stands as a statement alone, and an MSL compile whose program reads what one gave back is `target-lacks-feature`.
  HLSL writes a workgroup memory's 64-bit atomic as a `groupshared` `int64_t` or `uint64_t` under the same `Interlocked*` calls as a buffer's.
* **EMIT-219** On dx12 a double's maths (CHK-458) is the SGL of `core.sgl`, over a double's bits (CHK-517), its arithmetic and `fma` ([why](why/emitting.md#emit-219)).
  DXIL has no double `sqrt`, rounding or root, and DXC hands a double to its own `sqrt` or `floor` as a float, so neither dx12 route calls a target's.
  `sqrt` and `inverse_sqrt` start from the float `inverse_sqrt` of the mantissa brought to 1 to 4, take two Newton steps, and `sqrt` corrects by the residual `fma` gives.
  A rounding clears the fraction's bits, so `trunc`, `floor`, `ceil`, `round` and `fract` are exact there.
  `sign` and `saturate` are HLSL's own, which take a double.
* **EMIT-256** A double's maths is one SGL body per function in `core.sgl`, which chooses by `target_api` (CHK-426) what it lowers to ([why](why/emitting.md#emit-256)).
  dx12 takes EMIT-219's bodies, on both its routes.
  vulkan takes GLSL.std.450's own on a double, on both its routes: `Trunc`, `Floor`, `Ceil`, `RoundEven`, `Fract`, `Sqrt` and `InverseSqrt`.
  The native SPIR-V route writes them as instructions, and `hlsl-vulkan` as functions of DXC's inline SPIR-V the text declares, `sgl_spirv_floor` and its siblings, since DXC's own take a float.
  So the two routes of one API compute alike, and the two APIs need not.
  The interpreter runs EMIT-219's bodies, except that `sqrt`, `inverse_sqrt` and `smoothstep` take its own answer where the language is `.sgl` (EVAL-108).
* **EMIT-255** HLSL writes a double's bits (CHK-517) as functions of the text, `sgl_double_bits` over `asuint` and `sgl_double_from_bits` over `asdouble`.
  `asuint` hands a double's words to two out parameters, which no expression can take.
  A native route bitcasts: SPIR-V's `OpBitcast` between a double and a `uint2`, and DXIL's `splitDouble` and `makeDouble` (EMIT-196).
* **EMIT-258** SPIR-V's atomics of workgroup memory state `Workgroup` scope, and every other `Device`.
  A 64-bit atomic store of workgroup memory is an `OpAtomicExchange`, and a load an `OpAtomicOr` of 0, as DXC writes them.
  AMD's vulkan driver reads wrong after the plain forms: [bug-sgl-amd-vulkan-shared-64-bit-atomic-load-store](../../issues/bug-sgl-amd-vulkan-shared-64-bit-atomic-load-store.md).
* **EMIT-259** Every target writes an `affine3` in GPU memory as CHK-518's three rows.
  HLSL declares it `row_major float3x4`, and a buffer of them holds each in a struct of one field: DXC's DXIL drops a `row_major` written in a buffer's template.
  WGSL's `mat3x4f` and MSL's `float3x4` hold the rows as their own columns.
  Where a packed layout holds its scalars apart, they are the rows one after the other, on every target.
  A native route holds it as a matrix of three `float4` columns, one per row, at a stride of 16, which SPIR-V decorates `ColMajor`, as DXC does for HLSL's `row_major float3x4`.
* **EMIT-254** `fma` is each target's own: HLSL's `fma` of a double and `mad` of a float or a half, and WGSL's and MSL's `fma`.
  A native route writes DXIL's `dx.op.fma` of a double and `dx.op.fmad` of the others, and SPIR-V's GLSL.std.450 `Fma`, as DXC writes them.
  Only a double's on DXIL is stated to round once, as HLSL's documentation of `fma` says, and every other may round the product first.
  `mad` and `dx.op.fmad` are free to fuse or not, and Vulkan's precision table states `Fma` as a multiply followed by an add, so a vulkan double may round twice too.
  WGSL states `fma` as `e1 * e2 + e3`, and nothing here relies on MSL's rounding once.
* **EMIT-225** `hlsl-vulkan` writes a hit object (CHK-434) and every reordering (CHK-433) as `SPV_EXT_shader_invocation_reorder`'s instructions, since DXC lowers none of HLSL's to SPIR-V.
  Each instruction is a function of DXC's inline SPIR-V the text declares ahead of the entry point, and a hit object is `vk::SpirvOpaqueType<5313>`, SPIR-V's `OpTypeHitObjectEXT`.
  An instruction that hands a payload over takes a variable of the ray-payload storage class, one per payload type, which the call fills before and reads back after.
  A reordering trace is one `OpHitObjectTraceReorderExecuteEXT`, and `maybe_reorder` is `OpReorderThreadWithHintEXT`.
  A hit object's `let` declares nothing: SPIR-V forbids loading or storing a hit object, so the `let` names the variable its trace filled.
  That variable is a `Function` pointer to the type, which is how the instructions take a hit object, and all a module may do with it.
  A parameter holding one is the same name, since a call is inlined with its arguments standing in, so a hit object handed to a function is no copy.
  What would be a copy, CHK-516 refuses before any text: DXC would lower it to `OpLoad` and `OpStore`, which `spirv-val` and the validation layer accept and a driver may crash on.
  `sgl hit object spirv` in slib's tests reads DXC's module word by word to hold this, every path at `-O3` and `-Od`, and every raygen of the repo that reorders.
* **EMIT-229** A compute stage whose workgroup memory LEGAL-69 shadows declares the shadow `sgl_written`, a `uint` atomic word per 32 scalars, beside that memory.
  A word of the shadow is `sgl_written[w]`, and the prologue that clears it, or zeroes workgroup memory under `define`, is statements LEGAL-71 wrote.
  WGSL has none, since WebGPU's workgroup memory starts at zero, the shadow's included.
  An invocation's index is its `@local_thread_index` where the stage takes one, and a parameter legalize adds where it does not.
* **EMIT-136** HLSL writes a ray-tracing stage as a library export named by its kind, `[shader("closesthit")]` over `void`, whose payload is an `inout` parameter.
  A triangle closest hit or any hit takes `BuiltInTriangleIntersectionAttributes` too.
  An any hit's decision ends the stage: `ignore` is `IgnoreHit()`, `accept_and_end_search` `AcceptHitAndEndSearch()`, and `accept` a plain `return`.
  A trace of a ray type is `TraceRay` over a `RayDesc`, and a callable's call is `CallShader`.
* **EMIT-137** A payload is a `[raypayload]` struct, and each field states which stages read and write it, `read(caller, closesthit) : write(miss)` ([why](why/emitting.md#emit-137)).
  They are inferred from every entry point of the module: a stage reads and writes what its payload parameter does.
  A caller reads and writes what every local of the payload's type does, in an entry point that traces the type: wider than the one local it traces with, and never narrower.
  A payload a stage hands on to a trace or a callable is read and written by that stage, since what the nested shaders write must survive its exit.
  A stage that writes a field reads it too, since a write on some paths keeps the rest, and whatever some stage writes the caller reads, and the reverse.
  A payload type that a pipeline with `.host` groups traces, or that no pipeline of the module traces, states the widest access instead.
  SGL's own DXIL states the same access in `!dx.dxrPayloadAnnotations`, field for field as DXC writes it for the text.
  An intersection's report is `ReportHit(t, 0, attributes)` where it hits, and a procedural record's shaders take the attributes as a parameter of their own.
* **EMIT-139** MSL writes a pipeline as a kernel that intersects and then calls through sg's tables ([why](why/emitting.md#emit-139)).
  Every function of the pipeline agrees on the shapes below, since each is compiled apart.
  * The raygen is a `kernel`, which takes the argument buffers, sg's tables at `[[buffer(3)]]` and each instance's hit-group offset at `[[buffer(5)]]`.
  * A miss, a closest hit and a callable are `[[visible]]` functions of one signature: the payload as `uint4` words, a hit record but for a callable, and an `sgl_context`.
    The context carries the argument buffers, the inline constants, the tables and the launch, and the function binds each to a local.
  * An any hit is an `[[intersection(triangle, triangle_data, instancing, world_space_data)]]` function.
    It answers whether it accepts and whether the search goes on, and writes the payload back into the ray data.
    `accept_and_end_search` accepts and ends the search through `[[continue_search]]`.
  * A procedural record is its traversal entry point (CHK-345), an `[[intersection(bounding_box, triangle_data, instancing, world_space_data)]]` function.
    Where its fused any hit decides `accept_and_end_search`, its result ends the search the same way.
  * A trace is the kernel's own `intersector`, configured from the ray flags, then the miss or the closest hit through the tables.
    The closest hit's record is the instance's offset plus the geometry index times the multiplier plus the contribution, as DXR finds it.
  * The ray data holds as many words as the largest payload of the set, so every shader of a pipeline agrees on it.
    The set is the one of the pipeline or the hit group holding the shader, and one it traces only where none holds it.
    A shader that traces or stands in traversal, held by two whose sets' payloads differ, is `ray-data-conflict`, since one text cannot agree with both.
  * Every table, intersection function and intersector carries `world_space_data`, the tag under which Metal hands over the instance's transforms.
    A closest hit's object ray is the world ray through the world-to-object transform.
  * Every one closes its tags with `sgl_motion`, which a file that traces defines once after `<metal_raytracing>`.
    A compile with `software_trace` defines it as `, instance_motion, primitive_motion`, and every other compile as nothing.
    `sgl_motion_time(t)` beside it passes a trace's time to `intersect` under the tags, and nothing where there are none.

### What each target writes of a query

| SGL | HLSL (DXIL) | SPIR-V | MSL | WGSL | interpreter |
|---|---|---|---|---|---|
| `let q = world.query(r, flags = f, mask = m)` | its arguments, evaluated once | the same | the same | the same | the same |
| `for c in q.candidates:` | `RayQuery<f> q;` `q.TraceRayInline(world, f, m, desc)` (`dx.op.allocateRayQuery`, `rayQuery_TraceRayInline`), `while (q.Proceed())` | `OpVariable` of `OpTypeRayQueryKHR`, `OpRayQueryInitializeKHR`, `OpRayQueryProceedKHR` | `intersection_query<instancing, triangle_data> q;` `q.reset(ray, world, m, params)`, `while (q.next())` | the emulated walk's loop | the walk's loop |
| `c.is_triangle` | `q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE` | `OpRayQueryGetIntersectionTypeKHR` (candidate) `== 0` | `q.get_candidate_intersection_type() == intersection_type::triangle` | the walk's | the walk's |
| `c.instance_id` | `CandidateInstanceID()` | `OpRayQueryGetIntersectionInstanceCustomIndexKHR` | `get_candidate_user_instance_id()` | the pool's | the pool's |
| `c.instance_index` | `CandidateInstanceIndex()` | `OpRayQueryGetIntersectionInstanceIdKHR` | `get_candidate_instance_id()` | the pool's | the pool's |
| `c.geometry_index`, `c.primitive_index` | `CandidateGeometryIndex()`, `CandidatePrimitiveIndex()` | `…GeometryIndexKHR`, `…PrimitiveIndexKHR` | `get_candidate_geometry_id()`, `get_candidate_primitive_id()` | the pool's | the pool's |
| `c.t`, `c.barycentrics`, `c.is_front_face` | `CandidateTriangleRayT()`, `…Barycentrics()`, `…FrontFace()` | `OpRayQueryGetIntersectionTKHR`, `…BarycentricsKHR`, `…FrontFaceKHR` | `get_candidate_triangle_distance()`, `…barycentric_coord()`, `is_candidate_triangle_front_facing()` | the walk's | the walk's |
| `c.is_opaque` | `!CandidateProceduralPrimitiveNonOpaque()` | `OpRayQueryGetIntersectionCandidateAABBOpaqueKHR` | `!is_candidate_non_opaque_bounding_box()` | the pool's | the pool's |
| `c.t_min`, `c.t_current` | the ray's `t_min`; `CommittedRayT()` where something is committed, else the ray's `t_max` | the ray's `t_min`; `OpRayQueryGetIntersectionTKHR` (committed) likewise | the ray's `t_min`; `get_committed_distance()` likewise | the walk's | the walk's |
| `c.object_ray`, transforms | `CandidateObjectRayOrigin()`, `…Direction()`, `CandidateObjectToWorld3x4()`, `CandidateWorldToObject3x4()` | `…ObjectRayOriginKHR`, `…ObjectRayDirectionKHR`, `…ObjectToWorldKHR`, `…WorldToObjectKHR` | `get_candidate_ray_origin()`, `…direction()`, `get_candidate_object_to_world_transform()`, `…world_to_object_transform()` | the pool's | the pool's |
| `c.commit()` | `CommitNonOpaqueTriangleHit()` | `OpRayQueryConfirmIntersectionKHR` | `commit_triangle_intersection()` | the walk's | the walk's |
| `c.commit(t)` | the range test, `CommitProceduralPrimitiveHit(t)` | the range test, `OpRayQueryGenerateIntersectionKHR` | the range test, `commit_bounding_box_intersection(t)` | the range test, the walk's | the walk's |
| `break`, `return` out of the loop | `Abort()` and the exit | `OpRayQueryTerminateKHR` and the exit | `abort()` and the exit | the walk's end | the walk's end |
| `q.hit` | `CommittedStatus()`, `CommittedRayT()`, `CommittedInstanceID()`, … | `OpRayQueryGetIntersectionTypeKHR` (committed) and the committed reads | `get_committed_intersection_type()`, `get_committed_distance()`, `get_committed_user_instance_id()`, … | the walk's | the walk's |

WGSL writes the emulated form until WebGPU ships a ray query.
The gpuweb ray-query proposal (PR #11056) as it stands maps the rows above onto its own calls.
They are `rayQueryInitialize`, `rayQueryProceed`, `rayQueryCommitCandidate`, `rayQueryTerminate` and `rayQueryGetCommittedIntersection`.
Those names were taken from a brief and not checked against the PR, and they change with it.
MSL's user instance id is the one a pipeline's hit already reads through `[[user_instance_id]]`, which sg's instance descriptors carry.

## Subgroups, coherence and image atomics

* **EMIT-146** A subgroup operation is the target's own, by the table below, with its lane converted to the target's lane type.
  HLSL writes an inclusive prefix as the exclusive one combined with the invocation's own value, and a shuffle by an offset as `WaveReadLaneAt` of the lane it computes.
  Its bitwise reductions take unsigned integers alone, so one of `int`s reduces them as `uint`s and converts back.
  MSL's ballot is 64 bits, which fill the low two components of the `uint4`.
* **EMIT-147** `@subgroup_size` and `@subgroup_invocation_id` are `WaveGetLaneCount()` and `WaveGetLaneIndex()` in HLSL, read into locals at the top of the entry point.
  WGSL takes them as `@builtin(subgroup_size)` and `@builtin(subgroup_invocation_id)`, and MSL as `[[threads_per_simdgroup]]` and `[[thread_index_in_simdgroup]]`.
* **EMIT-148** `hlsl-dx12` writes `@preferred_subgroup_size(n)` as `[WaveSize(4, 128, n)]`, the range form with `n` preferred, which every dx12 device runs ([why](why/emitting.md#emit-148)).
  It does so under the `native` fill of `wave_size`, the default, since the range form is Shader Model 6.8's; under its `none` fill the text states nothing (EMIT-265).
  SGL's own DXIL states no subgroup size under either.
  No other text states it: the preference reaches the host beside the text, as a kernel's shape does in MSL (EMIT-59).
  sg's vulkan backend asks the pipeline for subgroups of `n` where the device runs that size in a compute stage, and WGSL and MSL have no way to ask.
* **EMIT-279** A subgroup operation that sees the invocations reaching it, as CHK-561's rounds do, is written so that no target moves it out of its loop.
  A vulkan text then states `MaximallyReconvergesKHR`: SGL's own SPIR-V as an execution mode, and its HLSL by opening the entry point with `vk::ext_execution_mode(6023)`.
  SGL's own DXIL writes a break out of a loop whose blocks hold a subgroup operation as DXC does, as a branch on `@dx.break.cond`.
  That branch leaves, or else goes back into the loop, which it never does, so the blocks the break runs stay the loop's.
  A driver runs what follows a loop once every invocation has left it, and would otherwise run them over the whole subgroup.
  Such a program keeps its structure through DXIL's passes, which every other gives up for shorter code.
* **EMIT-149** `workgroup_uniform_load(m)` is `workgroupUniformLoad(&m)` in WGSL.
  HLSL and MSL write the workgroup barrier of EMIT-131, read `m` into a local, and write the barrier again ([why](why/emitting.md#emit-149)).
* **EMIT-150** A `@coherent` member is `globallycoherent` in HLSL, which DXC writes as SPIR-V's `Coherent` for vulkan.
  In MSL, from 3.2, a buffer's pointer carries `coherent(device)`, and a texture takes `memory_coherence_device` as its last template argument.
  An argument buffer's field takes no `coherent` qualifier, which is why the two differ.
  The barrier that publishes its writes is EMIT-131's, which is device-scoped in HLSL; WGSL lacks `device_coherence` (EMIT-109).
  MSL's `threadgroup_barrier` orders memory within the threadgroup alone, so an entry point holding a `@coherent` member follows a `storage_barrier` or a `texture_barrier` with a device-scoped fence.
  That fence is `atomic_thread_fence(mem_flags::mem_device, memory_order_seq_cst, thread_scope_device)`, or `mem_texture` for the texture barrier.
* **EMIT-151** An image subscript is the `load` or the `store` it stands for (CHK-367), and a compound assignment through one evaluates its coordinates once and loads the texel once.
  A thread sees its own store to a `read_write` texture in MSL only after `img.fence()`, where HLSL and WGSL order one invocation's own accesses.
  So MSL writes `img.fence();` behind every store to an image the entry point also reads.
  An `@atomic` image is the plain integer image in HLSL, and its texel's update is `InterlockedMax(img[xy], v, before)`, read back as a buffer atomic's is (EMIT-120).
  MSL makes it a `read_write` texture and calls its own methods, `img.atomic_fetch_max(xy, v)`, `atomic_load` and `atomic_store`, from MSL 3.1.
  WGSL lacks `image_atomics` (EMIT-109).
* **EMIT-152** An option is written as the value the compile gave it, a literal, as every `const` is: no text names an option, and none uses its target's specialization constants.
  A branch CHK-356 removes is in no text.

| SGL | HLSL | WGSL | MSL |
|---|---|---|---|
| `subgroup_all`, `subgroup_any` | `WaveActiveAllTrue`, `WaveActiveAnyTrue` | `subgroupAll`, `subgroupAny` | `simd_all`, `simd_any` |
| `subgroup_ballot` | `WaveActiveBallot` | `subgroupBallot` | `simd_ballot` |
| `subgroup_elect` | `WaveIsFirstLane` | `subgroupElect` | `simd_is_first` |
| `subgroup_add`, `subgroup_mul` | `WaveActiveSum`, `WaveActiveProduct` | `subgroupAdd`, `subgroupMul` | `simd_sum`, `simd_product` |
| `subgroup_min`, `subgroup_max` | `WaveActiveMin`, `WaveActiveMax` | `subgroupMin`, `subgroupMax` | `simd_min`, `simd_max` |
| `subgroup_bit_and`, `subgroup_bit_or`, `subgroup_bit_xor` | `WaveActiveBitAnd`, `WaveActiveBitOr`, `WaveActiveBitXor` | `subgroupAnd`, `subgroupOr`, `subgroupXor` | `simd_and`, `simd_or`, `simd_xor` |
| `subgroup_exclusive_add`, `subgroup_exclusive_mul` | `WavePrefixSum`, `WavePrefixProduct` | `subgroupExclusiveAdd`, `subgroupExclusiveMul` | `simd_prefix_exclusive_sum`, `simd_prefix_exclusive_product` |
| `subgroup_inclusive_add`, `subgroup_inclusive_mul` | the exclusive one, then `+ x` or `* x` | `subgroupInclusiveAdd`, `subgroupInclusiveMul` | `simd_prefix_inclusive_sum`, `simd_prefix_inclusive_product` |
| `subgroup_broadcast`, `subgroup_broadcast_first` | `WaveReadLaneAt`, `WaveReadLaneFirst` | `subgroupBroadcast`, `subgroupBroadcastFirst` | `simd_broadcast`, `simd_broadcast_first` |
| `subgroup_shuffle` | `WaveReadLaneAt` | `subgroupShuffle` | `simd_shuffle` |
| `subgroup_shuffle_xor`, `_up`, `_down` | `WaveReadLaneAt` of the lane `WaveGetLaneIndex()` gives | `subgroupShuffleXor`, `subgroupShuffleUp`, `subgroupShuffleDown` | `simd_shuffle_xor`, `simd_shuffle_up`, `simd_shuffle_down` |
| `quad_swap_x`, `quad_swap_y`, `quad_swap_diagonal` | `QuadReadAcrossX`, `QuadReadAcrossY`, `QuadReadAcrossDiagonal` | `quadSwapX`, `quadSwapY`, `quadSwapDiagonal` | `quad_shuffle_xor` by 1, 2 and 3 |
| `quad_broadcast` | `QuadReadLaneAt` | `quadBroadcast` | `quad_broadcast` |
| `quad_any`, `quad_all` | dx12 `sgl_quad_any` and `sgl_quad_all`, the bit or-ed or and-ed over `QuadReadAcrossX`, `Y` and `Diagonal`; vulkan `QuadAny` and `QuadAll` | none: `target-lacks-feature` | `quad_any`, `quad_all` |

## Layout

Every value in GPU memory — a constant block or a buffer's element — is placed by one rule, the same on every target.
**The rule is the one that loads fastest**: every vector aligned to its size, so every target reads it whole ([why](why/emitting.md#emit-110)).
Where a host struct needs what C++ would place instead, `@padding(.none)` asks for it (CHK-369), and nothing else does.
The C++ struct a package generates is that layout byte for byte, padding included, so the host copies it in as it is.
**That struct is the only thing the host may rely on**: without an annotation, where a member lands is the compiler's choice (EMIT-116).

* **EMIT-110** A value in GPU memory stands at its **natural alignment**: a scalar at its size, a 2-vector at twice that, a 3- or a 4-vector at four times that, and a matrix at its column's.
  So a `float3` starts at a multiple of 16 and takes 12 bytes, and a scalar that follows it fills its tail.
  A 16-bit value is aligned likewise, at 2, and a `half3` at 8.
  A struct aligns to its most aligned member, and its size is where its last member ends, rounded up to that alignment.
  In a constant block a nested struct also starts a 16-byte row, and what follows it starts the next one.
  A constant block's own size is where its last member ends.
  No vector crosses a 16-byte row, so a constant buffer read by rows reads each one from one.
* **EMIT-111** A buffer's element is placed by EMIT-110, and the buffer strides by the element's size.
  A builtin element's size is rounded up to its alignment too, so `buffer[float3]` strides by 16, and CHK-381 holds every stride to whole 4-byte words.
  Such a buffer states that it means it, `@padding(.natural)`, wherever its stride is not its host type's (CHK-532).
  The host writes such an element as `slib::gpu_padded<tg::vec3f, 16>`.
* **EMIT-275** A struct with cases is one struct to every target, its **carrier**.
  Its members are its common fields in field order, its tag where CHK-544 gives it one, and its variant region's words, `_w0` on, each a `uint`.
  The tag stands in the first four-byte hole its common fields leave by EMIT-110, and after them where none does, so it moves no common field.
  A variant field is the bits of its words: a 32-bit scalar one word, a 16-bit one the low half of one, a vector by its lanes, a struct by its members and an array by its elements, in order.
  A field's words are the first every leaf that holds it leaves free, so a field of a case has one place in every leaf below it.
  The fields `@cases` shares are placed first, and each case's before those of the cases it holds.
  `describe` reports a memory struct's cases and variant fields.
  From them slib's generator writes each case's `is_` test, an accessor and a setter per variant field, and a factory per leaf a constructor builds.
  A variant field of a struct or an array is its leaves packed, which its host type's layout is not, so its accessor copies it leaf by leaf, by the paths `describe` reports.
* **EMIT-112** Each target is made to follow the rule ([why](why/emitting.md#emit-112)).
  WGSL's storage rule is this one, and its uniform rule too, so WGSL writes every root as it is.
  MSL's is this one but for a 3-vector, which takes 16 bytes there: a 3-vector whose tail holds a value is its `packed_` type in the root's memory form (EMIT-62).
  HLSL packs a structured buffer as C++ does and a constant buffer within its rows, so it writes a padding field into each gap the rule leaves, a struct's tail included.
  A struct written so is declared with its padding wherever it stands, and a local of it is zeroed before its members are assigned, since DXIL refuses to store an undefined value.
  A buffer of 3-vectors is a one-field memory form in HLSL, its padding a second field.
  `hlsl-vulkan` also states every offset, which sg's vulkan backend admits by requiring `scalarBlockLayout`.
* **EMIT-113** A memory form is one struct of the root's builtin values in memory order, with padding fields where the layout leaves room.
  A value the target places at its offset natively is a field of its own type.
  A vector that it does not is split into scalar fields in WGSL, and is its `packed_` type in MSL; a matrix is split into its scalars.
  A read of a value rebuilds it from its fields, and a write stores each field; a whole struct is stored once into a local, then field by field.
* **EMIT-114** A struct has one layout, so every binding places it by one rule: in a constant block, in a buffer's element, packed in either, never two of them.
  A struct placed by two is `layout-conflict`.
  A struct with a target layout (CHK-522) places its fields in another order per compile, and each compile places that order by this one rule.
* **EMIT-115** `@no_padding` on a struct or on a binding makes a gap before any of its members `padding-forbidden`, and the detail says where.
  The rest of a block's last row follows no member, so it is no gap.
* **EMIT-116** A layout carries no guarantee without an annotation that asks for one ([why](why/emitting.md#emit-116)).
  The compiler may place members in another order than they are declared, to pack them tighter.
  Host code reaches GPU memory through the generated struct, never through offsets or an order it assumed.
* **EMIT-153** *Retired:* `@layout(.hlsl)` promised HLSL's constant-buffer packing, which no rule places by any more.
* **EMIT-154** A binding marked `@padding(.none)` has its constant block placed as a C++ compiler places a struct of the generated host types ([why](why/emitting.md#emit-154)).
  Each value stands at the next multiple of its scalar's size, in declaration order, and that layout is promised: the compiler never reorders it.
  A struct's size is rounded up to its alignment, a `float3` takes 12 bytes, and no row rule applies.
  Every target writes the block as its memory form (EMIT-113), and in every target a vector the layout lets cross a 16-byte row is split into scalars.
  `hlsl-vulkan` states every field's offset.
  `hlsl-dx12` states none: each field fits its row and padding fills each gap, so its own packing lands every field there ([why](why/emitting.md#emit-154)).
  A struct member of such a block is `unsupported` for now, and so is an array C++ places anywhere but at a multiple of 16 bytes.
* **EMIT-164** An array in a constant block, whose element takes whole 16-byte rows (CHK-291), starts a row and holds its elements back to back.
  Every target places it so natively, so a memory form holds it as one field of the array type, and a read takes it in place: a runtime index needs no copy.
  The host holds it as a `cc::fixed_array` of the element's host type.
* **EMIT-165** A computed `const` array (CHK-219) is bound once per tree to a local of its name, at the start of the tree's body, and every read of it indexes that local.
  A target writes a constructed array whole wherever it stands, so read in place it would be written once per index: S2H's 192-word font table reached 1.5 MB of text.
  A vector, a matrix or a struct const is written where it is read, since it is no larger than the expression that reads it.
* **EMIT-169** HLSL holds an array of 3-vectors in GPU memory as one of 4-vectors, which a structured buffer strides by 16 as a constant buffer does ([why](why/emitting.md#emit-169)).
  An element reads as its first three lanes, `a[i].xyz`, and is written through them.
  A read of the whole array rebuilds it into a local element by element, and a write of it stores each element so.
  A struct that stands in memory declares the 4-vectors as its field, so this holds wherever the struct is.
* **EMIT-170** MSL declares a 3-vector of a struct in GPU memory as its `packed_` type where the next member sits in its tail ([why](why/emitting.md#emit-170)).
  A padding field keeps it at its offset, since a packed vector aligns to its scalar alone, and `alignas` keeps the struct's own alignment.
  A read converts it back, `float3(s.color)`, and a write converts into it implicitly.
  So the struct is placed as SGL places it wherever it stands, in an array too, and a buffer of it needs no memory form.
  A constant block's own members are declared the same way, so MSL writes a memory form only for `@padding(.none)`.
* **EMIT-172** A constant block's array marked `@padding(.every_element)` takes a 16-byte row per element ([why](why/emitting.md#emit-172)).
  Every target declares it as an array of 4-vectors of the element's scalar.
  An element reads as its own lanes, `a[i].x` or `a[i].xy`, and a read of the whole array rebuilds it into a local element by element.
  The host writes each element as `slib::gpu_padded<T, 16>`.
* **EMIT-173** How each expression that reaches GPU memory is spelled is decided once per entry point and target, before any text is written ([why](why/emitting.md#emit-173)).
  What the target holds is the value itself, a widened `mat3` (EMIT-168), a widened array (EMIT-169, EMIT-172), or a packed tail (EMIT-170).
  An assignment's place, the objects a write through it reaches, and an array indexed in place are spelled as held; every other read converts back.
* **EMIT-174** A vertex input and a stage link declare a matrix member as a member per column, and an array member as a member per element ([why](why/emitting.md#emit-174)).
  A vertex input's piece `i` has its member's semantic at index `i`, `FRAME0`, and the host's layout names it the same way: one attribute per piece, at the member's offset plus `i` pieces.
  The pieces are named `<member>_<i>` at consecutive locations, every member after them moves on by as many, and the member's interpolation is every piece's.
  A read rebuilds the value: a matrix from its columns, an array into a local element by element, and an element at a literal index reads its piece alone.
  A write stores each piece of the value, evaluated once, and a write into one at a runtime index or through a column gathers it into a local, writes that, and stores it back.
  A struct that both crosses a stage edge this way and stands in GPU memory is `unsupported`, since the pieces are no layout that memory has.
* **EMIT-175** A `mat2` in GPU memory is its two columns back to back: 16 bytes, aligned to 8, and to a row in a constant block ([why](why/emitting.md#emit-175)).
  HLSL's constant buffer starts each column of a matrix on a row, so a constant block, and a struct that stands in one, holds a `mat2` there as one `float4`.
  A read rebuilds it through `sgl_narrow_mat2`, which the text declares wherever it reads one; a constant block is never written.
  Every other memory holds it as each target's own `mat2`, which MSL keeps on its row with a padding field.
  Under `@padding(.none)` it is 16 bytes aligned to 4, as `tg::mat2f` is: HLSL's own `float2x2` in a structured buffer, and split where another target's would not sit (EMIT-178).
  A packed constant block's `mat2` is `unsupported`, alike on every target, since HLSL's constant buffer would start each column on a row.
* **EMIT-176** MSL places a member of a struct or a block in natural memory where SGL placed it, with padding fields wherever MSL would place it sooner.
  A struct that stands in a constant block is declared `alignas(16)`, so it starts a row and an array of it strides by rows, as EMIT-110 has it.
* **EMIT-177** MSL states every layout SGL placed as `static_assert`s the Metal compiler checks ([why](why/emitting.md#emit-177)).
  One per member of a struct, a block and a memory form in GPU memory, `__builtin_offsetof(T, m) == offset`, and one per struct, `sizeof(T) == size`.
  A struct of a constant block is asserted at its size rounded up to a row, and a block at its members alone.
* **EMIT-178** A buffer element's array of builtins under `@padding(.none)` strides by its element's scalars, as C++ places it ([why](why/emitting.md#emit-178)).
  HLSL's structured buffer places it so already; WGSL and MSL declare it in the element's memory form as one field.
  That field is the target's own array where its stride and alignment match, MSL's array of `packed_` vectors where they do not, and otherwise one array of every element's scalars, back to back.
  An element of a split array reads its scalars at `k * i + c`, its index evaluated once, and a whole array reads and writes element by element.
  A packed matrix is split column by column, a `mat2` too, and an `affine3` row by row (EMIT-259).
* **EMIT-171** A packed array of structs or of arrays waits, `unsupported` alike on every target, as does a packed block's array other than EMIT-154's.
  A packed block's array of whole rows is the exception, which EMIT-154 places.
  Any other multi-dimensional array nests the natural stride: each inner array strides by its size rounded up to its alignment, and every target declares it as nested arrays.
  HLSL widens a 3-vector at any depth, `float4 dirs[2][3]`, and only the innermost element reads through its lanes.
  A `mat3` two or more dimensions deep stands in a `sgl_mat3_cell` of HLSL, one `column_major float4x3 m`, of the same 48 bytes, and is read through `.m` ([why](why/emitting.md#emit-171)).
* **EMIT-168** HLSL holds a `mat3` in GPU memory as a `column_major float4x3`, three whole rows of a constant buffer and 48 bytes of a buffer ([why](why/emitting.md#emit-168)).
  A read narrows it, `((float3x3)m)`, and a write widens a value through `sgl_widen_mat3`, which the text declares wherever it holds one.
  A struct that stands in memory declares the `float4x3` as its field, so a read of the field narrows wherever the struct is.
  An array of `mat3` is one of `float4x3`: an element narrows and widens as one `mat3` does, and a whole read or write goes element by element.
  Under `@padding(.none)` a `mat3` is HLSL's own `float3x3`, 36 bytes in a buffer; WGSL and MSL split that one into its scalars in a memory form.
* **EMIT-167** A buffer whose binding or member is marked `@padding(.none)` has its element placed as a C++ compiler places it, in declaration order, and promised.
  Each value stands at the next multiple of its scalar's size, a struct's size is rounded up to its largest scalar, and `buffer[float3]` strides by 12.
  HLSL's structured buffer packs so natively; WGSL and MSL write the element as its memory form wherever their own rule would not.

## Error kinds

| kind | reported by |
|---|---|
| `module-has-errors` | EMIT-10 |
| `unknown-entry-point` | EMIT-11 |
| `unsupported` | EMIT-12, EMIT-33, EMIT-34, EMIT-38, EMIT-39, EMIT-67, EMIT-81, EMIT-107, EMIT-128, EMIT-154, EMIT-265, EMIT-274, EMIT-284 |
| `reserved-entry-point-name` | none: retired by EMIT-21 |
| `system-value-semantic` | EMIT-32 |
| `layout-mismatch` | none: retired by EMIT-41 |
| `layout-conflict` | EMIT-114 |
| `padding-forbidden` | EMIT-115 |
| `non-finite-literal` | none: retired by EMIT-287 |
| `malformed-tree` | a flat tree the check pass does not produce |
| `not-core` | EMIT-66 |
| `too-many-groups` | EMIT-105 |
| `too-many-samplers` | EMIT-133 |
| `too-many-acceleration-structures` | EMIT-135 |
| `ray-data-conflict` | EMIT-139 |
| `flattened-for-another-target` | EMIT-283 |
| `unnumbered` | [LINK-6](linking.md#the-numbering) |
| `target-lacks-feature` | EMIT-109, EMIT-122, EMIT-206, EMIT-261 |

## Open

* GLSL, which comes through the same seam.
* The arrays EMIT-171 refuses: packed ones of structs or of arrays, and multi-dimensional ones of `mat3`.
* `@padding(.every_column)`, which would name a `mat3`'s natural 48 bytes explicitly; `.none` gives the 36 of `tg::mat3f` already.
* A packed constant block's `mat2`, which HLSL would split into its scalars across rows.
* A struct member of a `@padding(.none)` block, which HLSL would read back by building the struct in a local field by field.
* `@padding` on a struct, which would place it so wherever it stands.
* Whether an emit error becomes a diagnostic with a span; today it names a symbol and carries a detail.
* Whether the size of an inline block has to agree between targets as its offsets do; WGSL rounds it up to 16 bytes.
* How a vertex input's dx12 semantic is chosen once a member wants one that is not its name.
* How a splatted value reads once a target can take the vector whole ([checking](checking.md#open)).
* Whether the reserved words of a target hold every function of that target, or only the ones a builtin is written as.
