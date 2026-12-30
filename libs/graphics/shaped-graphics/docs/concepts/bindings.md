# Concept: bindings & compiled shaders

A [`compiled_shader`](../../src/shaped-graphics/binding/compiled_shader.hh) is a bytecode blob plus the metadata and **reflection** needed to build a pipeline and bind resources to it.
Its reflection is a flat list of [`binding`](../../src/shaped-graphics/binding/binding.hh)s — the named resource slots the shader declares.
This is the schema half of the descriptor system; the bound half is [views](views.md).
Producing a `compiled_shader` is not sg's job — it comes from shaped-shader-library (see [shaders](../shaders.md)), or is hand-authored in a test.

## The binding vocabulary is backend-agnostic

A backend-specific binding vocabulary would be HLSL/D3D12 verbatim: a bind-type enum that *is* `D3D_SHADER_INPUT_TYPE`, an address model that is HLSL's `(space, register, count)`.
sg's baseline shading language is undecided, so the vocabulary is drawn instead from concepts common to HLSL / GLSL / Slang / MSL / WGSL:

- **`binding_type`** — the kind of resource a slot expects, and the backend-agnostic replacement for `D3D_SHADER_INPUT_TYPE`.
  `constants_buffer`, `buffer`, `bytes`, `texture`, `image`, `sampler`, `acceleration_structure` — SGL's own resource types.
- **`access`** — what the shader does with the resource, an `access_mode`: `read`, `write` or `read_write`, SGL's unmarked, `out` and `mut`.
  Only an image is ever `write`, only a buffer, bytes or an image is ever written, and `is_valid_access` says which pairs exist.
  A buffer's access picks SRV or UAV; an image is a UAV whatever its access, which reaches only WebGPU's layout and the hazards.
