# Why: emitting

*Tracer: deliberately thin.*

The reasons behind the rules of [emitting.md](../emitting.md).
Nothing here is normative.

The emitters follow the [compilation model](../../incubator/compilation-model.md): SGL compiles to shader text, and the text's own compiler optimizes it.
So an emitter is a printer with opinions about names and addresses, and it transforms nothing.

## EMIT-302

DXC's loop passes replace a loop that sums its counter by the closed form `n * (n - 1) / 2`, computed in an integer one bit wider than the sum: an `i33` for an `int`.
DXIL has no such type, DXC 1.9.2602's validator lets it through, and WARP crashes compiling the module.
[The bug's entry](../../../../../../../docs/bugs-external/dxc-loop-sum-closed-form-emits-i33/readme.md) reduces it to one HLSL loop.
No DXC switch reaches the pass, so the text has to keep the shape from it.

The closed form exists where the sum is a polynomial of degree two or more in the trip count, which is where the step itself changes from one iteration to the next.
A `min` with the type's largest value is an identity that DXC writes as one `IMin` or `UMin` and does not fold away, and LLVM's analysis cannot see through it, so the loop stays a loop.
That costs one integer `min` an iteration, so the rule is kept to the steps LLVM can follow.
A constant step's closed form is a plain product, which fits.
A step through a load, a bitwise operation or any call is opaque to the analysis, so it never has a closed form, and a `min` there would cost and buy nothing.

"Changes" is read off the source rather than computed: a local any enclosing loop's body writes or declares.
A step that only an outer loop changes counts, since the outer loop then sums the inner one's sums.

It costs only entry points that take DXC's route: on a default dx12 context, those SGL has no DXIL of its own for yet.
Only dx12's text reaches DXC's LLVM passes: vulkan's goes through its SPIR-V backend, and SGL's own DXIL never meets DXC.

## EMIT-299

DXC compiles HLSL's signed arithmetic as C's, marks it `nsw`, and lets LLVM fold on it, which EVAL-150 now allows every target (Julius, 2026-12-01).
SGL's own routes give a driver the same license, so the native routes and the text route through DXC promise a driver the same thing.
A mark promises what the program's run keeps, so it is only as true as the operation is the program's: an overflow SGL's own lowering made would turn into a miscompile.
So the mark is set where a program's operator is lowered.
A pass that moves an operation where it may meet operands the program never gave it drops the mark.
That is if-conversion, which runs a guarded arm ahead of its branch, and the hoisting of twins to a block that dominates them.
No shift is marked (Julius, 2026-12-01), though a signed shift that overflows has no value either.
Marking shifts gains little, and it would miscompile code that shifts into the sign bit at run time and worked under DXC, which marks no shift, with no check to find it.
So the mark waits for the overflow checks, and a multiply written as a shift loses its mark with it.
An inclusive range steps its counter on the back edge, ahead of the test SPIR-V's continue construct ends in, so the step past `last` is formed and never read.
It steps as a `uint`, which DXIL writes as the same `add` with no mark.
The prelude's stand-ins for an atomic sum compute in `uint`, as the atomic they stand in for wraps.

## EMIT-298

Lowering reads a buffer's element, or a vector of it, whole, and takes its members and lanes apart afterwards.
So SGL's DXIL asked for every byte of it, and its joining of neighbouring reads then widened a read of one float into four.
DXC asks only for the lanes its program uses.
On Quest3D's PBR G-buffer pass on an RTX 5080, Nsight GPU Trace put about 15% of SGL's gap to the HLSL twin in the vertex shaders.
86% of that was waiting at the first use of read data, where SGL read 16 bytes at each of offsets 252, 128 and 144 and DXC only the 4 the program uses.
Reading fewer bytes costs less on every vendor, so the rule is no tuning for one, and it changes no value the program reads.
The narrowing happens before either writer, so SPIR-V gets it too, and DXIL's own joining of neighbouring reads gives back one read of a run of lanes.
SPIR-V has no such joining and no pointer to a run of lanes, so a load per lane would only add operations for a driver to join again.
The repository's shaders measured that at up to a third more operations, so SPIR-V reads such a vector whole.
A variable a debugger shows once kept every lane, so a `full` build read other bytes than the build it debugs, and a slowdown or a read out of bounds could hide behind the debugger.
EMIT-267 holds without exception instead: the build a debugger looks at runs the code that ships, and the lanes it does not load show as optimized out.
They are stated undefined rather than left unstated, since a debugger keeps a lane's last statement until another replaces it.
A `var` assigned a whole value and then a narrowed load would otherwise show the old value in the lanes the load left out.

## EMIT-297

DXC crashes, `llvm::cast<X>() argument of incompatible type`, on a struct copied whole out of a constant buffer between two short circuits and read in the second one's right operand.
That is plain HLSL, and every DXC release from 1.8 to the 1.10 preview crashes on it at Shader Model 6.6 and above.
[The bug's entry](../../../../../../../docs/bugs-external/dxc-short-circuit-over-cbuffer-struct-copy-crashes/readme.md) reduces it.
The same entry's matrix shows that `and(a, b)` in the second short circuit's place compiles, and that is what this rule writes.
It is more than a workaround keyed to that one crash: DXC lowers an HLSL 2021 `&&` to a branch around `b` and a phi after it, and `and` to one instruction over two values.
Where skipping `b` cannot be observed the two mean the same, so the text states the one without control flow, and DXC's bugs in lowering short circuits have nothing to meet.

Pure is what makes skipping unobservable, and it is narrower than LEGAL-19's "no effect".
LEGAL-19 already writes an `if` for a right operand with an effect, so what reaches the writer has none, but it may still have no value.
`d != 0 and 100 / d > 1` is the guard idiom, and the division by zero it avoids is a program error (EVAL-84).
So is an element at an index the left operand bounds (EVAL-90), at a literal index too, since a buffer's length is the host's.
A derivative or a subgroup operation differs by which invocations reach it, so evaluating it where some would not changes its value for the others.
A read of workgroup memory may race with a write that the left operand's outcome orders.
Every one of those keeps `&&`, and the rule errs that way wherever it cannot tell: a call with a target's own body, or of a builtin with no record, is not pure.

HLSL 2021 is DXC's default, and slib's SGL edge passes no `-HV`.
Under HLSL 2018 `&&` evaluates both operands, which LEGAL-6 keeps from mattering by never leaving an operand with an effect behind one.
`and` does not exist there, so under 2018 the text refuses to compile rather than mean something else (EMIT-4).

## EMIT-296

An alpha test, `if alpha < cutoff => discard`, was a branch around `dx.op.discard(i32 82, i1 true)` in SGL's DXIL, where DXC's `clip` writes `dx.op.discard(i32 82, i1 %c)` and no branch.
On Quest3D's nature shadow pass, on an RTX 5080 under D3D12, SGL's took 1.578 ms and DXC's 1.418 ms; the same DXIL written flat by hand took 1.419 ms.
So the branch alone was the difference, and the driver does not fold it away.
DXIL's discard takes its condition as an operand so that it need not branch, and a discard of `c` is a discard of `true` where `c` holds.
The pixel is lost and the invocation goes on as a helper in both, so no derivative or later operation sees a difference.
The text route says the same through `clip`, which DXC already writes flat, and `c ? -1.0 : 1.0` is the spelling it folds to the comparison itself.
SPIR-V's demote is an instruction with no condition, and DXC's SPIR-V keeps a branch around it whichever way HLSL says it, so vulkan's routes stay as they were.
An arm with another effect keeps its branch, and so does one with more work than the flattening runs on every path for values alone.
That trade is already decided, and a discard is no reason to widen it.

The flat form is not faster everywhere.
Quest3D's nature gbuffer pixel stage, on the same RTX 5080 under D3D12, cuts with three discards.
Its five material taps come before them, and the two dither taps of the screendoor clips after the first.
Branched, it took 4.47 ms, and flat 5.26 ms, 18% more; the shadow pass, flat, was 10 to 15% faster than branched.
The shadow pass does almost nothing after its discard, and the gbuffer stage samples after its first.
The likely mechanism is that a branch around `discard(true)` lets the driver stop a lost pixel, where a flat discard keeps it running through what follows.
That is unconfirmed: NVIDIA's compiled code was not read, and DXIL has no other discard to tell the two apart.
So the rule writes a discard flat where nothing costly may follow it, and keeps its branch where something may.
Costly is what has latency or loops: a texture's or a buffer's read, an atomic, a ray query, a loop.
A target's own text is costly too, since nothing sees into it.
The stores of the result are not, nor arithmetic, nor a read of a binding's plain member, which a GPU holds as constant data.
It names no GPU, since only an operation's kind decides, and a measurement on other hardware moves the line rather than the shape.
A discard inside a loop meets the loop again, which is work of its own.
The judgement stands where the program is final, in DXIL's flattening.
No IR pass after it moves an operation across a discard: `chain_sums` reorders sums within their block, `recompute_after_calls` copies only lasting values, and `remove_unused` only deletes.
An author who knows better has no way to say so yet: that is [feat-sgl-explicit-discard-form](../../../issues/feat-sgl-explicit-discard-form.md).

## EMIT-295

NVIDIA's D3D12 driver loses a value a raygen's candidate loop carries out when the raygen traces after the loop and the query's constant flags hold `skip_procedural`.
SGL adds that flag to every query over a `.triangles` structure (EMIT-276), so every such raygen meets it without asking.
D3D12 ORs a query's constant flags with its trace's, so the flag means the same among the trace's alone, and with it there the driver keeps the value.
That was measured on the bug entry's repro (its `SKIP_IN_TRACE` variant), sg's GPU test of the shape, and a project's hybrid trace, whose GPU time it left unchanged.
It holds for every dx12 query, on every vendor and driver, rather than as narrowly as the evidence.
The meaning is the same either way, so a narrower rule would only add a device switch that a fixed driver then has to retire.
The constant flags are only what a driver may specialize on (EMIT-159), and this one flag is what costs the value.
A fixed driver lets the flag go back, which is why the rule names itself a workaround rather than a choice.

## EMIT-293

SGL's DXIL held every variable as one array of scalars, so a local `Vertex[8]` of sixteen floats was one `[128 x float]`.
AMD's compiler for RDNA 3 and 4 crashes on that shape, filled, rewritten under a branch and then written by the field.
[The bug's entry](../../../../../../../docs/bugs-external/amd-dxil-flat-local-array-crashes-compiler/readme.md) reduces it to DXC's compile of plain HLSL.
DXC's scalar replacement never writes the shape for an array of structs: it splits one into an array per field and lane, which is what the driver meets from HLSL.
Matching DXC's layout is the narrowest fix that keeps SGL's DXIL where the driver has been, and it took the repository's shaders 1 KB smaller in all.
A lane picked at run time needs the lanes in one array, so that variable keeps its vectors whole, as DXC keeps an array it cannot split.
A value with no such array keeps one array per scalar type, which leaves its debug declaration and its size as they were.

## EMIT-292

A driver that inlines a trace or a callable call saves every value live across it and restores it after, and its compile time follows that state.
DXC reads a constant buffer again after each `TraceRay`, since the call may write memory, and what it computes from it is computed again from that read.
SGL's sharing read each field once and kept it, and what it fed, across every later trace.
On Quest3D's hybrid trace that state made the cold creation of SGL's pipeline 1.4 to 1.5 times DXC's, and the same recomputation done by hand on SGL's DXIL took it to 0.95 to 1.0.
A constant block cannot change during a dispatch, and neither can the launch, so a copy computes what the original did; what a call can write is never copied.
DXC keeps a read of the launch's index across a call, since it takes it as a pure value; SGL copies it too, as the measured transform did.
A copy is a few operations a lane where keeping the value costs a register the driver saves around every call, so no chain is too long to copy.

## EMIT-291

The attribute is in the source, and the text route already honoured it, so the native routes ignoring it made the three routes compile one program three ways.
Around a trace an unrolled loop multiplies what a driver compiles when the pipeline is created, since the driver inlines every `TraceRay` and callable call site.
DXIL's passes fold a loop's structure away, so the hint stands on the loop's header in SGL's IR and moves with it.
Where threading an empty header would make two loops of different hints one, the header stays: a back edge names one loop's node, and LLVM reads a loop's hint off its back edges.

## EMIT-290

DXC refuses an array under `SV_ClipDistance` in a DXIL signature, since each element would take a row, and takes a float per lane, which it packs as it would a `float4` and the rest.
A lane each is also what the existing pieces of an array on a link already are, so the HLSL text needs no form of its own, and SGL's own DXIL matches DXC's compile of that text element for element.

## EMIT-288

A native route lowers what its target's text compiles to, and DXC compiles HLSL's `|` of two `uint`s to an `or`.
The flags are an `int` on every target already, since the registry gives `ray_flags` an `int`'s layout, so the operators are rows of the lowering's family table.
Every use before was folded first, which is why no route met the gap until a trace took flags chosen at run time.
MSL sets its intersector's parameters from the value, and WGSL's emulated walk reads the word, so neither changed.

## EMIT-287

WGSL refuses a const-expression that is non-finite when it creates the shader, and a `bitcast` of a literal is one.
A `let` is no const-expression, so a value read from one is a run-time value WGSL takes, whatever bits it holds.
The other targets fold nothing they would refuse, so a cast of the bits stands where the constant does.

## EMIT-2

One HLSL text could carry both APIs' addresses, `register` and `[[vk::binding]]` side by side, since each compiler reads only its own.
The split is kept for what still differs, and that is little: where the inline constants live, and that SPIR-V has locations where dx12 has semantics.
That little is exactly what a reader of a capture wants to see, so each target says it in the text.
Both share one dialect in the implementation, and a fourth target is one more file.

MSL came as that one file: a dialect, a reserved-word list and a case, and the walk over the tree did not change.

## EMIT-4

A matrix's orientation in HLSL can come from `-Zpr` or from a `#pragma pack_matrix` that the text cannot see.
Either one would transpose the cube with every size still correct, and nothing would report it.
So every matrix member says `column_major`, and the product is written `mul(m, v)`, which means the same under either flag.
A flag a text needs to compile at all is a different thing: without it the compile fails loudly, and nothing reaches the screen.
That is why HLSL's 16-bit float is `float16_t` and never `half`: without `-enable-16bit-types`, `half` silently means a 32-bit float, where `float16_t` fails.

## EMIT-6

The stages of a pipeline are compiled apart by every API, and hot reload replaces one of them.
A text that needed its sibling would make the pair the unit, and a vertex stage is reused with several pixel stages.
What the two share is the stage link, and its addresses come from member order alone, so both stages compute the same ones without talking.

## EMIT-13

A shader that compiles for dx12 and fails for the web is found late, by whoever builds the other platform.
An error that every target reports is found by whoever wrote the line.
So a rule one target needs is a rule of the language: a layout WGSL cannot express is refused for HLSL too.

## EMIT-21

The host asks for an entry point by name, so it used to be an error for a name any target reserved.
The text now reports the name it declares, and slib compiles by that name, so a rename is invisible to the host.
An error for a name that is only a problem in one target was then the bigger surprise, and EMIT-20 renames instead.

## EMIT-40

DXC packs a push-constant block tightly, whatever `-fvk-use-dx-layout` says, so `{float3; float; mat4}` would sit elsewhere than on dx12.
Nothing reports the difference: both modules compile, and the shader reads its members from the wrong bytes.
An offset on every member makes SPIR-V agree with the one layout the host fills, and it is there for the reader too.
A nested struct states its own members' offsets on its declaration, which is the one struct every use of it shares (EMIT-114).
dx12 gets no attribute, since DXC warns about a `vk::` attribute it ignores there.

## EMIT-43

EMIT-4 had the order on every `mat4`, `mat3` and memory form's matrix, but an `affine3` carried `row_major` only in a struct that natural layout placed.
Under `@padding(.none)` its `float3x4` was bare, so DXC's default read a packed buffer's three rows as four columns of three, the same 48 bytes in the wrong order, and nothing reported it.
A project compiling the text with `-Zpr` met it as the opposite: its `affine3` right, which only a flag the text never names made so.
A struct's `mat2` outside a constant block was bare too, a `float2x2` that `-Zpr` transposes.
Stating the order on every declaration closes both, and costs a word where it changes nothing.
A local and a variable of workgroup memory take it as well, though DXC holds a local as a value whatever its order, so a reader never has to know which declarations a flag could reach.
A helper's parameter is the one place left without: it is the value of a call the text itself writes, and no memory holds it.

## EMIT-46

A shader debugger and a capture tool show the target text and never the SGL source.
Somebody who opens a capture should find `let lit: vec3f = p.color * (...)` and recognize the line they wrote.
A minified text would be a little smaller and would make every such session start with a translation.

## EMIT-55

HLSL has no expression that builds a struct of the program, so a local is the only spelling.
Assigning member by member keeps the field names in the text, which a positional constructor would lose.
Every flat expression is pure, so building a struct ahead of the statement that uses it changes nothing.

## EMIT-57

`using namespace metal;` makes every name of the standard library visible in the global scope, where the program's structs are declared.
Metal also declares names there of its own, such as the `quad` it reserves for a type it never defines, and its headers define macros.
A struct called `filter`, `length` or `quad` would then be ambiguous at its first use, and the compiler would name a header nobody wrote.
So the list holds all of them, found by declaring each identifier of the toolchain's headers as a struct and as a function.
[tools/msl-probe](../../../../tools/msl-probe/readme.md) is that probe, and re-running it regenerates the list.
A local only hides such a name, so reserving it there costs an underscore and nothing else.
Declaring the program in a namespace of its own was the alternative, and it was declined: it would make MSL's entry points qualified names, and minting is how every other target handles a taken name.
`main` is no keyword, and MSL refuses a function of that name, so by EMIT-20 an entry point called `main` is `main_` in MSL.

## EMIT-58

MSL has no global resources: whatever a stage reads is a parameter of its entry point.
The body still reads `constants.view_projection`, since a reference parameter is used like the global the other targets declare.
sg's metal backend binds group N at buffer index N and keeps four such slots, so 4 is the first index no group can take.
The backend binds the inline constants there, as `k_inline_constants_buffer_index`.
A vertex buffer has no index in the text at all: `[[stage_in]]` reads through the pipeline's vertex descriptor.

## EMIT-62

MSL's `float3` is sixteen bytes, so the `float` that HLSL and WGSL put into its tail would start a new row in MSL.
Refusing the block, as this rule once did, refused the most common struct in GPU memory on every target because of one.
`packed_float3` is twelve bytes, MSL converts it to and from `float3` on assignment, and a component reads as it does on a `float3`.
SPIRV-Cross writes the same for the same reason.
The layout of a vertex input is not the struct's: `[[attribute(i)]]` reads through the vertex descriptor, so EMIT-62 is about GPU memory only.

## EMIT-110

The rule is chosen for what a GPU reads fastest, so a shader that names no layout is fast on every target.
Three rules were weighed: C's, where every value aligns to its scalar; std430's, where a vector aligns to its size; and HLSL's rows everywhere.

**In a buffer, a vector's alignment decides how it loads.**
NVIDIA loads 16 bytes in one instruction only from a 16-byte boundary, so a `float4` the compiler cannot prove aligned is four 4-byte loads.
In a kernel bound by bandwidth that is four times the load instructions: the threads still coalesce into the same cache lines, so it costs issue and latency rather than DRAM traffic.
Apple's wide loads want natural alignment too; AMD's buffer loads need only 4 bytes, so they barely care.
WGSL aligns a `vec4f` to 16 in storage and cannot lower an alignment, so under C's rule a `float4` at byte 4 would be four scalars in its memory form, slow even where the data happened to be aligned.
That is why std430, WGSL's storage rule and MSL all align a vector to its size, and a 3-vector to 16.

**In a constant block, a vector crossing a 16-byte row costs a read.**
HLSL reads a constant buffer by rows, so under C's rule a `float4` at byte 4 is two row loads and a shuffle.
NVIDIA reads constants per scalar operand, so it barely matters there, but it is not free on every target.
Under the natural rule no vector crosses a row, so HLSL's constant buffers, std140 and WGSL's uniform rule all read every scalar and vector natively.

**C's rule packs tightest, and rows everywhere packs loosest.**
HLSL's rows in a buffer would stride a `float[N]` by 16, four times the memory and the bandwidth, which is no default to want.
The natural rule costs a few padding bytes before a vector, which the generated host struct spells out as named fields.

So SGL is fast by default, and the cases where the natural rule and a C++ programmer's intuition disagree are the ones `@padding` names explicitly.
`@padding(.none)` is C's rule, for a host struct written by hand or memory something else reads, such as the vertices a BLAS is built from.
A `mat3` (48 bytes, or 36 packed), an array of 3-vectors (a stride of 16, or 12 packed), and an array of scalars in a constant block are the others; they land with arrays and matrices in GPU memory.

## EMIT-112

One C++ struct copied into what every target reads needs one layout, and the targets' own rules disagree on it.
The natural rule is WGSL's own and nearly MSL's, so the rule costs those two least: WGSL writes every root as it is, and MSL writes a memory form only where a value sits in a 3-vector's tail.
HLSL is the target that pays, with a padding field in each gap: a structured buffer packs as C++ does and a constant buffer packs within its rows, and both close every gap a value fits into.
Filled gaps land every member at its offset, since no vector crosses a row and nothing else moves.
The padding stands in the struct's declaration rather than in a flattened memory form, since HLSL builds a struct value member by member anyway.
So the padding is invisible to the program, and every struct stays readable.
A struct an HLSL text pads is therefore padded in function bodies too, and DXIL refuses to store a field it cannot prove defined, which is why such a local is zeroed first.
A buffer of bare 3-vectors cannot carry padding in a struct of the program, so it is the one root HLSL writes as a memory form under the natural rule.
`scalarBlockLayout`, which sg's vulkan backend requires, admits every offset the natural rule and `@padding(.none)` produce, and nearly every Vulkan device has it.

## EMIT-169

HLSL strides an array of `float3` by 12 in a structured buffer, where every other target strides it by 16, so one target needs the padding spelled.
A wrapper struct per element would read as `a[i].value`, where a 4-vector reads as `a[i].xyz`, the swizzle any reader of HLSL expects.
A constant buffer already starts each element on a row, so the 4-vector is its layout too, and one spelling serves both.

## EMIT-170

MSL's `float3` takes 16 bytes, so a scalar that SGL places in its tail would land 4 bytes later in MSL.
A memory form flattens a root to fix that, which cannot reach a struct repeated in an array, and the array of lights is the common case.
Declaring the vector packed fixes the struct itself instead, the way HLSL's padding fields do (EMIT-112), so it holds wherever the struct stands.
A packed vector converts to its plain type on assignment, but MSL's builtin functions take only the plain one, which is why every read converts it.

## EMIT-172

HLSL's constant buffers start each array element on a row, WGSL's uniform rule requires a stride of 16, and MSL strides by the element alone.
An array of 4-vectors is the one declaration every target places alike, and reading `.x` of it is what a hand-written port of such a shader does.
The attribute stands on the array, so its cost, three unused lanes per element, is visible where the array is declared.

## EMIT-178

`@padding(.none)` promises the bytes of a C++ struct, and a C++ array of `tg::vec3f` strides by 12.
HLSL's structured buffer already places every value at its scalar's alignment, so only WGSL and MSL need a form, and the form already existed for single values.
An array of scalars is the one declaration both targets index at a runtime offset without imposing a stride of their own.
So a split array keeps every element's scalars in one field, rather than one field per scalar a runtime index could not choose between.
MSL's `packed_` vectors stride by their scalars, so it splits only matrices, which have no packed spelling.

## EMIT-177

No machine that tests SGL runs Metal: the macOS runner has no Metal 4 device, so the metal backend's suite is skipped there.
The Metal compiler does run there, on every shader a package builds, so a layout it can check at compile time is checked on every push.
A wrong offset otherwise reads wrong values without an error, which is how a constant block's struct sat at the wrong byte unnoticed (EMIT-176).
HLSL and WGSL need no such check: DXC's and WGSL's own reflection already confirm each offset in the cross-compiler layout tests.

## EMIT-175

A `mat2` is 16 bytes in every buffer layout WGSL, MSL and a structured buffer agree on, and C++'s `tg::mat2f` is the same bytes.
Only HLSL's constant buffer disagrees, taking a row per column, so a block holds the two columns in one `float4`, as a hand-written port does.
Aligning it to a row in a constant block keeps that `float4` inside one row, which HLSL requires of every vector there.
A struct holding one then has one size in a block and another in a buffer, which EMIT-114 already reports as two layouts.

## EMIT-174

A location holds one vector of up to four lanes on every target, so a member per column or element is the declaration that means the same thing everywhere.
Packing two short pieces into one location would save locations but change what `@interpolate` applies to, and the limit of 16 or more has not been reached by any shader yet.
The rebuild costs nothing a compiler cannot fold, and a literal index reading its piece alone keeps the common case free of the local.

## EMIT-173

The text writer once worked out how to spell a member from where it was writing it, through flags it set while writing a place or indexing an array.
A flag set a node too early or too late wrote the wrong text silently, and the read conversion that landed on an assignment's left side in MSL was exactly that.
A table filled before writing has no such window: each expression carries what it is held as and whether it is read as a value, and the writer looks both up.
New flat nodes for loads and stores would say the same, at the cost of a case in every pass over the flat tree for nodes that only an emitter sees.

## EMIT-168

HLSL places a `float3x3` differently in each memory: 44 bytes in a constant buffer, each column on a row but the last short, and 36 in a structured buffer.
Neither is the natural 48, and a memory form would flatten every struct holding one, which HLSL cannot rebuild into a struct value.
A `column_major float4x3` is exactly the natural layout in both: three columns of four floats.
Its upper-left 3x3 is the matrix, which is what HLSL's cast to `float3x3` reads, and a constructor from the matrix's three rows and a zero row writes it.
So the matrix stays a field of its struct, and the cost is a cast at each read and a call at each write.

## EMIT-171

DXC decorates a struct member's matrix with its stride and its majorness through one array at most.
A `float4x3 turns[2][2]` reaches SPIR-V with neither, so vulkan reads its last column as zero, while DXIL needs no decoration and is right.
A matrix in a struct of its own is a member again, at any depth, and the struct adds no byte, so both targets hold one form.

## EMIT-116

Reordering members is how a compiler packs a struct tighter, and it is planned: a `{float; float4; float}` block takes three rows where `{float4; float; float}` takes two.
Promising declaration order now would make that a breaking change for every host that computed an offset by hand.
The generated struct already follows whatever the compiler chose, so a host that uses it loses nothing.
A host that needs a fixed layout, such as memory shared with a hand-written struct, asks for one by annotation, `@padding(.none)`, rather than by accident.

## EMIT-63

MSL is column-major with the vector on the right, as WGSL is, so there is no `mul` and nothing to state about orientation.
It could build a struct with braces, `pixel_input{a, b, c}`, which drops the member names just as a positional constructor would.
`const` stands in front of the type because the hand-written MSL in this repo writes it there.

## EMIT-64

An unsuffixed literal is a `double` in C++, and MSL has no `double`, so the question is fair.
The hand-written MSL in this repo and the MSL SPIRV-Cross generates both write `0.5` for a `float`.
The Metal compiler takes the unsuffixed form, so it stays.
A suffix would be the only place where one literal is spelled differently per target.

## EMIT-74

An emitter that switches over the builtins is a second list of them, and there were five such lists: one per target, the arity for the validator, and the layouts.
Each had to agree with the prelude and with the interpreter, and nothing but a failing test said when one did not.
A record holds all of it, so adding a builtin touches one place, and a target that spells a function differently is one field of that record.
The few calls that are no call and no operator - a matrix product, a position that gains its `w` - write themselves through a function of the record.
That function is given the arguments already written and nothing else of the emitter, so it cannot reach into a target's state.

## EMIT-75

WGSL refuses a bare call of a function whose value must be used, and every function of its library is such a function.
The phony assignment `_ = value;` is what the language offers for it.
HLSL takes the bare statement, and MSL, which is C++, would warn about an unused value without the cast.

## EMIT-77

EMIT-5 writes exactly the structs and the binding an entry point needs, so writing every case of an enum rather than the ones some arm names looks like a contradiction.
It is not: the unit that is needed is the enum, and a reader comparing the text against the source wants its set rather than the subset this entry point happened to match on.
An enum is small and closed, so the cost is bounded by the declaration; a struct's members are written whole for the same reason.
A `default` arm also stands for the cases nobody named, and a reader who cannot see them cannot tell what it covers.

## EMIT-86

A register is an address the host has to agree with, and the host's side of it is sg's.
Its dx12 backend reads a group's slot i as register i of the group's space, and its vulkan backend as binding i of the group's set.
SGL already owns both numbers, the group from the entry point's list and the slot from the binding's members, and writes them in WGSL.
So HLSL writes the same pair, and the text DXC compiles is the text `sgl emit` prints.
slib's binding pass exists so that hand-written HLSL serves dx12 and vulkan at once, and it stays HLSL-only.
SGL knows every address and writes each one explicitly, so it has no use for the pass.
Growing the pass to WGSL and MSL would cost more than SGL does and pay off less.
No namespace wraps a group: every name in it is minted, so nothing collides, and WGSL declares the same names at file scope too.

## EMIT-87

In a descriptor set, `-fvk-use-dx-layout` would give a constant buffer dx12's layout by itself, and slib passes it.
The offsets are stated anyway, so the text says where each member sits whatever flags its compiler was given, which is EMIT-4.

## EMIT-94

Vulkan and WGSL read a vertex attribute by its location, and sg's vulkan backend gives attribute i location i, so the order of the attributes is the one contract every target shares.
Splitting a vertex input over several buffers is a host question — which buffer holds which member, and how it steps — and the shader reads one struct either way.
So the text ignores streams entirely, and the host layout lists its attributes in member order whatever buffer each comes from.

## EMIT-95

A target's compiler reflects the names the text declares, and those follow each target's identifier rules and reserved words.
The host binds by the path instead, so whoever compiles the text renames what the compiler reflected, and needs the pairs to do it.
slib does that as the compile settles, which is why no target's identifier rules ever reach sg.

## EMIT-268

A host may build its pipelines in its own code rather than from `pipeline` declarations, and it still needs what each entry point hands its pipeline.
A declaration names no vertex input: it follows from the vertex entry point's signature (the pipelines file's "What the entry points state is not a setting").
So reporting it only on a declared pipeline left such a host matching each vertex shader to its struct by hand, though the pixel side, `target_struct`, was already reported per entry point.
The struct's own description stays the one place a host generates its type from, since every entry point taking the struct shares it.
Its layout is stated per entry point too, `vertex_attributes`, as DXIL states an input signature, because a host reading only the struct's name had to find its members in a description.
The description of a file lists only that file's declarations, so a vertex entry point drawing from a module's struct, or from another file's of the module it joins, left the host without its layout.
An attribute is what the input layout lists, a piece of a matrix or array apiece, so a host builds the layout from it as it reads it, with no rule of EMIT-174 to apply on its side.

Every struct the description names is named by its host name, `m.name` for a module's, because a bare name is ambiguous: a program may declare `radiance` and use a module that declares one too.
A payload, a ray set's payloads and a memory struct named bare would then name two structs alike, and a host matching them by name would take one for the other.
The module's name, not the program's alias, is what the host knows a module by, which is how `vertex_input` and `target_struct` already named a module's struct.
An instance of a generic struct takes EMIT-179's name, since that is what the host's C++ calls it, and SGL's own spelling, `pair[float]`, is no identifier.

## EMIT-133

A sampler's index is compiled into every entry point that reads it, and the host builds its pipeline layout to the same indices, so an index depends on what the program reaches and on nothing else.
The order of the modules is CHK-562's, for the reasons given there: it needs only the program's `use` lines and the modules' names.
Numbering in the order a check placed the modules in made an index follow the whole library: a `use` line, an option or a file of a module the program never reaches moved its samplers.
A host that keys a built shader by the files the shader reaches then served a stale one, its samplers bound at the wrong indices.

## EMIT-135

WebGPU has no ray query, and a portable shader that traces is worth more than one refused on a whole platform.
So the trace is SGL source the prelude holds twice, a native and an emulated form, and each target writes the one it can.
The emulated form reads one pool per context rather than a binding per structure, since a traversal walks from a TLAS into BLASes nothing else binds.
The acceleration member keeps its slot and takes no binding, so every other member's slot is what it is on the other targets, and one layout serves all four.

HLSL takes the emulated form only by request, because a device's hardware must not decide how fast a shipped trace runs.
A choice made per device would make the same build slow on some machines with nothing in its source saying so.

## EMIT-137

DXR's payload qualifiers are a promise the driver optimizes by: a field nobody writes after the caller need not travel back.
Every shader of one pipeline must state the same qualifiers, so they are inferred from the whole module rather than per entry point.
A host's hit group is compiled apart and cannot see the module, so a payload it may meet states the widest access, which DXC reads as a missed optimization and not an error.

The validator and state object creation both accept a native module that states no access, and it once left the annotations out.
NVIDIA's driver does not: two pipelines of one device that disagree on a payload's access lose the second one's payload writes.
sg's text and native routes run on one device, so the native writer states what DXC states.
[nvidia-reorder-payload-qualifiers-across-pipelines](../../../../../../../docs/bugs-external/nvidia-reorder-payload-qualifiers-across-pipelines/readme.md) has the reproduction.

## EMIT-138

A struct member named like a type, `ray: ray`, is legal in SGL, where a member lives in its struct's scope.
In HLSL and MSL the member's declaration hides the type for the rest of the struct, so a later member of that type fails to compile.
Renaming on every target keeps one member name across the texts, which is what a reader comparing them expects.

## EMIT-139

Metal has no shader table: a kernel intersects with its own intersector and calls what it found through function tables.
One table holds the miss and closest-hit functions of every ray type, so they share one signature, and the payload travels as words each function reads as its own type.
DXR finds a closest hit's record from the instance's hit-group offset, which Metal's intersection result does not carry, so sg binds each instance's offset beside the tables.
A procedural group's intersection and its any hit are one function on metal, since Metal runs no any hit after a box's intersection, which is why CHK-345 fuses them.
The motion tags double a static scene's traversal on an M4, nearly all of it `instance_motion`'s, so only a compile that may be bound a structure that moves takes them.
That is a package with `SOFTWARE_TRACE`: sg refuses a moving structure to every other, so a trace without the tags never meets one.
One macro rather than a flag per site keeps every function of a pipeline alike, since each is compiled apart and must link.

## EMIT-142

Every target swizzles its own vectors, spelled the same, so the text reads like the source and like hand-written HLSL.
Lowering every swizzle to a construction in the check pass was the alternative: nothing downstream would change.
It would also grow a temporary and a constructor at most swizzles of ported code, and leave a write through a swizzle no node to stand on.
A struct of the program is a struct in every target and no vector, so it keeps the construction.

## EMIT-148

dx12's text has to be right on every device that runs it, NVIDIA's included, which runs 32 alone.
The exact form, `[WaveSize(64)]`, fails the pipeline on such a device; the range form runs everywhere and prefers `n` where it can.
The range form is Shader Model 6.8's, past the 6.6 a host may target (EMIT-264), so a host targeting 6.6 asks the `none` fill of `wave_size`.
A preference is only a hint then, which the host still has beside the text.

## EMIT-265

What a shader model adds is often what a device has some other way, so a target's form of a construct is a choice beside whether the device has it.
NVIDIA's devices reorder and see micromaps through NVAPI at 6.6, and a draw's start can arrive in a root constant, so a fill names that choice per construct.
A feature stays what the device can do, and its fill how this compile writes it, which keeps the features one list across every target.

## EMIT-271

The draw's start is a block of its own, not two members appended to the `@inline` block.
An `@inline` block whose size depends on the target would break the host types generated from it, the one block every stage of a pipeline shares, and its 128-byte cap on dx12 alone.
Its offsets would follow the program's last member too, so a host would have to read them from the interface; at fixed offsets it writes two words with no lookup.
Space 9 already holds what a host writes as root constants at an address the interface names, so `b1` of it costs no new reserved space and touches no contract of sg's.
The first vertex of an indexed draw is its base vertex because SGL's `@vertex_index` is vulkan's, the fetched index plus the base, which is what `SV_StartVertexLocation` holds on 6.8.
A host that wrote the first index would draw the wrong vertices without any error, so the rule says it.

## EMIT-272

A host that lays out its own pipelines builds its layout from the slots a compile lists, and the address block was never listed.
Such a host could not know to cover set 3, binding 22, or to fill it, and a trace would read garbage addresses without any error.
It is listed as the output declares it, the text's way and SGL's own SPIR-V's, so the list stays what a reflection of the output would find.
The position rule is stated because the host has nothing else to fill the block by: it is the plan's numbering, which sg's own layout follows too.
slib passes the slot over rather than refusing it, as it refuses the draw start's, since sg's vulkan layout holds and fills this one wherever an acceleration member stands.

## EMIT-269

A ray set sizes its payloads, but a payload in no ray set, a callable's parameter among them, was sized nowhere.
A host compiling single entry points matched a stage's payload to a set by name to size it.
The size is the checker's `ray_data_bytes`, the one count a ray set and a `@raytracing pipeline` take too, so the three cannot disagree.

## EMIT-270

A `@raytracing pipeline` derives its attribute size from its groups, and with `.host` it takes the 32-byte cap, since a host's group is compiled apart.
A host that builds its own table knows its shaders, and each shader's signature fixes what it takes.
An entry point names its `A`, and one entry point cannot serve a triangle group and a procedural one (CHK-330).
So each states its size, and the table's is the largest of them rather than the cap.
The name and the shape let a host check a procedural group's hits against what its intersection reports, as CHK-330 checks a declared group.

## EMIT-149

The value is uniform only if no thread stores to `m` between the first thread's read and the last one's.
The barrier ahead of the read publishes what was stored before it, and the one after it keeps every later store behind every read.
Tint writes WGSL's own load for HLSL the same way.

## EMIT-154

A host struct written with no knowledge of HLSL places a `float3` in 12 bytes and starts the next value right behind it.
HLSL's constant buffers read in rows of 16 bytes, so a block laid out that way needs every member placed by hand there, and split where a vector crosses a row.
That is the cost `@padding(.none)` asks for, and why it is no default.
Every rule places the same, ordinary C++ struct, since every generated host type aligns to its scalar: `tg::vec3f` is 12 bytes at 4, `tg::mat4f` 64 at 4.
So the rule is EMIT-167's, and a struct a packed block holds would have the layout it has in a packed buffer.
`packoffset` was the first plan for dx12, and it cannot carry the rule.
It counts in 4-byte components, so a `half` at byte 2 has no spelling.
It stands only in a `cbuffer`, whose members are globals rather than fields of the `ConstantBuffer` every other block is read through.
Neither is needed: once no field crosses a row and a padding field fills each gap, dx12's own packing puts every field right behind the one before, which is where the form placed it.
A memory form on every target, rather than only where a target's own rule disagrees, keeps one shape of text for a promised layout.

## EMIT-161

WGSL and MSL name only a weak compare-exchange, so SGL offers the weak one as it is and builds the strong one on it.
Both are named for what they promise, so no call reads as one while meaning the other.
The weak one has to say whether it stored, since a spurious failure reads the expected value and stores nothing.
WGSL's own result is a struct no program can name, and the WGSL text writes every local's type, so `exchange_result[T]` is SGL's own and every target fills it.
HLSL's `InterlockedCompareExchange` is strong, and DXC writes SPIR-V's `OpAtomicCompareExchange`, which is strong too; strong satisfies weak, so HLSL needs nothing more.
SPIR-V's own `OpAtomicCompareExchangeWeak` is deprecated, and "has the same semantics as `OpAtomicCompareExchange`".
WGSL says "the `exchanged` member of the result structure may be `false` even if the `old_value` member equals `cmp`" (§ 17.8.5).
MSL describes its `atomic_compare_exchange_weak_explicit` by the strong effect alone (§ 6.16.4.4), but its name and C++ allow the spurious failure, so SGL assumes it.

The strong loop retries only a failure that read `expected`, so a real conflict, which read anything else, ends it at once.
No invocation ever waits there for another to do something, which is what deadlocks a spin lock in a SIMD group whose lanes cannot progress apart.
Each lane runs its own attempts and leaves when its own attempt says so, so lanes leaving at different iterations only reconverge after it.
It is lock-free rather than wait-free: a device may in principle fail a lane spuriously again and again, and no spec bounds it.
Tint and Naga write WGSL's weak one as the strong instruction on D3D and Vulkan, so only Metal could fail it spuriously, and its spec describes no such failure.
So the loop almost always runs once.
In WGSL a `break` is its only exit, so its behavior is {Next}, and the control flow after it is the control flow before it (§ 15.2.6), which keeps a barrier after the call legal.
MSL and HLSL have no static uniformity rule, and every thread leaves the loop, so a barrier after it is reached by all.

## EMIT-162

A helper invocation of a pixel stage runs for derivatives, or goes on after a `discard`, and its atomics store nothing.
What they read is no value at all: Vulkan says "values returned by atomic instructions in helper invocations are undefined", and WGSL that they "return indeterminate results" (§ 15.4).
D3D's helper pixels read 0 from an atomic that returns a value, and a pixel after its `discard` reads an undefined one (D3D11.3 functional spec, § 16.10 and § 16.13).
MSL says helper threads' "stores and atomic operations [...] have no effect on the underlying memory" (§ 6.11.1), and nothing about what they read.
So in a helper the strong loop's test, a failure that read `expected`, may hold forever, and a loop that never ends hangs the GPU.
MSL tells a helper by `simd_is_helper_thread()`, so the loop skips one, and gives `expected`, as meaningless as any value a helper reads.
HLSL's strong compare-exchange is one instruction, so it needs neither; SM 6.6's `IsHelperLane` would be the test if it ever did.
A compute stage has no helpers, so its loop needs no test.

## EMIT-163

WGSL has no test for a helper invocation, so its strong loop cannot be kept from one.
Bounding the loop would end it, at the price of a strong compare-exchange that may give `expected` without having stored, which is the weak one's promise under the strong one's name.
So WebGPU refuses the pixel stage instead, and the shader says what it means.
A weak compare-exchange in a retry loop of its own puts the loop in the shader's hands, where a helper's meaningless result is the shader's to handle.
A compute stage has no helpers, so it takes the strong one on WebGPU as everywhere.
The refusal is a feature, `helper_lane_query`, rather than a rule of the WGSL emitter, so it holds on every target, as EMIT-13 asks.
A pixel stage without the `require` is refused on the dev box at its line, and one with it is refused on WebGPU by name.
Once WebGPU can tell a helper, sg reports the feature there and nothing else changes.

## EMIT-219

The bodies hold on dx12 because D3D states its double arithmetic exactly.
The D3D11.3 functional spec's "64-bit (Double Precision) Floating Point" says "double-precision instructions match IEEE 754R behavior requirements".
Its one exception is the reciprocal, "permitted 1.0 ULP tolerance and the exact result if representable", which the bodies never take.
Its instruction list names `dfma` "double precision fused multiply-add", and the section says double instructions honor a subnormal rather than read it as zero.
So each addition, multiplication and `fma` the bodies take is correctly rounded, and the residual `sqrt` corrects by is exact, which is what bounds it to an ULP.
The rounding bodies clear bits, which needs no arithmetic to be exact at all.

## EMIT-256

vulkan gives the bodies nothing to stand on.
The Vulkan spec's "Precision and Operation of SPIR-V Instructions" says "The precision of double-precision instructions is at least that of single precision".
That covers the `OpFAdd`, `OpFMul` and `Fma` the bodies are made of.
Its table states `fma()` as "Inherited from OpFMul followed by OpFAdd", so a vulkan `fma` need not round once, and the residual `sqrt` corrects by may itself be wrong.
So on vulkan the bodies would be slower and no better bounded than the driver's own instructions, and their correction is not even sound there.
The same table states `round`, `roundEven`, `trunc`, `floor`, `ceil` and `fract` as "Correctly rounded", `inversesqrt()` as 2 ULP, and `sqrt()` as "Inherited from 1.0 / inversesqrt()".

The choice is by API rather than by route, since that is where the instructions differ.
`target_api` already tells the two apart, and both vulkan routes end as SPIR-V, so writing the same instructions from each keeps them computing alike.
DXC hands a double to its own `floor` or `sqrt` as a float even for SPIR-V, an `OpFConvert` on either side of the float instruction.
Its inline SPIR-V, `[[vk::ext_instruction(8, "GLSL.std.450")]]`, takes the double as it is, which is the device of EMIT-225.

## EMIT-280

DXIL records a typed UAV's component type, and DXC writes `UNorm` for `unorm float2` where a plain `float2` is `F32`.
The view's format is UNorm, so the template that says so is the one a validator or a driver can check the view against.
D3D12 also accepts a plain `float2` over such a view; the stricter template was chosen.
It is limited to the six formats that came with it, so no text of a format SGL already had changes.

## EMIT-278

Nothing reads a query after its loop but its committed hit, which an abort keeps, so the abort changes no answer.
It does tell the driver the traversal is over, and it keeps one rule for every early exit instead of a judgement of which exits a target needs it for.
A commit that ends the search marks the search ended rather than aborting at once, since the body may still read its candidate, and a candidate read after an abort is one no target defines.

## EMIT-281

A port is checked against its original by comparing what the two compute, and a strict scope is where that comparison is asked to hold bit for bit.
Every route of one scope therefore computes the one sequence of operations the rule names, rather than what each target's compiler or driver picks.
Three gaps were measured where it did not (the contrails and volume-clouds ports, NVIDIA RTX 5080).
DXC lowers HLSL's `mul` of a matrix and a vector to chains of DXIL's `FMad` even under `-Gis`, and NVIDIA evaluates those fused, while `*` and `+` written out stay separate.
`dot`, `OpDot` and SPIR-V's matrix products leave the order of the sum to the driver, and a Vulkan difference came from exactly that.
NVIDIA folded SGL's own DXIL call `Exp(Log(x))` of `pow(x, 1.0)` to `x`, where DXC's call marked `!dx.precise` was kept.

`smoothstep` is written `t * (t * (3 - 2t))`, which is DXC's grouping.
It and the written definition's `(t * t) * (3 - 2t)` each round three times with no cancellation, since `2t` is exact and `3 - 2t` is at least 1.
So both are within about `3 * 2^-24` of the exact value, relatively, and both are exact at 0 and at 1.
They differ for a tiny `t`: where denormals are flushed, `t * t` is zero below about `1e-19`, and `t` times the larger `3 - 2t` first is not.
So the one DXC already writes is also the better of the two.

The geometry and the blend follow the same rule, since each hides a dot or a sum the target orders its own way.
Where a function has several written forms, the one kept is DXC's, so the text route under `-Gis` already computed it.
`mix` is `a + t * (b - a)`, DXC's `lerp`: one product, and exact at `t = 0`; `a * (1 - t) + b * t` has two and is exact at both ends.
`reflect` computes its scalar `2 * dot(n, i)` first, as DXC does, so the vector sees one product and one difference per lane.
`refract` keeps DXC's steps and its ordered compare, so a NaN `k` refracts to zero on every route.
`normalize` is the exception: DXC multiplies by `rsqrt` of the dot.
`rsqrt` is no correctly rounded operation, and DXIL's `Rsqrt` and SPIR-V's `InverseSqrt` each carry their own vendor's error.
A division by a square root is two operations every route writes alike, so at `.precise` and `.ieee` every route writes `v * (1 / length(v))` instead.
Below them nothing is promised of the order, and each route keeps its own form: a target's own `normalize`, or DXIL's `rsqrt` of the dot.

A transcendental is no basic operation: each vendor computes `exp2` or `sin` its own way within the precision its API states, and no flag makes two of them agree.

## EMIT-294

Shaders write `pow(x, 2.0)` and `pow(x, 5.0)` constantly, and a target's `pow` is two transcendental operations, a log and an exp.
A chain of at most 14 multiplications does the same for any `n` below 256.
A multiplication is correctly rounded, so `pow(x, 2.0)` is `x * x` to the last bit and a power of two is exact, where `exp2(y * log2(x))` is only within a few units in the last place.
The log also has no value below zero, so a base a hair below zero, the rounding of a difference, is NaN through it.
The chain has a value there, and the guard still reports the base all the same, since EVAL-87 is unchanged: a negative base is a bug the author fixes with a `saturate`, not one the chain hides.
Drivers treat the transcendental form differently, too: NVIDIA folded SGL's DXIL `Exp(Log(x))` of `pow(x, 1.0)` to `x` (EMIT-281), so the same source computed differently by route.
One rewrite of the core tree that every target prints makes every route compute the same operations, the interpreter included.
256 bounds the chain at 14 multiplications; past it the two transcendental operations cost about as much, and a larger integer exponent is rare, so the rule promises nothing there.

## EMIT-300

Shaders write `pow(x, 0.5)`, `pow(x, -1.0)` and `pow(x, 1.5)` nearly as often as an integer power.
A target's `pow` computes each with two transcendental operations, where a square root, a division and EMIT-294's chain do.
A square root and a division are basic operations each API states within an ulp or two.
So these forms are cheaper, and closer to the true power than `exp2(y * log2(x))`, whose error grows with the product it raises 2 to.
`-n` takes the chain first and one division after it, rather than the chain of `1 / x`: the cost is the same, and only one operation rounds the reciprocal.
The levels differ only where they differ for every operation.
`.fast` and `.specials` already let a target divide through an approximate reciprocal, and `rsqrt` is one instruction where a square root and a division are two, so `-0.5` is `rsqrt` there.
At `.precise` and `.ieee` every route must compute the same operations (EMIT-281), and `rsqrt` carries each vendor's own error, so `-0.5` is `1 / sqrt(x)` there, as `normalize` is.
`-(n + 0.5)` follows the same split: below `.precise` it is `-n`'s reciprocal of the chain times `-0.5`'s `rsqrt`, and at `.precise` and `.ieee` one division of the chain times the root.
At `.fast` a target flushes denormals, so a chain that falls below about `1.2e-38` is 0.
Its reciprocal is then `+inf` where the true power, above about `8.5e37`, is finite; `.fast` gives up exactly such values.
At `.ieee` the special values of `-n` come out as IEEE 754's `pow` gives them with nothing added: `1 / ±0` is `±inf`, and `1 / ±inf` is `±0`.
The square root of `-0` is `-0`, and the chain of `-0` is `+0` for an even `n`, so the root alone and its product with such a chain are `-0` where IEEE's `pow(±0, n + 0.5)` is `+0`.
`.ieee` adds 0 after the product rather than to the root, which makes it `+0` for every `n` and changes no other value (Julius, 2026-12-02).
Below `.ieee` a zero's sign is a target's own.
Where the forms differ from IEEE's `pow` otherwise, the base has no value by EVAL-87: `-inf`, and `-0` to a negative power.
`0.25`, `0.75` and every other fraction stay as they were, a target's own `pow`.

## EMIT-305

A division costs a GPU more than a product: a reciprocal on its special-function unit, which runs at a fraction of the arithmetic rate, and a multiplication.
A division that must be precise costs a longer sequence still.
A division by a constant need not pay it, since its reciprocal can be computed when the shader compiles.
A driver may fold it so, but nothing in DXIL or SPIR-V makes it, so SGL computes it.
The volume clouds' pixel shader took 33 divisions on SGL's SPIR-V, and 16 once those by a constant were products (2026-12-03).
Its DXIL had already made the product for a float alone, lane by lane at its writer, so the two routes differed.
The rule now lives in the IR both routes share, for every float type, and is no longer the DXIL writer's.
`.fast` may divide through a reciprocal (EVAL-6), and `.specials` is `.fast` that also gives NaNs and infinities, so both take every constant divisor (Julius, 2026-12-03).
The reciprocal rounds once and the product once, so the result is within about two units in the last place of the quotient.
That is inside the 2.5 units D3D and Vulkan state for a division at those levels.
The product keeps what `.specials` keeps: the reciprocal of a finite, nonzero, normal divisor is finite, nonzero and of its sign.
So an infinite or NaN operand and a zero's sign come out of the product as they come out of the division.
A quotient at the edge of overflow may not: `x / c` that rounds to infinity may be the largest finite float as `x * (1 / c)`.
That happens when the rounded reciprocal is below `1 / c`, and a division within 2.5 units may do so too.
A double's reciprocal rounded again to a float or a half is the exact one rounded once, since a double's 53 bits are past twice either's and two more.
A power of two's reciprocal is exact where it is normal, and a product by it rounds the same exact value the division rounds.
So the two are one IEEE result, denormals, zeros' signs, infinities and NaNs included.
EMIT-281's levels keep that result, so `.precise` and `.ieee` take the product of such a divisor too (Julius, 2026-12-03).
Any other divisor's reciprocal rounds, which those levels do not allow.
A divisor that is a denormal, or whose reciprocal is no normal number, keeps the division at every level.
A level that flushes denormals would read a denormal divisor as zero, or make a denormal reciprocal zero and every product with it zero, where the quotient is a normal number.
An infinite reciprocal would make a zero divided a NaN.
A divisor that is not constant keeps the division.
`x * (1 / y)` computes at run time what a driver's own fast division computes, a reciprocal and a product, so it saves nothing.
It would also take from the driver the choice of a precise division where the level asks for one.
DXC's code is an observation, not a goal: from `-Gis` on it keeps every constant division but a power of two's on DXIL, where SGL's own routes write the product.

## EMIT-306

A loop counted in an integer and tested against a float is common in ported shaders: `while float(i) <= iterations`, `iterations` a float that inlines to 7.0.
DXC's LLVM turns that test into an integer comparison, and SGL's routes wrote the conversion and a float comparison.
So a driver sees a loop of an integer exit from one route and of a float exit from the other, and may treat the two apart.
NVIDIA's dx12 driver did in the volume clouds' density loop, whose body divided by `iterations`.
It rounded that division one way in DXC's loop and another in SGL's: 71 components apart at up to 41 units in the last place on the strict bake (2026-12-04).
An integer exit is also one conversion less in each iteration, and a test a driver can count its loop by.
Julius chose the rule for every level, since it is exact (2026-12-04).

The proof needs two properties of the conversion, which every rounding IEEE 754 names has, to nearest or toward zero alike.
It is exact on every integer of magnitude `2^p` and below, which a float of `p` significand bits holds.
And it is monotone: `i <= j` gives `float(i) <= float(j)`, since rounding never swaps two values.
A target that keeps a half's conversion at a float's precision (EVAL-96) keeps both properties.
Take a finite `c` with `|c| < 2^p` and `k = floor(c)`: then `k` and `k + 1` lie within `2^p`, so both convert to themselves.
Where `i <= k`, `float(i) <= float(k) = k <= c`.
Where `i >= k + 1`, `float(i) >= float(k + 1) = k + 1 > c`.
So `float(i) <= c` holds exactly where `i <= k`, for every integer `i`, whether `i` converts exactly or not.
`<`, `>=` and `>` follow alike with the ceiling, and `==` is `<=` and `>=` together.
The bound is tight: `2^24 + 1` lies halfway between two floats and rounds to `2^24` on the tie.
So `float(2^24 + 1) <= 2^24` holds and `2^24 + 1 <= 2^24` does not.
A check over every `int` against constants on both sides of the bound found that case and no other (2026-12-04).
SGL converts an integer to the float of its own width alone, and each of those has integers past `2^p`: a short's past 2^11, an int's past 2^24, a long's past 2^53.
So the bound applies to every conversion SGL has.
A NaN or an infinity decides a comparison outright, which nothing here needs to fold.
A denormal stays because a target that flushes reads it as a zero: `float(0) <= -1e-40` holds there and `0 <= -1` does not.
Below `.ieee` either answer is the comparison's, and leaving it keeps the rule exact at every level without asking which.

## EMIT-307

NVIDIA's vulkan driver after release 610.88 places an array of `struct { float3; float }` written whole otherwise than an index reads it.
The whole-array write packs the scalar into the `float3`'s padding, and the access chain reads it 16 bytes later, so a row past the first reads another's fields.
[The bug's entry](../../../../../../../docs/bugs-external/nvidia-vulkan-vec3-struct-array-composite-misplaced/readme.md) reduces it to hand-written SPIR-V the validator accepts.
A store per row reads right there, as DXC's SPIR-V, which stores element by element, always did.
The rule holds only where sg reports the feature and only for a table of that shape, since an initializer is what every other driver and table should keep.
A fixed driver gives the feature an upper release, and the rule goes when no supported driver needs it.

## EMIT-282

At `.fast` and `.specials` a target may keep a half at a float's precision (EVAL-96), so a driver that folds `(x as half) as float` into `x` is right there.
Above them the conversion rounds, and Mesa's NIR folds the pair anyway: its algebraic rule takes any `f2f` of an `f2f` not marked exact.
A conversion carries no `NoContraction` in DXC's SPIR-V, and SPIR-V names the decoration for arithmetic instructions alone, so nothing a program writes marks one exact.
Mesa marks a decorated `OpFConvert` exact all the same, and `spirv-val` takes it, so SGL's own SPIR-V keeps the rounding at no cost.
DXC's text has no such decoration, and its pack and unpack cost RDNA 3 one instruction more than a conversion that rounds: a price `.precise` pays, on the drivers that need it alone.
Intel's vulkan driver folds that pack and unpack instead, and rounds the cast pair, so the spelling is the device's, as CHK-561's is.
Intel's dx12 and NVIDIA's vulkan fold the cast pair too; neither has a spelling here yet, so neither grants the feature.

## EMIT-309

A target's own remainder is not one operation but a driver's choice, measured on an Intel Arc B580, an NVIDIA RTX 5080 and an AMD Radeon in 2026-12.
On dx12 DXC writes DXIL's `frem` for both `%` and `fmod`, and Arc computes it as DXC's own `fmod` formula.
NVIDIA computes it as the textbook form, which gives `b` itself where the quotient rounds up to an integer, and AMD exactly but for quotients past 2^24.
On vulkan, DXC writes `OpFRem` for both, and every driver computed it bit for bit as the textbook form.
No GPU divides exactly, D3D allowing 2.5 ULP, so none of those is exact, and the same shader wrapped a pattern's coordinate a whole period away on one card and not on another.

Written out, every target computes what its level licenses, the same on every card.
The textbook form was the fastest form on every card, so it is `.fast`'s; the two selects of `.specials` cost about one ns a thousand remainders on Arc.
The corrected quotient was exact on all three cards and both APIs while `|a / b|` was below 2^24, their divisions being nearly exact.
The rule claims 2^22 alone, where a division of the 2.5 ULP D3D and Vulkan allow still truncates to a quotient at most one away.
Correcting `q` and computing `r` again matters, since adding `y` to a negative `r` loses bits where `q` was too small.
It costs about 6 ns a thousand remainders more than the textbook form on Arc, 1.5 on NVIDIA and 140 on AMD.
`.ieee`'s long division is exact for every pair, large quotients and denormals included, even on NVIDIA's vulkan driver, which keeps no denormal, since its steps are integer ones.
Where the corrected quotient holds, `.ieee` costs no more than `.precise`.