- **`index` + `count`** — the address within the group, following SPIR-V (`binding`), WGSL (`@binding`) and Metal argument buffers.
  A D3D12 backend derives its `(register-type, register)` at layout build: register-type from the kind and access → `t`/`u`/`b`/`s`, register = `index`.
  `count == 0` is an unbounded array, which each binding group sizes — see [Array bindings](#array-bindings).
- **`group_index`** and **`space`** — the two ways a shading language namespaces that address, each optional and each reflected by the languages that have it.
  They are kept apart because only one of them is hardware-visible; the section below is what that costs a caller.
- **`block_size`** — a constants block's declared byte size, used to validate a bound view's size.
- **`visibility`** — the set of stages that declared this binding, as a `shader_stages`.
  **Empty means not known**, not "no stage": a hand-written binding that never says is treated as visible everywhere.
- **`image_format`**, **`sample_type`**, **`sampler_type`** — the three optionals a WebGPU bind group layout entry needs and dx12 and vulkan do not ask for.

## Visibility is accumulated, not reflected

A reflector reports what a shader declares, never which stage it was run for — and it does not have to, because a `compiled_shader` *is* one stage.
So a compiler calls `apply_stage_visibility` once with its own stage, and `merge_bindings` unions the bits as a pipeline's shaders are folded into one layout.
First-seen wins on every other field; visibility is the one thing the merge accumulates.

The reason to carry it at all is that **WebGPU cannot be permissive here**, where dx12 and vulkan can.
Its default limits allow *zero* storage buffers in the vertex stage, so a storage binding wrongly marked vertex-visible fails validation on a conformant device rather than merely costing something.
Vulkan consumes the real mask today — an empty set still means `VK_SHADER_STAGE_ALL` — which is what keeps the field true rather than aspirational.

**`image_format` has no source in DXC reflection.**
`RWTexture2D<float4>` declares a component type and count, not a concrete texel format, and DXIL carries no format for a typed UAV.
So an HLSL shader package states it beside the declaration, with slib's `#pragma sc format`, and the binding table generated for the package carries it as `.image_format`.
WGSL declares one itself (`texture_storage_2d<rgba8unorm, write>`), and an SGL `image_2d[.F]` member does too, so both of those paths fill it from the source.
A binding reflected by DXC alone, outside a package's table, leaves it absent.
The access mode is the same story without the pragma: WGSL and SGL state it, and HLSL's `RWTexture` is always read-write, so the HLSL path says `read_write`.

## A group index binds, a space only numbers

A **group index** is a descriptor set the hardware sees: SPIR-V's `set`, WGSL's `@group`.
Vulkan guarantees four of them, and binding a descriptor set means naming the very index the shader was compiled against — bind it elsewhere and the shader reads the wrong table.
WebGPU guarantees four as well, and four is the floor sg budgets against.
A caller gets three of them, [`sg::max_binding_groups`](../../src/shaped-graphics/fwd.hh).
The fourth is [`sg::reserved_binding_group`](../../src/shaped-graphics/fwd.hh), which is sg's own — where a backend puts what it has to emulate.
That reservation holds on every backend, not only the ones that need it.
A cap that varied per backend would be one a caller exceeds on the backend they develop against, and discovers on another.
A **space** is HLSL's `space`, and it is only a namespace for register numbers: `t0, space1` and `t0, space2` are two distinct registers.
Neither of them says anything about which descriptor table they end up in.
An arbitrary number of spaces is fine, which is exactly why a space could never stand in for a set.

So a `binding` carries whichever its language reflects, and neither is invented for it:

- **DXC reflection fills `space`** — always, even for the default space 0 — and leaves `group_index` absent.
- **SPIR-V reflection fills `group_index`**, as would any other language where the set is part of the binding.
- **A hand-written binding fills what it means.**
  Absent `space` means "this shading language has no register spaces", which is not the same as space 0.
  The structural layout hash writes a presence byte, so the two produce distinct `binding_group_layout` objects even with byte-identical root signatures, and `bind_group` compares layouts by pointer.
  HLSL always has a space, so the dx12 backend requires one and asserts on absence; a hand-written binding for it says `.space = 0` explicitly.
  Absent `group_index` means the bind slot alone decides.

A declared group index then propagates, so that it cannot be declared and quietly ignored:

- **A `binding_group_layout` inherits it from its bindings.**
  All the bindings that declare one must declare the same one — they end up in a single group, and a group is bound at a single slot.
- **A `binding_group` reaches it through its layout**, which the backend already holds to match the bind slot's schema.
- **Every backend's `bind_group` asserts the slot matches**, next to the assert that the layout matches the pipeline layout's slot at all.
  A layout that pins no group index binds anywhere, which is the HLSL path and stays free.

### An index is unique within its group

**Two bindings of one layout must not share an `index`**, whatever their spaces or types say.

The reason it needs stating is that HLSL makes the collision look normal.
`t0, space1` and `t0, space2` are two registers, and so are `t0` and `b0` — HLSL numbers registers in a space *and* in a class, so a reflected binding list routinely holds several bindings at index 0.
D3D12 keeps both namespaces and resolves them at layout build, which is why a dx12 backend never notices.

A descriptor set has neither.
SPIR-V, WGSL and Metal all number every binding of a group in one namespace, so a colliding index is not a layout those APIs can express.
The vulkan backend rejects one by name rather than leaving it to the validation layer, which reports a binding number and not which two bindings own it.

The portable rule is the one `binding`'s own documentation already implies: `index` is the address *within its group*, and two things at one address are one thing.
A layout reflected from HLSL for a Vulkan target does not hit this, because `[[vk::binding]]` annotations make the shader state its own set and binding — see [shaders](../shaders.md).

**An array binding occupies `count` indices, so unique indices alone are not enough.**
An array at index 0 with `count = 4` addresses 0, 1, 2 and 3, and a scalar binding at index 1 is then at an address the array already owns.
The metal backend writes both into the same argument-buffer slot and the second silently wins; nothing reports it on any backend.
**Space array bindings by their counts** — the rule a layout must follow, rather than a check a layout builder performs.
There is no check because a layout is built often — once per pipeline, and again per staging group.
A pairwise range test over every pair of bindings is a cost every correct layout would pay for a mistake a caller can simply not make.

## Bindings and views speak the same vocabulary

A `binding` describes what the shader *expects*, and a [`raw_view`](../../src/shaped-graphics/resource/views.hh) describes what is *bound*.
For buffer and texture kinds they line up exactly: `view_class_of(binding)` and `shape_of(binding_type)` give the `(view_class, view_shape)` a satisfying view must have.
`accepts(binding, raw_view)` is the check.
A buffer's access picks its view class, `readonly` or `readwrite`; an image is `view_class::image` whatever its access, since its view carries none.
That equivalence is what lets a binding validate a bound view with no backend involved, and it is why a binding's kind and access mirror the view's `(view_class, view_shape)` one-to-one.

### A buffer written in a dispatch or a draw is bound no other way there

**With `ctx.set_portability_checks(true)`, a buffer bound through a writable view asserts if any other view reads it in the same dispatch or draw**, whatever the ranges.
That covers a read-only or constant view in any bound group, and the vertex and index buffers of a draw.
WebGPU refuses it, so the check refuses it on every backend, for a program that must also run there.
Two writable views of one buffer are allowed, as WebGPU allows them.
A binding array is not checked, since WebGPU has none, and neither is a texture.

**The check is off by default**, because it costs every dispatch and draw; sg's own tests turn it on.
A group records the buffers it binds as it is made, so the setting has to be on before the groups it should cover are created.
A pipeline over another layout unbinds the groups, and one over the same layout keeps them, as WebGPU keeps them.
Two draws are never checked against each other: where one needs another's write, the backend splits the render pass between them, and WebGPU's usage scope ends with the pass it splits.

### A writable binding that is no array is never null

**A writable binding that is no array always holds memory: a view of 0 bytes bound to one is refused.**
A binding is writable where `binding::is_writable()` holds: a `read_write` buffer or `bytes`, and a `write` or `read_write` image.
A buffer view of 0 bytes is a null, whether its buffer is empty or the view covers no element or byte of it.
The reason is metal's: its null is address 0, and a read of the same command buffer sees what a write through it stored, where dx12 and vulkan drop the write.
Guarding every writable access in the shader instead would make every shader pay for a case with almost no use.

**An array element may be null even in a writable array**: a vacant element, or a view of 0 bytes.
A write through a null element is undefined behavior, which the application keeps its shaders from, as it keeps them from any index past what it bound.
A read-only binding takes a null anywhere.
SGL states the same rule for its `mut` and `out` members ([its bindings](../../../shaped-graphics-language/docs/spec/bindings.md#access)).

Where it is refused:

- **`create_binding_group`**, on the persistent and the transient scope, by name and by slot, refuses before any backend sees the views.
  It throws `sg::binding_group_exception` naming the binding.
- **A `staging_binding_group`** refuses such a view as a feature it lacks ([Features](#features)): nothing is written, and `try_snapshot` reports it until the binding is set again.
- **The metal backend asserts** where it would write a writable descriptor outside an array from a view of 0 bytes, which sg's own check keeps from reaching it.

NVAPI's `g_NvidiaExt` is no binding of a group, so this does not reach it: its host binds a null or a valid buffer there, as NVIDIA's header asks.

## Features

**A form some device lacks is refused where it is lacking, and refused alike on every backend.**
Some features are a grant a device may or may not make at runtime, such as `extended_image_formats`.
Others no device of a backend has at all, such as `multisampled_array_textures` on webgpu, and a compiler may refuse to write a shader needing one for that backend.

Most judgements are made before any backend sees the request, in [portability.cc](../../src/shaped-graphics/binding/impl/portability.cc), for example:

- A compiled shader whose `required_features` names a feature the device lacks, and the refusal comes at pipeline creation, for every pipeline kind.
  Empty is the portable baseline and nullopt is unknown, which is not judged: a shader read from HLSL cannot say what it needs.
  An SGL shader states it, from the `require`s its entry point needs, and `ctx.missing_features(shader)` asks before building.
- A texture with `image` usage, or an `image` binding, in a format outside `is_portable_image_format` needs `feature::extended_image_formats`.
  The portable set is core WebGPU's image formats, and the refusal comes at texture creation and at layout creation.
  A texture of a 16-bit normalized format needs it whatever its usage, since core WebGPU has no texture of one at all.
- A `read_write` image binding of a 16-bit normalized format needs `feature::readwrite_norm16_image_formats`, which no webgpu or metal device has, and the refusal comes at layout creation.
  A view of one bound to any `read_write` image binding is judged by its own format at group creation too, so a layout reflected from HLSL with no format is covered.
- A 32-bit float view bound to a `filterable_float` binding needs `feature::float32_filtering`, and the refusal comes at group creation.
  A 16-bit normalized one needs `feature::norm16_filtering`, which webgpu never has, judged the same way.
  A view of format `undefined` reads as its texture's own format, so that is the format judged.
  A binding with no `sample_type` is not judged, since a layout reflected from HLSL states none and only WebGPU reads it.
  A `staging_binding_group` judges each view it is set to, writes none it refuses, and reports the refusal from `try_snapshot` — the point it mints a group.
  Only replacing the whole binding lifts that refusal, since replacing one array element cannot tell whether it was the refused one.

The refusal is an error from each `try_` creation, and the `sg::exception` its throwing twin raises.

A feature only one backend lacks may still be judged by that backend alone, at layout creation: `readwrite_image_formats` is webgpu's to judge, because every other backend has it.

## Array bindings

An array binding is a `binding` with `count > 1`: `count` consecutive descriptors under one name — `Texture2D Texs[4]` in HLSL, and the building block of a bindless table.
`count == 0` is an **unbounded** array: each `binding_group` built from the layout holds as many elements as the views it is given, at least one.
It needs `feature::unbounded_binding_arrays`, which dx12 grants at resource binding tier 3 and vulkan with `descriptorBindingVariableDescriptorCount`.
It is the layout's last binding and takes its highest index, since vulkan sizes only a set's last binding, and it holds no sampler, constants buffer or acceleration structure.
A layout that breaks any of that is refused by `try_create_binding_group_layout`, with an error naming the binding, on every backend alike.
dx12 writes the range as an unbounded one at its table's end, and vulkan gives the binding a capacity of the device's per-stage limit, at most 65536.
A `staging_binding_group` over such a layout is given a capacity, `create_staging_binding_group(layout, n)`.
Its unbounded binding holds `n` elements, vacant until set, and every snapshot is a group of that size.
So a `bindless_array` over it is a bindless table whose size the application picks, rather than the shader; vulkan refuses a capacity past the layout's.
It is an error rather than an assert because these bindings usually come from reflecting someone's shader, which makes an unbounded array content rather than a contract violation.
See [error-handling.md](../../../../../docs/error-handling.md).
The dx12 layout builder keeps its own assert as a backstop.

Three rules distinguish an array binding from a scalar one:

- **A `named_view` supplies exactly `count` views, one per element.**
  A vacant element is the **`sg::vacant_view` marker** — no view at all.
  The backend synthesizes its **null descriptor** from the *binding* alone: access and shape from `binding_type`, a texture's dimension from `binding.texture_dimension`.
  Reflection fills `texture_dimension`; hand-written bindings must set it.
  Reads of a null descriptor return zero.
  A writable array takes one too, and a write through it is undefined ([A writable binding that is no array is never null](#a-writable-binding-that-is-no-array-is-never-null)).
  All-vacant is legal — a table can start empty — and a null-handle view is an error everywhere: a view always binds a resource.
- **Access is never inferred.**
  Which elements a shader indexes, and how, cannot be read from the binding, so array bindings skip the automatic hazard tracking scalar bindings get.
  The caller declares the touched elements via `declare_array_buffer_access` / `declare_array_texture_access`.
  Each takes the array as the handle its shader package generates, `<group>::arrays::<member>`, or by reflection name for a layout no package generates.
  A name no layout the context holds carries, in that family, asserts at the declare.
  Each returns an `sg::array_access_declaration`, in force for every op of its bind point until the value is withdrawn or destroyed.
  The compute, raytracing and raster scopes each carry the pair.
  An element is tracked at the stages the pipeline's code touches the array in, as a scalar binding is.
  A pipeline with no footprint — only a hand-supplied shader blob — has its elements tracked at every stage of the op; one that wants narrower barriers supplies a footprint.
  A declaration belongs to the bind point it was made on: a draw never meets a compute declaration, and a raster one ends with its rendering scope.
  Once an op has applied one, a later op that reads the array at stages and access already applied skips the element work.
  The write counter behind that is per list: a write to any resource any application tracked ends every application, and an op at new stages or access re-applies.
  [barriers](barriers.md) has when.
- **Every array the pipeline's code indexes must have a live declaration at each dispatch or draw.**
  A missing one logs an error and costs a global barrier over every element, since a hot-reloaded shader can start indexing an array at any frame.
  An empty element span says "unused" for every op it lives through, and an array the code never indexes needs no declaration at all.

Element resources are still kept alive by the group, exactly like scalar bindings.
Arrays of constants buffers or acceleration structures are not supported.
An array of samplers is, behind `feature::binding_arrays`, and is always dynamic: a static sampler array is refused at layout creation.
A group supplies one `named_sampler` per element, each naming its `element`, and a staging group sets one with `set_sampler_element`.
On metal each element is one slot of the argument buffer, at the binding's index plus the element.

## Staging a group instead of rebuilding it

A `binding_group` is immutable, so changing one binding means creating the group again — and creating it again writes *every* descriptor.
At a handful of bindings that is free.
At a bindless table of a few thousand it is the whole cost: re-pointing one texture reissues thousands of descriptor writes.

[`staging_binding_group`](../../src/shaped-graphics/binding/staging_binding_group.hh) is the mutable builder that breaks that coupling.
It owns a CPU-side descriptor image, `set` updates one descriptor in it, and `snapshot()` mints an immutable `binding_group` from the whole image.
The immutable groups downstream are unchanged: a snapshot is an ordinary persistent `binding_group`, bound and hazard-declared like any other.

- **A binding is addressed by `binding_slot`**, which `slot_of(name)` resolves once.
  The slot is not a descriptor position: it indexes an internal table built at construction, pairing the layout's own `binding` with the heap and index its descriptors start at.
  That indirection is what every set resolves and bounds-checks against, and it is why setting costs no string lookup and no search.
  Validation reads the layout's binding through it rather than a copy, so what a set is checked against is exactly what the layout declared.
- **The setters name the shape they act on and never infer it.**
  `set_binding` is for a scalar binding and rejects an array.
  `set_array_element` / `set_array_range` / `set_array` and their `unset_` twins are for an array binding and reject a scalar.
  An element index is always an argument, never chosen for you, and always checked against the binding's count.
  There is no `unset_binding`: only an array element can be *absent*, while a scalar is bound for the group's life and merely set to another view.
  An empty scalar is one of those views rather than an absence — `sg::tlas_view{}` is the null acceleration structure every ray misses.
- **`set_array` replaces, `set_array_range` patches.**
  Both take a run of views and may place it at an offset, but `set_array` clears every element the run does not cover, so the array afterwards holds exactly what was passed.
  `set_array_range` leaves everything outside the run alone.
- **A snapshot is cached while nothing has changed.**
  Two snapshots with no `set` between them are the *same* handle, so an unchanged frame copies nothing and rebinds nothing.
- **A staging group starts fully vacant**, every descriptor at its binding's empty value.
  Every binding still has to be set at least once before the first snapshot, exactly as `create_binding_group` rejects a binding that was not provided.
  The demand is that you say what a binding holds, not that it holds anything: an array element may stay vacant, and `unset_array` — or even an empty range — is a perfectly good answer.
  What it catches is the binding nobody wired, which reads zero at runtime and looks like a shader bug.
  Only a static sampler is exempt, having no descriptor in the group to set.
- **Snapshots are independent of the builder and of each other.**
  Mutating after a snapshot only dirties the cache: each snapshot keeps its own resources alive, and stays valid for as long as anyone holds its handle.
- **Not thread-safe** — one owner mutates it, and `snapshot()` counts as a mutation.

In **dx12** the staging image is a private **non-shader-visible** descriptor heap, one per staging group.
A `set` is a single `Create*View` into it.
The backend seam is per *run* rather than per descriptor: one call writes a whole range, and a second clears one.
So setting a range of a thousand elements is one dispatch, and a full `set_array` is three at most.
A dirty `snapshot` allocates a persistent range in the shader-visible heap and fills it with one `CopyDescriptorsSimple`.
That single driver-side descriptor copy, in place of a `Create*View` per slot, is what makes a large table affordable to re-snapshot.
A clean `snapshot` does nothing at all.

## Filling a bindless table: bindless_array

A staging group makes a big table cheap to *change*; what a bindless renderer still needs is the mapping from a view to the element index its shader indexes with.
[`bindless_array`](../../src/shaped-graphics/binding/bindless_array.hh) is that mapping, over exactly one array binding: `bindless_array::for_binding(ctx, group, "Textures")`.

It is deliberately small: it shares the group's handle, so the group cannot go out from under it, but it owns no descriptor and mints nothing.
The layout, how many tables there are and what they are called all stay with the caller.
One array touches nothing but its own binding, so several arrays over one group are independent.

There are two ways in, reached through scopes as elsewhere in sg, and **which one you need is decided by how long the index has to stay true**.

- **`transient.acquire(view)` returns a `bindless_index`**, minting one on a miss and writing exactly one staging descriptor.
  Identity is the view's hash, so re-acquiring the same view is O(1), returns the same index and touches no descriptor.
  An unchanged working set therefore never dirties the group, and its snapshot is the cached one.
  It is valid **only for the epoch it was acquired in**, so re-acquire the working set every epoch.
  When the array is full, every index not acquired this epoch is reclaimed at once — the mint dirties the group and forces a snapshot anyway, so there is nothing to save by evicting less.
  If every index was acquired this epoch, the working set exceeds the binding's count and it asserts.
- **`transient.release(view)` frees an element its owner will not acquire again**, and with it the view and the resource it keeps alive — what a scene unload calls.
  It frees at once if no index from this epoch names the element, otherwise at the first acquire or release of a later epoch.
  An array that sees neither after that keeps the deferred views until it is destroyed.
  It mutates the staging group, so it takes the same owner and lock as acquire.
- **`persistent.acquire(view)` returns a shared `bindless_element_handle`** whose index stays true for as long as any copy of the handle lives.
  That is the only index that may be written into GPU memory outliving the epoch — a material buffer above all.
  The refcount *is* the pin, so acquiring a view already held returns the same handle.
  The last one out frees the slot and clears its descriptor, so a stale index reads vacant rather than reading whatever moved in.
  Pins raise the floor the transient working set has to fit above, so capacity must cover both.
- **The two types differ on purpose.** Storing a transient index somewhere persistent is the one mistake the array cannot catch at runtime, so it is made not to compile.
- **An array is move-constructible only**, and there must be at most one over a binding.
  `transient` and `persistent` hold a reference to the state they are reached through, so an assignment would have to rebind them and cannot.
  An assigned-to array would keep writing into the state it used to name.
  Construction covers everything real code does (`for_binding` returns by value, a vector grows), so an assignment now fails to compile rather than dangling.
  An element handle may still outlive every array naming its binding: it keeps the state alive itself.

**Guarding the window between a mint and the snapshot that must contain it is not the array's job**, and there is nothing here to do it with.
One array cannot enforce that invariant, because it spans every array over a group: the owner is whoever holds the group and all its arrays, and taking the snapshot is that owner's too.
In shaped-viewer that owner is [`sv::gpu_resource_manager`](../../../shaped-viewer/src/shaped-viewer/resources/gpu_resource_manager.hh), which holds the lock and hands out the snapshot.

## Samplers: not views

A `sampler` binding (`is_sampler(binding_type)`) has no view: a sampler carries no memory and no `(access, shape)`, so `accepts` rejects any view for it.
It is matched instead to a [`sampler`](../../src/shaped-graphics/binding/sampler.hh) — an immutable filtering/addressing/LOD state — via a `named_sampler`.
There are two ways in, and *which one* is a layout-time decision:

- **static** — fixed for every group, and costing no per-group descriptor.
  Two ways to declare one, usable either or both.
  A **name-matched** `named_sampler` passed to `create_binding_group_layout`, matched to a sampler binding by name and then excluded from the dynamic group.
  Or a **register-bound** `bound_sampler` attached to the `pipeline_layout` directly — its `binding` carries the register and space, so it needs no matching group binding.
  Its register `n` is where each backend puts it: dx12 `register(sn, space)`, vulkan and webgpu binding `n + 1` of `sg::reserved_binding_group`, and metal the argument table's sampler slot `n`.
  sg refuses two of them at one register on every backend, whatever their spaces, and a register of `sg::max_bound_samplers` (16) or more.
  A sampler binding declared static this way must not also be supplied per group.
  In dx12 both become `D3D12_STATIC_SAMPLER_DESC`s the pipeline layout bakes into the root signature.
  WebGPU has no static samplers at all: a name-matched one stays a sampler entry in its own group, whose object the backend binds into every group built from that layout.
  A register-bound one moves to sg's reserved group 3, at binding `index + 1`, since binding 0 there is the inline constants; two at one index are refused.
  [backends/webgpu/docs/wgsl.md](../../backends/webgpu/docs/wgsl.md) is how a shader declares either.
- **dynamic** — a sampler binding *not* named static is supplied per group, so each `binding_group` provides its `named_sampler` and the state can vary group to group.
  In dx12 samplers occupy their own descriptor heap and root descriptor table, so a group with dynamic samplers binds a second heap and table at dispatch.

Going register-bound means the sampler binding must leave the group layout's bindings, or the group claims that register a second time as a dynamic sampler.
`split_off_sampler_bindings` is the reflection-side split.

## Working with reflected bindings

Reflection hands you one `cc::vector<binding>` per shader stage, but a pipeline has a single binding interface.
So [`binding.hh`](../../src/shaped-graphics/binding/binding.hh) carries the two operations every multi-stage caller needs:

- `merge_bindings({stage0.bindings, stage1.bindings, …})` — the union by name, in first-seen order.
  A raytracing pipeline's global root signature must cover every stage's bindings, and a raster pipeline's group covers vertex plus fragment.
- `split_off_sampler_bindings(bindings)` — removes the sampler bindings and returns them, for the samplers bound outside the group.

## Where this is headed

Bindings are the input to the rest of the descriptor system, which consumes them (and the `raw_view`s
bound to them) to reach the GPU:

```
compiled_shader.bindings ─▶ binding_group_layout ─▶ binding_group (name → raw_view, validated) ─▶ command_list.bind + dispatch
   (reflection)              (one group's schema)     (the first raw_view consumer; backend → native descriptor)
                                     └─▶ pipeline_layout (ordered group layouts) ─▶ compute_pipeline
```

A `pipeline_layout` composes an ordered list of `binding_group_layout`s, index = bind slot, so an entire group can be rebound at one slot without disturbing the others.
It may also carry an optional **inline-constants** block — a single constants-buffer binding, excluded from the group layouts.
That one is written directly on the command list via `cmd.compute.set_inline_constants(...)`.
Those are fast per-dispatch parameters needing no descriptor allocation — dx12 root constants, vulkan push constants.

`binding_group_layout`, `pipeline_layout` and `compute_pipeline` are schemas and PSOs, not lifetime-scoped resources.
They are built through the raw [`ctx.uncached.create_*`](../../src/shaped-graphics/context/uncached.hh) scope.
Almost always preferred is [`ctx.cached.acquire_*`](../../src/shaped-graphics/context/cached.hh), which deduplicates and builds asynchronously.
See [caches](caches.md).

A `binding_group`, being a per-instance set of bound resources, is genuinely lifetime-scoped.
`ctx.persistent.create_binding_group` for one that lives until released; `ctx.transient.create_binding_group` for per-frame scratch recycled when its epoch retires.
The recording that binds and dispatches them — `cmd.compute.bind_pipeline` / `bind_group` / `dispatch` — is lifetime-agnostic.

A `staging_binding_group` is persistent only: it exists to outlive the epoch that built it, and it is opened with `ctx.persistent.create_staging_binding_group`.
Its snapshots are persistent groups too.

The **dx12** backend implements the full chain.
A `pipeline_layout` becomes the root signature, composed from its group layouts' descriptor tables and baked static samplers.
A trailing 32-bit-constants root parameter is appended where the layout declares inline constants.
Those are `b0, space9`; `b1, space9` is SGL's draw start under its `root_constant` fill, which sg never lays out.
Its dx12 context requires Shader Model 6.8, whose shaders read the draw's start natively.
See SGL's [reserved-bindings.md](../../../shaped-graphics-language/docs/reserved-bindings.md).
A `binding_group` allocates a range in the single shader-visible descriptor heap and translates each `raw_view` into a native CBV/SRV/UAV; a dispatch binds each slot's table and runs.
That heap is **split by lifetime**, and the two halves use different allocators because their hazard models differ:

- a leading **transient ring**, reclaimed per epoch.
  Descriptors are **written by the CPU** when a group is created and read by the GPU during that epoch, so a slot cannot be reused until the epoch that wrote it retires.
  That CPU/GPU in-flight hazard is what the ring's per-epoch watermark enforces, and it is why a transient group bound past its epoch is refused — its slots may already be reused.
  The transient *buffer* heap is unlike this: its contents are only GPU-touched, so it can bump-reset and alias across epochs — see [memory](memory.md).
- a **persistent free-ranges allocator** for the rest.
  A group's range returns to the free list when the group is released, deferred via an epoch finalizer (like buffer deletion) until its last-using epoch retires.
  So long-lived groups do not leak the heap.

The **vulkan** backend stubs the chain — each create returns a `cc::error` — until its own compute milestone.

## Deferred

Still to come on `compiled_shader`: constant-buffer member layouts, a content hash for caching, and the input/output (vertex / render-target) signatures.
Inline (root/push) constants exist on the `pipeline_layout`, but per-member payload validation against a reflected constant-buffer layout does not.
The DXC compiler reflects buffer, texture, sampler and acceleration-structure bindings.
Texel/typed buffers (`Buffer<T>` / `RWBuffer<T>`) and append/consume/counter buffers are the kinds it does not reflect.

## See also

- [binding.hh](../../src/shaped-graphics/binding/binding.hh) — `binding`, `binding_type`, `view_class_of` / `shape_of` / `accepts`.
- [staging_binding_group.hh](../../src/shaped-graphics/binding/staging_binding_group.hh) — the mutable builder and its `binding_slot` addressing.
- [bindless_array.hh](../../src/shaped-graphics/binding/bindless_array.hh) — view identity → element index over one array binding.
- [compiled_shader.hh](../../src/shaped-graphics/binding/compiled_shader.hh) — the shader data model.
- [views](views.md) — the bound half: `raw_view` and the typed views that convert to it.
