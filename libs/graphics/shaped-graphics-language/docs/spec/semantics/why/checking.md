# Why: checking

*Tracer: deliberately thin.*

The reasons behind the rules of [checking.md](../checking.md).
Nothing here is normative.

The pass as a whole follows the [compilation model](../../incubator/compilation-model.md): name resolution, type checking and evaluation cannot be separated.
Overloading is by type, so even an unqualified name needs types to resolve, and a type expression may need evaluation.
So there is no resolver that runs first and no tree of resolved names: there is one demand-driven pass.

## CHK-2

Placing the prelude in front needs no multi-file compilation, and placing the modules behind it needs none either.
Every file stays a file of its own: concatenating the texts would have been less code, and every span would then be off by what stood in front.
A position is the whole name of a file, since nothing else about it is known to the pass: a caller keeps the names, and the program's file is always the last one.

## CHK-346

This is a tracer of the [compilation model](../../incubator/compilation-model.md), which compiles a module against the interfaces of the ones it uses.
Here every reached module is checked together with the program, in one pass, and nothing is kept between compiles.
That is what made modules cheap enough to arrive before interfaces; the input, a list of named files, is what the interface work grows from.
A library file without a `module` line is a program of a module directory, which is how a package's own shader directory can be one.

## CHK-347

A `use` brings in the module's name only, so a foreign name is always written qualified and the reader never wonders where one came from.
It is the file's own, as an import is in most languages: a file's dependencies read from its head, and deleting a `use` cannot break a sibling.
Both are the strict end of their choice: a wildcard import, and a `use` shared across a module's files, would each add to what compiles and break nothing.

*Decided with the maintainer on 2026-11-09:* a dotted module name is flat.
`sv.scene` is one name, which keeps two libraries' `scene` modules apart and nests nothing.
So a module `sv` and its declarations are no part of `sv.scene`, and a module's place in a directory says nothing of its name.
`use sv.scene` binds `scene` because code names the module it uses by its own name, as it did before names had dots; `as` is there for the clash.
Nesting modules was set aside: it raises what `use sv` checks and reaches, which nothing so far needs.

## CHK-349

Within one pass a loop of modules would check, since compilation is demand-driven per symbol.
The compilation model compiles a module against the interfaces of the modules it uses, which only an acyclic graph allows.
Refusing the loop now keeps every program written today compiling once modules compile apart.

## CHK-350

Each refusal is something the tracer has no model for yet, and each lifts without breaking a program.
A file-scope sampler is numbered among its module's, and two modules' would claim one index.
An operator cannot be written qualified, so a module's would need an import rule of its own.
Two bindings of one name in one list would be one name twice in the target text and to the host.
A library's entry points are built when a program file states them, so a compile builds only its own.

## CHK-7

One mistake is one diagnostic.
A name that does not resolve makes its `let` untyped, and every use of that local would otherwise report a mismatch of its own.
The reader fixes the first line and the rest vanish, so the rest were noise.
A constructor call keeps its struct type even with a bad argument for the same reason: what the call is was never in doubt.

## CHK-8

The tracer carries one program, and the language is far larger.
A construct outside it has three possible fates: a crash, a guess, or a diagnostic.
A guess is the dangerous one, because it compiles, and a shader that compiles to something else is found on screen and not in the editor.
One kind for all of it keeps the list of what is missing searchable: every `unsupported-yet` in the source is a line of the roadmap.

## CHK-17

A pipeline of passes needs an order of declarations, and an unordered scope has none.
Demand gives the order for free: a struct's field asks for its type, and that type is compiled from inside the struct.
The four states are written so that "in compilation by somebody else" can later mean "await it", which lets one module compile wide.
With plain recursion, as today, the same state can only mean a cycle.

## CHK-20

A body is needed by a caller for two reasons only: to infer a return type and to inline the call.
Inlining reads the side tables of a body that was checked on its own, so it demands nothing.
Inference does demand the body, and only of a function that asks for it, by CHK-135.
Checking every other body after the signatures keeps an overload set usable from inside one of its own members.
With a demanded body that would be a cycle, since resolving the name asks for every candidate.

## CHK-30

The alternative to a name is an id in the attribute, `@builtin(normalize_vec3)`, and it says everything twice.
A name keeps the prelude readable as the documentation of the builtin functions, which is its second job.
The parameter types are part of the key because an overload is what differs: `dot` on `vec3` and `dot` on `float3` evaluate alike and are still two records.
Keying by name alone made every overload need a name of its own somewhere in C++, and that second list is what the registry removed.
The registry reads its keys back from its own text, through the parser, so a record states its signature once.

## CHK-37

An operator function needs a name because every function has one, and `transform_position` documents what `mat4 * pos3` means.
If that name were in scope, the prelude would take dozens of plain words away from every program: `add`, `multiply`, `scale`.
Hiding it costs nothing, since the operator is the better spelling of the same call.

## CHK-43

A binding is a global of the target, or a local function that is inlined, so there is never an argument to pass.
The list is an effect annotation: it says what a function may touch, and the check is that it touches nothing else.
The [binding effects](../../incubator/binding-effects.md) idea has the second, later half: that every callee's list is satisfied.

## CHK-53

`let x = x * 2.0` is how a value is refined step by step without a `mut`, and without inventing `x2` for every step.
Rust made the same choice for the same reason, and a shader is mostly such chains.
Every local is a local of its own, so the flat tree never sees a name twice: the emitter mints `x`, `x_1`, … as it mints every name.

## CHK-54

`let length = length v` is the same refinement CHK-53 allows, and the prelude holds enough common words that forbidding it would forbid the idiom.
An ordered scope cannot be ambiguous: the newest declaration is the one in effect, so there is nothing to report.
One namespace keeps that rule whole — a local does not hide a name in one position and leave it visible in the next.

## CHK-188

A new function or type in the prelude must never break a program that already used its name.
With one shared scope, every prelude addition would be a `duplicate-declaration` somewhere.
Only a clash inside one unordered scope is an error, since there no order says which declaration is meant.
Overload sets still join across the two, so declaring `dot` for a struct of the program's own adds to the prelude's `dot` rather than hiding it.

## CHK-192

Joined overload sets would otherwise reopen CHK-188's problem for functions: a prelude that gains a signature the program already declares makes every call of it `ambiguous-overload`.
The rule is special to the prelude because the prelude is special: nobody writes it into the program, it is placed around every file implicitly.

## CHK-110

An inner block shadows by CHK-53, the way the same block does, and what it declares is gone behind it.
Two blocks beside each other share nothing, so the same name in both is fine: that is no shadowing, and guard clauses need it.

## CHK-115

The two ranges are the loops a shader writes, and each says what its variable is by its values (EVAL-56, EVAL-101), so neither is written in terms of the other.
`..=` is no `..<` one past its last value: that value does not exist where the last is the largest `int`.

## CHK-116

A function evaluates its arguments before it runs, and `a and b` must leave `b` alone where `a` is false.
So no `@operator` function can stand behind the two, and `not` joins them because the flat tree has a node for it.

## CHK-124

`while 0 < 1:` runs forever, and the rule still says that what follows it is reachable.
A rule that looked at the condition would make a program's validity depend on what the compiler can prove constant, and that moves with every release.
`loop:` is how a program says "forever", and the rule takes it at its word.

## CHK-129

The language's model was that a body is checked where it is inlined, since a generic has no types before that.
A function that is not generic means the same at every call, so its body is checked once.
Checking once is what reports an error in a function nobody calls, and what reports it one time where three calls would report it three times.
A generic body is checked per instance (CHK-338), and keeps both properties as far as it can: its names are checked where it is written, and an error is reported once.

## CHK-131

A binding is a global of the target, so a callee reads it without being handed it.
The list on the caller is what keeps that visible: an entry point's list names everything its shader touches, and the pipeline layout follows from that list alone.
The check is per call and needs no walk: each caller answers for its callees, so the chain closes by induction.

## CHK-72

Without implicit conversions a match is exact, so two matching candidates have the same parameter types.
That could be reported where the second one is declared.
It is reported at the call because a declaration's parameter types are only known once it is compiled, which a call demands and a declaration does not.
Once conversions exist, ambiguity at the call is the rule that is needed anyway.
With conversions, a best candidate is needed as well: CHK-254 ranks by chain length, and two candidates that each win somewhere have no best.

## CHK-243

A default is a small prologue of its function: it runs where the call stands, once per call that leaves its parameter unfilled.
But it is written in the function, and it reads what the function's scope reads.
Resolving it where the call stands would make `shade(n)` mean something different in every file that calls it, and none of that would show in the signature.
Checking it once at the declaration is what lets a call bind without checking an expression per candidate.

## CHK-247

Dot and free calls collect the same candidates so that the spelling is a choice of style and nothing else.
A generic function then never has to prefer `a.foo()` to stay general, and no API is reachable only one way.
Searching the first argument's type scope is argument-dependent lookup restricted to one argument, which is what keeps the set small enough to predict.

## CHK-251

Naming an argument for the reader's sake should cost nothing, so `make_light(color = c, 2.0)` binds.
A positional argument whose parameter depends on the names written before it is what the rule excludes: `make_light(intensity = 2.0, c)` would bind `c` to whichever parameter was still empty.
The strictest rule, positionals before any name, would reject the first call, and relaxing it to this one later would change nothing already written.

## CHK-254

A single number per candidate, the sum of its chains, would let a candidate win by being much better at one argument and worse at another, a trade the reader never asked for.
Dominance resolves a call only where one candidate is at least as good everywhere, and every call it resolves a sum resolves the same way, so relaxing it later breaks nothing.

## CHK-256

The spelling says what the writer means: a property is read, a function is called.
It takes no part in resolution, so the error always names the fix rather than reporting that nothing was found.
A free call may reach a property so that generic code can write `length v` for anything that has a length, whether it is a property or a function.

## CHK-62

A bare name inside a method was first read through `self` too, and that put a field of the receiver between a local and every name of the module.
Every lookup that starts from a name then had to know about the receiver, and two of them did not: `frame.x` in a method found a binding `frame` before a field of that name.
Writing `self.frame.x` makes the receiver a name like any other, and a body reads the same wherever it is moved.
A field's default is the exception that is none: it reads the constructor's parameters, and no receiver exists while they are bound.

## CHK-253

A literal leaving its default type is one step of its chain, so dominance alone ranks calls of literals.
Free conversion with a count of the literals kept at their type broke ties by summing over the arguments, which CHK-254 rejects for chains.
`f(1, 2, 3)` would then pick the candidate that keeps two literals over one that keeps the third.
With the step, `f(1)` still picks `f(x: int)` over `f(x: float)`, and a call each candidate wins somewhere is ambiguous.

## CHK-312

A constant integer conversion that changes its value is refused (Julius, 2026-12-01), as `let s: short = -40000` is and as a constant whose arithmetic overflows is.
A constant holds the value it states, so one whose conversion would lose it states something else than it shows.
Code that wants the low bits says so: it masks into the type first, `ushort(x & 0xffffu)`, or computes in an unsigned type.
A conversion at run time keeps the low bits, since no check sees its value (CHK-197).

## CHK-580

The programmer stated the type at the conversion, so the literal is of it, as Go converts an untyped constant (Julius, 2026-12-01).
Before, `0x8000'0000 as uint` was refused while `x & 0x8000'0000` was accepted: the `&` gave the literal a `uint` to meet, and the `as` gave it none.
A literal took its default type first and converted from there, so a value an `int` does not hold had no way in through `as` but a suffix.
The rule reinterprets nothing: a literal the type does not hold converts as an `int` value would, so `-1 as uint` means what it meant.
Floats are left out on purpose: `1.5 as int` truncates as it did, and an integer literal converted to a float keeps rounding as an `int` value does.

## CHK-257

An operator over literals alone meets whatever operators the prelude declares, and a prelude that adds one of the literals' own type would change the answer.
`7 / 2` is `3.5` through the float `/`, and `3` through an int one.
The call names no type, so no answer is the reader's, and the error asks for one.
Folding literals in the front end would settle it for good, as the [literal-types](../../incubator/literal-types.md) incubator sketches, and nothing written under this rule changes meaning then.

## CHK-269

A hex literal is how a mask or a bit pattern is written, and a mask that means one number as a `uint` and another as an `int` is the surprise to avoid.
Reading it as the number it spells is CHK-253 as it stands, so no rule of its own decides what it converts to.
A pattern with the top bit set belongs in a `uint`, or is built with `int.from_bits`.

## CHK-313

`/` and `%` are where an integer answer and a float answer differ, and a reader of `1 / 3` cannot tell which the writer meant.
Folding literals, which the [literal-types](../../incubator/literal-types.md) incubator sketches, makes that expression an error rather than a silent `0`.
Refusing it now means nothing written today changes meaning when folding lands, which is CHK-257's reason carried over to the day `int` gained a `/`.

## CHK-394

`1 + 2` was the `int` sum of two literals, so it did not take a `float` parameter that `3` takes, and `(1 + 2) * 0.5` had no overload.
Folding makes "what is the type of `1 + 2`" stop being a question: it is the literal `3`, which converts as `3` does.
The value is the language's, not a target's: an integer is held in 64 bits as a written literal is, and is judged where its type settles, so an overflow is an error rather than a silent wrap.
A float folded in 64 bits and rounded to the type it settled at, until EVAL-153.
A chain of double operations rounds at each step and again at the end, and gives a value no IEEE execution of the type gives.
So a float literal folds as its type's own operations, which is what every level allows, `.ieee`'s reference among them.
Integers still fold exactly, since an integer literal holds its value or is refused.
Only the prelude's operators fold, since a program's own operator is a function whose body the literals are handed to.
The incubator's open questions stay open: whether a literal type survives inside a tuple, and what a generic function sees.

## CHK-81

A literal converting by a call of the type's name gets defaults, named arguments, named-only parameters and the evaluation order from the call rules.
There is no second set of rules for making a struct from values.
Every function of the name takes part, so a program that adds `fun ray(.from: pos3, .to: pos3)` can write `{from = p, to = q}` where a `ray` is expected.

## CHK-106

Whether a call has an effect decides what the compiler may leave out around it, and only the declaration can know.
A builtin is a name the compiler maps to something in each target, so its purity is a fact about the target's function, and the prelude is where such facts stand.
The default is the safe side: a builtin nobody marked keeps its place among its neighbours, which costs a local and never a wrong result.

## CHK-97

Full inlining is the language's model, so a target never sees a function of the program, a generic or a lambda.
An emitter that reads the AST would have to know all of them, five times over for five targets.
The flat tree is the narrow waist: whatever the front of the language grows into, an emitter reads the same few node kinds.
It keeps every AST node and every call site so that a position in the emitted text can still be traced to the source, through the calls it was inlined through.

## CHK-104

The emitted text is meant to be read, so a local keeps its name wherever it can.
Inlining puts the locals of many functions into one, and two of them called `n` must not meet.
A mint that every name passes through makes a collision impossible by construction, where a check after the fact could only find one.
The module-level names are taken first because a target has one namespace where SGL has two: a local `normalize` would hide the builtin it is about to call.

## CHK-135

A caller needs a signature, and the signature of such a function is not known before its body is.
So the body joins the demand, for these functions only.
Every other body is still checked after all signatures are known, which is what keeps an overload set usable from inside one of its own members (CHK-20).
The price is the one CHK-136 names, and it is the honest one.
Two functions that infer their results from each other have no result, and nothing short of a written type can give them one.

## CHK-137

A call may have been written for its effect, and a function with a value is no less callable for it.
Whether a PURE call is worth a statement is a question about the program, and the AST pass already asks it, as the warning `no-effect`.
Refusing here what the AST pass only warns about would make the two disagree.
Any other expression as a statement has nothing it could be for, so it stays refused until something gives it a meaning.

## CHK-138

The split is by who writes the file, which is also what each needs.
A builtin needs C++ behind it: an evaluator, a spelling per target, a layout.
So C++ is the source of truth, and the file is generated from it: one record per builtin, and nothing that has to agree with it.
The generated file is committed all the same, since the prelude is the documentation of the builtins and a diff of it is how a change to them is reviewed.
`core.sgl` is what needs no C++: ordinary SGL that is checked and inlined like a program's own functions.
Until SGL has generics a program may declare, an overload family cannot be written once in SGL, so the registry's C++ loops write the families out and `core.sgl` holds next to nothing.
`raytracing.sgl` is a file of its own because it is large and has one topic: the trace, its vocabulary, and the software traversal webgpu runs.

## CHK-150

An enum that converts to `int` is an `int` with a nicer spelling, and the conversion is what makes it one.
Once `light_kind` can be added to 1, every guarantee the type was declared for is a convention rather than a rule.
The compiler stops being able to tell a case from a number that happens to be in range.
So nothing converts implicitly, which is the position it is possible to relax from.
`value as int` is the first relaxation, spelled out at the use and always defined, since every case is a value of the `int`.
`n as light_kind` still waits in [enum futures](../../incubator/enum-futures.md): an `int` that names no case would be undefined behaviour the language has no profile for yet.
Starting strict costs a cast somebody has to write; starting loose costs the type.

## CHK-154

A pattern language is the obvious thing to build here and the wrong thing to build first.
`scrutinee == pattern` is one sentence, it needs no new node family, and it subsumes everything the first version wanted.
A leading dot is an expression, a literal is an expression, and `_` is the one shape that is not.
It also decides the `int` scrutinee for free, which a pattern language would have had to decide separately.
What it gives up is exhaustiveness, which equality can derive only over a closed set — hence CHK-159's narrow rule.
[patterns](../../incubator/patterns.md) is the step after, where an arm destructures and binds, and where exhaustiveness becomes a real analysis rather than set membership.

## CHK-160

Two reasons, and they point the same way from different ends.

A `case` that is a value must produce one on every path, which is the property CHK-125 already asks of a function body; a scrutinee that matched no arm would leave it with nothing.
And WGSL refuses a `switch` without a `default` outright, so an emitter has to invent one whatever the language says.
Inventing one silently means a value the program never wrote, in the one place a reader would not look.
Asking the source for it costs a `_` and makes the missing case a diagnostic instead of a zero.

## CHK-171

A buffer's host name is what sg matches a bound view against, and what a shader package's generated table states.
No target binds by name: HLSL by register, SPIR-V by set and binding, WGSL by `@group` and `@binding`, MSL by index.
So the host name need not be an identifier of any target, and the path is the one name that is injective and needs no rule for a reader to learn.
`a_b.c` and `a.b_c` stay two buffers, where any identifier built from them would clash.
The identifier a target writes is the emitter's to mint (EMIT-85), and the text reports the pair (EMIT-95).
A module's binding is qualified because a program may declare a binding of the same name, `sky` beside `scenes.sky`, and both may stand in one pipeline's layout.
Named bare, the two would be one name to sg, which matches a view to its slot by it.

## CHK-197

SGL's semantics are the intersection of what the targets' fast native operations guarantee, and no operation pays a tax on every target to be defined where one target leaves it open.
Each target writes `x as int` as its own native conversion, and those agree only where the truncated value fits: SPIR-V, for one, leaves every other float undefined.
Defining saturation and a NaN of 0 would mean a clamp and a compare around every conversion on the targets that do not do it natively, in shaders where a conversion sits in the inner loop.
A program that needs a defined result clamps before it converts, and pays for it only where it asks.
The interpreter still has to give some value, and saturation is the choice that is right on the most hardware.

## CHK-396

A shader ported from HLSL, GLSL or MSL writes `float(i)`, and every one of those languages reads it as a conversion.
Refusing it would only send the author to `as`, and a second meaning would be worse than none.
So the call is exactly the conversion `as` is, with the same overloads and the same unspecified values, and never a reinterpretation of bits, which `from_bits` is.
A type `as` does not reach stays unreachable this way too, so `bool` keeps its one explicit spelling.

## CHK-219

A shader builds tables from constants: weights normalized by their sum, sizes derived from a radius, a basis from its axes.
A shader language carries no API to keep stable here, so the rule is the widest one that stays sound: whatever is computable before the program runs.
The abstract machine is what decides it, since it is what a test runs on already, and what it computes is exactly what a run of the same expression gives.
That is why the arithmetic is `f32` and not `f64`: a const and the same expression in a body agree to the bit, on every target, because every target reads the literal.
Whether a const may ask for more precision is `question-sgl-const-f64-evaluation`.

## CHK-225

A `bool` line is a check rather than a line under a `check` keyword, because the keyword would sit on every line of every test.
`assert` already covers the case that stops, so a second keyword would differ from it only in going on.
The cost is that what a statement means depends on its type, so the AST pass leaves `no-effect` in a test to the check pass (AST-140).
A call made for its effect that returns a `bool` becomes a check without saying so, which in a test is almost always what its author forgot to write anyway.

## CHK-226

The rule exists so a test cannot pass vacuously by mistake: a last line that computes and checks nothing is almost always a check its author meant to write.
EVAL-78's `no-check-ran` catches a run that checked nothing too, but only when the test runs; this rule says so when the test is checked, in the editor.
A test whose asserts are what it checks pays one line for it, `true // why`, which also says why it checks nothing else.
A test that expects `.fail` or `.assert` is exempt, since it cannot pass without its run failing: it is fail-closed already.

## CHK-317

A function value is a compile-time entity (the incubator's inferred-comptime idea), and the parameter is the one place it can be spelled so that every call through it is known statically.
A local or a field of function type would need a function value at runtime, a tag and a switch at every call, which breaks the performance contract without saying so.
Ray tracing is the first user: a trace takes its candidate decisions as functions, and the software traversal calls them inside its loop.

## CHK-315

A mut parameter is written on its type because that is where `mut` already stands for a geometry stage's stream, and for the access of a resource.
A `mut` on the name, `mut p: T`, would give one idea two spellings in one signature.
The ray-tracing stages are the first users: a payload is the caller's place, as DXR's `inout` is.

## CHK-316

Marking the argument keeps an effect on a variable visible where it happens, which the function model asks of every call.
An exact type is what a place needs: a conversion would make a temporary, and the callee's writes would land in it and be lost.
The indices of the place are evaluated once so that `bump(mut values[next()])` reads and writes one element, however often the body names it.

## CHK-259

A `require` is permission, and what an entry point needs is judged from its use (CHK-263).
So a file-level `require` costs nothing: a vertex stage in a ray-tracing file still runs on a device that cannot trace.
The alternative, where the file's `require` is every entry point's floor, would make the cheapest place to write it the most expensive one to have written.

## CHK-261

A binding is a layout the host binds whole, so what one of its members needs is needed wherever the binding is listed, read or not.
Its own `require` is therefore a requirement of the binding and not only a grant to its members: a library that ships a binding says, in the binding, what a device must have to take it.

## CHK-262

A file's `require` grants everything in its file, and declares only for that file's entry points.
A library whose file requires a feature says the file may use it, not that every shader listing one of its bindings must accept it.
The binding's own `require` is how a library says that (CHK-261), so a user's entry point is never made non-portable by a line in a file it does not own.
Letting a listed binding carry its needs to the entry point on its own would erase that difference, and a file-wide permission would silently become every user's requirement.

## CHK-263

The floor is defined by what the language counts, never by what an optimizer happens to remove.
A floor that followed dead-code elimination would change with a compiler version or an unrelated refactor, and the host would find out on a device that lacks the feature.
So every use the entry point reaches counts, including one behind a condition that is false at run time.
A branch on a constant is the one exception, and it keeps the floor the language's: CHK-356 removes it on every compiler alike, so the floor cannot move with an optimizer.
It is what lets an option turn a 16-bit path off without asking the device for the 16-bit feature.
A compile-time branch on a feature, `if feature ray_query:`, is the form that would leave a use out on purpose, and it is not built.

## CHK-265

A binding's `require` is how a library says what a device must have to take the binding, and a member need not be what uses it.
A binding that carries an acceleration structure later, or that a caller's shader reads through a feature, states the need before anything in SGL can show it.
So only a body's `require` can be unused: it says nothing about any binding, and it is the one place an unneeded line is certainly a mistake.

## CHK-271

An entry point's signature is its whole interface: what the GPU hands it in `()`, what it binds in `{}`.
That is what `sgl describe` and the pipeline check read, and what a reader looks at first.
A stage input as a field of the stage struct was the alternative, and it would have put a member no vertex buffer feeds into the struct the host mirrors as its vertex layout.
A builtin function such as `vertex_index()` is the other alternative, which a helper could call without being handed the id.
It may come later as sugar over these parameters, and the [stage-interfaces](../../incubator/stage-interfaces.md) incubator holds it.

## CHK-273

The two axes and their names are WGSL's, which are exactly what every target has: HLSL's qualifiers and MSL's attributes spell the same combinations.
An integer member must say `.flat` rather than being flat by default, because which vertex's value wins is part of what it means: a primitive id is right only because the first vertex's is taken.

## CHK-393

Every stage input is non-uniform by CHK-283, which is right for what varies per pixel and wrong for a value one draw hands every pixel.
A renderer that pulls its instance through a flat varying then marks every bindless index `nonuniform`, and some hardware pays a loop per marked access.
The mark is an explicit claim that the vertex stage proves, rather than an inference across the stages of a pipeline, so the source says why an index is unmarked.
Uniform across a draw is enough: Vulkan defines dynamic uniformity over the invocations of one draw command, a quad never spans two primitives, and so never two draws.
The rule is strict and relaxable: inferring the claim from what a vertex stage writes would accept every program it accepts now.

## CHK-275

A format is not a type, which the vector-and-format incubator settled for render targets: a member has the type the shader computes with, and the format is an attribute.
A vertex member follows the same rule, so one word, `@format`, says "these bytes, read as this type" on either edge of a pipeline.
On a `@pixel struct` member it is that target's setting, and on a `@vertex struct` member it is the member's own, which is why it is never read as a setting there.

## CHK-276

A pixel stage's output is its return value, all of it, which is SGL's model for every stage; a depth written through a builtin call would be an output the signature hides.
`@position` is the precedent: a marked member of a stage's struct that the stage link treats specially.
A struct holding only `@depth` is how a depth-only pixel stage is written, which is what a shadow pass with a cut-out needs.

## CHK-571

An array is what SPIR-V's `ClipDistance`, Metal's `[[clip_distance]]` and WGSL's `clip_distances` built-in are, so the field is written as it is on three targets.
A shader fills it in a loop over its planes.
HLSL's semantics are a spelling the writer makes of it (EMIT-290).
8 is what every target allows: D3D's eight clip and cull distances together, Vulkan's `maxClipDistances` of at least 8 with the feature, Metal's 8 and WebGPU's 8.
A plane that is off writes a distance of 0 or more, so one shader serves a frame with three planes and one with none, at the cost of the dot products.
Every target clips by what the last stage before its rasterizer writes, whichever stage that is, so each of them may write the field, and the stages before it may not.
The polyfills, which would carry the field in their words and write it from their vertex half, wait for a shader that needs them.

## CHK-573

An entry point is compiled alone, so what a vertex stage writes cannot depend on whether a geometry stage follows it in some pipeline.
Passing the field on as an ordinary member would make one struct mean two things, clip distances in one pipeline and plain values in another.
And the rasterizer would never see the earlier stage's planes anyway.
So the stage that clips writes its own, which it computes from what it takes, and a stage before it writes none.

## CHK-574

D3D, Vulkan and Metal let a pixel stage read the interpolated distances, which no shader asks for yet, and WebGPU does not.
So the pixel stage's link leaves the field out, which keeps WGSL's fragment input valid and asks the device nothing for the pixel stage.
On dx12 a link member after the clip distances would then sit on another register in each stage, so there the pixel stage keeps them.

## CHK-575

A feature because core WebGPU lacks it, not because a desktop device does: D3D12 has it at every feature level, and desktop Vulkan devices report `shaderClipDistance`.

## CHK-564

Its use is a stage that writes memory, as an order-independent or a visibility pass does.
Without it such a stage runs for every rasterized pixel, hidden ones included, since every target runs a stage that writes memory late unless told otherwise.
An attribute of the entry point is HLSL's, MSL's and SPIR-V's own shape, a property of the function and not of a statement.
D3D, Vulkan and Metal each make a depth output under forced early tests meaningless or an error, so the one rule is to refuse it (CHK-565).
Metal makes `[[early_fragment_tests]]` an error beside a `[[depth]]` or a `[[stencil]]` output, and has been seen to ignore a sample mask under it.
So a sample mask is refused as well, rather than meaning one thing on three targets and another on Metal.
A forced early test writes depth before the stage runs, so a cutout that discards leaves a hole in color and none in depth (CHK-566).
That is every target's behavior, and rarely what a port meant, so it warns rather than refuses.
WGSL has no such attribute (CHK-567).
Refusing it outright would refuse the common case, a shading pass at EQUAL depth with no memory write, where the attribute is a hint every driver follows anyway.
So the feature is asked only where the order is observable.

## CHK-277

A `discard` is a jump rather than a builtin call, since control flow reads as control flow: `if … => discard` ends that path the way `if … => return x` does.
A call is no jump, so a path that discarded would still have had to produce a value.
The portable meaning is that the pixel has no effect after it — no target, no depth, no stencil, no store — which every target keeps.
Whether the pixel keeps running as a helper for its quad's derivatives is where the targets differ, and the writers demote wherever a target offers the choice.

## CHK-284

WGSL holds a divergent `break` against everything after its loop.
That refuses a pixel stage that traces a shadow ray and then samples, since the trace is a loop each pixel leaves when its own ray is done.
Every invocation that enters a loop with no `return` in it reaches the statement after it, and every target's structured control flow reconverges there.
SPIR-V states it for the core: control flow uniform on entry to a structured loop, which every invocation leaves through its merge block, is uniform again after that block.
That needs no `SubgroupUniformControlFlowKHR`, which only extends the same promise to flow uniform within a subgroup and not the whole workgroup, and SGL never counts that as uniform (CHK-377).
DXC emits neither that mode nor maximal reconvergence for vulkan, and nothing here needs it to.
A `return` is the exit that does not come back, so a loop some invocations leave by one keeps WGSL's rule.
SGL runs its own analysis, so inheriting Tint's pessimism would buy nothing but refusals, and the WGSL text switches Tint's verdict off (EMIT-103).
A barrier is where that switch does not exist: WGSL refuses one in what Tint judges non-uniform, whatever the directive.
So a barrier keeps WGSL's rule on every target, and one shader means the same on all of them.

A trace's decision is the body of the candidate loop the trace stands for (CHK-560), and the driver presents each invocation its own candidates, however alike their rays.
So a barrier, an implicit derivative or a subgroup operation there meets the group in an order and a number no program decides, as in the loop's body.
Judging a decision by its ray let a constant ray take a barrier the equivalent loop refuses, which broke CHK-560's promise that the two agree.
The decision's result is still judged as a value, so a trace with a constant ray and a decision of constants hands every invocation the same hit, and code after it keeps its barriers.

## CHK-285

`T[N]` reads the way a C, HLSL or GLSL reader writes an array, and `texture_2d[float4][64]` is a binding array by the same rule, with no second spelling.
Composed literally, `float[3][5]` would be five arrays of three, the reverse of what the same text means to those readers.
Making it mean the C order instead would break aliasing: with `type row = float[5]`, `row[3]` has to be three rows.
So several dimensions are one group, outermost first, and two groups in a row are refused rather than read one way or the other.
`length` names the count, since the texture methods already use `size` for texels and `count` would read as a binding's descriptor count.

## CHK-300

The uniformity pass already knows which index is non-uniform, so the compiler could insert the mark itself.
The author writes it instead, because it keeps the cost visible in the source.
On hardware that needs the mark, a marked access becomes a loop over the distinct indices in the wave.
A refactor that makes an index non-uniform then fails loudly, where an inserted mark would slow it silently.
The strict rule is also additively relaxable: making the mark optional later breaks no program, while hiding the cost now and asking for it back later would.

What the pass proves uniform needs no word, since the plain index is what every target writes for it anyway.
Not everything uniform is provable: a count one thread wrote to a buffer, or a value a subgroup broadcast, may be the same in every invocation by the author's design.
For those the author says which it is, and `uniform i` is the word that asserts it.
It is checked against what the pass does prove, so it can never contradict a proven difference, and it costs nothing where it is right.
`uniform` and `nonuniform` are functions of the prelude rather than keywords, so they are spelled and placed alike, and no program loses the name.

## CHK-401

A helper is inlined once per call, so its index has as many values as it has calls.
Judging the access once, by the first copy the pass met, made a helper called with a uniform index and a varying one impossible to write.
Unmarked, the varying call was refused; marked, the uniform call called the mark needless, and nothing satisfied both.
Judging each copy by its own call lets the helper stay unmarked wherever every call proves its index uniform, which is the common case.
Where calls disagree, the compiler cannot pick for the author: writing the mark pays on every call, and leaving it out is wrong on some.
So it names both calls and asks, and the explicit `nonuniform` is an answer, not a mistake to warn about.
A `nonuniform` that wraps only the copies the pass cannot prove uniform would let one helper serve both calls with no split.
It is not taken while the pass has known holes (the checking file's "Open"): the author's explicit mark would then be overridden by a proof that can be wrong.
Once those close, it is the natural relaxation, and breaks no program.
A needless mark is judged over every entry point of the program, since one shared helper must not warn in the compile of a shader whose sibling needs the mark.

## CHK-402

Each entry point is a separate shader, compiled on its own by a host that may never build its siblings.
A diagnostic judged of one entry point's inlined body, whichever pass judged it, says nothing of another's, so failing the other's compile for it would refuse a correct shader.
A whole-file check still shows every one, since an editor and a test run speak for the file.
A function no entry point reaches is left alone, though a check could judge it with its parameters unproven.
That would demand a mark on every library helper that derives an index from a parameter, which is exactly the index CHK-401 lets the callers prove.
A module's function is judged where it is used, in the program whose entry points inline it.

## CHK-576

A warning says that code is legal and likely not what was meant, and some code means it: a cutout under forced early depth keeps its depth on purpose.
Before `@allow`, the only way to say so was `@expect`, which makes an entry point a test of its diagnostics and never builds it (CHK-403).
Following the warning's own advice then removed the shader, and a host asking for it was told the file held no such entry point.
So intending a warning and testing for one are two attributes: `@expect` keeps its meaning, and `@allow` changes nothing of what is built.
It stands on the entry point because a warning judged of an inlined body belongs to the entry points it was judged of (CHK-402).
A helper shared by two stages may warn rightly in one and by design in the other.
It names one exact warning kind: an error is no intent, and a pattern such as `*` would keep silencing warnings added later that nobody read.
A warning of the whole file, such as `no-effect` or `unused-require`, is refused where the allowance is written rather than left unmet (CHK-577).
No edit of the entry point's body could meet it, so an unmet allowance would send the author looking in the wrong place; the refusal says at once that the warning belongs to no entry point.

## CHK-577

An allowance is a claim about the body, and a claim nothing backs any longer is worth saying, as an unmet expectation is.
Otherwise an `@allow` outlives the `discard` it was written for, and silences the next one, written where it was not meant.
It is the entry point's own, so it fails that entry point's compile alone, as the warning it allows would have been reported there alone.
The claim is about the source, not about one compile of it: a cutout written for HLSL alone is meant on every target.
A compile for SPIR-V that leaves the branch out does not make it untrue.
Judged per compile, it would fail every compile but the one with the warning, and `describe`, which checks for no target, would fail with it.
So it is judged across the compiles the file can have, and is unmet only where none raises its warning.
Those are few for the target, and for an option's `bool` or enum.
A number has more values than any check could try, so it is judged at the value compiled and at its default, the value its author wrote it for.
Checking again costs a check of the file per compile tried, so it is paid only by an allowance the compile at hand does not meet, and stops at the first compile that meets them all.

## CHK-320

The geometry is part of the type because it decides what a trace against the structure is written as and what it gives back.
A triangle trace hands back barycentrics, a procedural one the attributes its intersection reported, and a mixed one either.
Leaving it to the host would make the shader's result type depend on what was bound, which no target can compile.
It is required rather than defaulted to `.triangles`, since a default would silently skip every box of a structure that holds some.

## CHK-322

A builtin that needs a feature is reached through the prelude's functions, never named by the program: a trace is dozens of steps of the target's query.
So the use is counted where the entry point reaches the call, after inlining, which is the only place the chain from the entry point to the step is known.
The diagnostic names that call, so an author who wrote `world.trace(r)` learns which line needs `require ray_query`.

## CHK-331

A pipeline states what it names and derives what it could state wrongly.
The payload size, the attribute size and the depth are each a fact of the shaders, and DXR fails at run time, or silently, when a declared one is too small.
`max_recursion_depth` is the exception, and only beside `.host`: the host's shaders are compiled apart, so nothing here sees what they trace.

## CHK-332

The depth a pipeline needs is the longest chain of traces, which only a graph over ray types can bound.
A graph over shaders would be finer, and would need the table's indices at check time, which the host's rows make unknowable.
Over ray types, a cycle is a trace that can nest without end, which DXR allows up to a declared bound and SGL refuses.
True recursion is the [incubator's](../../incubator/raytracing-futures.md).

## CHK-338

Every call inlines, so an instance costs a check and nothing at run time, and a shader holds no data structure complex enough to repay type classes or bounds.
So a generic body is checked per instance, and may do with a value of `A` whatever the arguments allow.
What C++ templates get wrong with that is kept out by two rules.
A name resolves where the body is written, so what is visible at a call never changes what the body means.
An error is reported at its line in the body, under the instantiations that reached it, and once however many instances repeat it.
A generic that nothing instantiates would otherwise go unchecked, which the warning says; a `test` that calls it is how its author checks it with chosen arguments.
The checked once, opaque rule this replaces let a body only hand a value of `A` on, which was enough for the prelude's traces and for nothing a program would write.

## CHK-530

The host names an instance of a generic struct by an identifier, `pair_float` for `pair[float]`, since a C++ struct cannot be named `pair[float]` (EMIT-179).
A struct the program names `pair_float` beside it would be named alike in the description, and a host generating a type of each name would declare one twice or take one for the other.
The target text mints its own names and never meets the clash, so the refusal is for the host alone; renaming the struct is the program's to do, and SGL picks no other name for either.
Another module's struct is named `m.pair_float` there, so only one module's own names can clash.
Only an instance the host sees is counted, since one it never sees takes no name in the description.
So a struct named `exchange_result_int` clashes with nothing merely because the prelude's atomics return `exchange_result[int]`.
The prelude's own structs, `walk_space` among them, stand in a description only where a root of the program reaches one, so they clash only there.
A report stands where the program can act on it, since a span inside the prelude names a line the author cannot change.

## CHK-339

A generic struct takes the parameters a function does, so one rule says what a type parameter and a value parameter are.
Its constructor mirrors its parameters rather than taking them, since its fields say them: an array field's length is how a value parameter is deduced.
An instance is a struct of its own after flattening, so nothing about it reaches a target that a plain struct does not.
What a host sees of an instance in GPU memory is still open, in the [incubator](../../incubator/generics.md).

## CHK-341

`report.none()` must build a report without attributes, and SGL has no optional type and no default value of an arbitrary type.
`undefined()` is that missing value, made safe by being the prelude's alone: the prelude never reads what it holds.
The interpreter reads it as zeroes so that a miss, which copies undefined attributes into its result, still runs in a test.
A `let mut` of it is the emulated trace's stack: the walk writes an entry before it reads it, and a fill would be 128 stores on every trace.

## CHK-342

DXR hands an intersection no payload, so SGL does not either, and an intersection's only output is its report.
The attributes are a struct of the program because every target passes them as a struct: HLSL's attributes parameter, and metal's words.

## CHK-343

A table belongs to the program's callable section rather than to a pipeline so that its place there is a constant of the program (CHK-562).
Were a table the pipeline's, a stage calling it would compile once per pipeline, with another offset each time, and a stage shared by two pipelines would be two shaders.
The cost is that every pipeline of the program holds every callable of the section, which costs table space and nothing else.

## CHK-562

A table's place is compiled into every call of it, and the host builds its shader table to the same places, so a place depends on what the program reaches and on nothing else.
Counting the tables of every module of the library would move a pipeline's indices whenever a module nothing of the pipeline uses gains a table, or a file joins the library.
The order is one the host can state from the program's `use` lines and the modules' names, and `describe` lists each table with its place, so generated host code computes none.
Names decide between modules that may come in either order, rather than the order of `use` lines or the order a check placed the modules in.
That order differs between the whole library's chain, a chain re-made for a module's option and the reached modules alone.
A used module comes before its user so that a library's shared modules keep their tables at the front.

## CHK-381

AMD's fast FSR build is its 16-bit path, and a port without 16-bit types runs everything in fp32, losing the packed-math rate and doubling workgroup memory and registers.
`half3` sits beside `float3` and `int3` as one family, which `f16x3` or `float16x3` would not; `half` is every shading language's word and MSL's spelling.
`short` says nothing of its width, and the 64-bit types follow the same pattern as `long`, `ulong` and `double` when they come.
One feature for 16-bit floats, storage and arithmetic together, is the shape WebGPU's `shader-f16` has.
16-bit ints are a second feature because WGSL has none, and one feature for both would cost WebGPU its 16-bit floats.
A device with 16-bit storage and no 16-bit arithmetic grants neither, which sg's coarse features accept for a difference of degree on old hardware.
A buffer of lone halves would stride by 2 bytes, which sg refuses for every element type: a GPU loads a buffer in whole words.
Padding each half to 4 bytes would make `buffer[half]` a buffer the host cannot fill with a plain array of `tg::f16`, which is the one thing it would be for.
So the element is `half2`, or a struct that fills its words, until a packed buffer of halves is asked for.

## CHK-384

The rule is the same for any struct, since SGL's vectors are prelude structs of one-character fields and not a type the checker knows apart.
The annotation keeps it opt-in: a struct of `a` and `b` fields does not grow `e.ba` and `e.aa` by accident.
Adding swizzles to such a struct later breaks nothing, where removing them would.
A second alphabet is the struct's own to name (CHK-409), so the rule here stays one about fields.

## CHK-409

Color code reads as color: `albedo.rgb * light.a` says what it means, and ports from every shading language write it so.
One spelling per read was the earlier rule, and the corpus showed what it cost: every color swizzle rewritten to `xyzw`, and reviewed in that form.
The alphabet is the struct's to name rather than a list the language knows, so a program's own struct may take `st` or `uv`.
It stays off the types that are no plain numbers: a `pos3` is a position and a `vec3` a direction, and neither has a red.
Mixing alphabets in one swizzle is refused, as GLSL refuses it, since `c.xg` reads as two things at once.

## CHK-385

A permuted position is no position, and a swizzle is the everyday way out of the strong types into plain numbers, `clip.xyz`.
So the result is the plain vector whatever the source, and `bool` vectors have swizzles too, since nothing in the rule is numeric.

## CHK-386

A swizzle found only after a failed lookup would mean whatever else is in scope, and in SGL that is not hypothetical: a dot call has the free function's candidates (CHK-247).
A module that declared `fun xy(a: float4)` would then silently retarget every `v.xy` in every file that sees it.
Found where a field is found, `v.xy` depends on the type of `v` alone.
The price is that a prelude vector cannot later grow a method named like a swizzle.

## CHK-387

An `@inline` binding is a push constant on vulkan, and a 16-bit member of one needs `storagePushConstant16`, a device bit of its own.
Folding that bit into `shader_f16` and `shader_int16` would cost 16-bit types to the mobile drivers that lack only it.
So the member is refused instead, and a 16-bit constant travels as a 32-bit one converted in the shader, or in a group's constant block.

## CHK-353

FSR's permutations are read deep in shared helpers, and an option is the one shape where a helper reads one without every caller learning of it.
A compile per set of values is what dx12 pays under any mechanism, since it has no specialization constants.
slib's content-keyed cache makes the second acquire of a set free.
The targets' own specialization constants were the alternative, and they keep both sides of every branch in the text.
The footprint and the bound resources would then be the union of every variant, which is exactly what FSR's binding swap exists to avoid.
A switch that changes an image's format specializes on no target at all.
A preprocessor would break what the syntax is built on: local errors, lossless parsing, and one tree for the language server.

A float option is a compile per value like any other, and whether a host can afford that is the host's to judge, not the language's.

## CHK-354

A shared helper is where a permutation flag naturally lives, so a module's option has to be settable or the helper cannot have one.
Its qualified name is the one the program already names the module's declarations by, so nothing new is learned to spell it.
A bare name would make a program's own option and a module's collide, and adding an option to a module would then change what an existing value sets.
A name given twice is a mistake whichever value was meant, and taking either one silently would hide it.

## CHK-355

The host is generated from the options an entry point reaches, before any value is chosen, so the set must be one for every value.
A set read off the flat tree would lose an option named only inside a branch another option removes, and the host could then never set it.
Counting what the declarations name is a little wider than what one compile reads, and an option too many costs only a key.
A struct is emitted with the arrays its fields size, so an option its field names shapes the text of every entry point that names the struct.
An option the text follows and the set lacks is one the host sets to no effect, which is the failure the set exists to prevent.

## CHK-356

An option is only worth having if what it turns off is gone.
It leaves the text, so the target compiler never sees it, and the footprint, so a binding the branch alone used is bound by nobody.
Leaving it to the target compiler would strip the code and still leave the footprint covering it, which is the cost FSR's permutations exist to avoid.
The guarantee holds for any constant, so a helper called with a literal flag sheds its other side too.

## CHK-519

A default computed from another option is how a derived permutation is written once, where it is defined, rather than at every host that sets the first.
Following is what makes that worth having: a host that sets the first and not the second sees the second change with it.
A value given for the second still stands, so a host that needs another value says so, and nothing it set is overridden.
The options struct holds the second unset, since a field at its default would send that default and keep it from following.
## CHK-357

`1u` and `0.5f` port as written, and the width defaults to 32 because that is what every target's own short suffix means.
A suffix fixes the type outright, since saying the type is the only reason to write one where CHK-253 would have converted the literal anyway.

## CHK-358

The prelude's own comment calls the plain vectors plain numbers, all of whose arithmetic is componentwise, and this is that sentence taken literally.
Every target mixes a vector with its scalar under every operator, so `uv + 0.5` and `id.xy % 2` are what ported code writes.
`vec3`, `pos3` and `hpos4` are left out because their arithmetic is the point of having them.

## CHK-362

`==` is what a `case` matches with, so it means "equal" on every type, a vector included, and gives one `bool`.
An ordering has no whole-value meaning, so componentwise is its only reading, and it is the comparison ported code writes most.
The cost falls on one spelling: a port's `all(a == b)` is `a == b`, and its `select(a == b, …)` is `select(equal(a, b), …)`.

## CHK-365

HLSL's `?:` hides two different things: control flow, where only the chosen arm runs, and data selection, where both values exist and each component picks.
`select` is the second, and the only consumer a `bool` vector has; the `if` of CHK-375 is the first.
Having both makes a port say which one it meant.

## CHK-366

Every call is inlined, so a resource parameter is substitution, exactly as a parameter of function type is (CHK-318), and no local ever holds a resource.
That is why the footprint follows the member through the call as it follows it through a builtin.

## CHK-367

A subscript is the spelling every port writes for a texel, and the one an `@atomic` image needs for its texel to have methods (CHK-373).
It is sugar over `load` and `store`, so a texel can never mean anything those calls do not.

## CHK-390

One source that writes whatever format its host picks needs to name the value it stores, and that value's width follows the format.
A type named after the format says so where the code reads it, and an option makes it one type per compile as it makes the format one.

## CHK-391

Every target already stores a four-wide value into a narrower format by dropping the channels it lacks: HLSL through a typed view, WGSL's `textureStore`, MSL's `write`.
Letting a store do that silently would take away the one check a strictly typed image gives, that what is stored is what the format holds.
A store that names nothing, a `store4`, would keep the check but hide the narrowing inside a method name.
A conversion keeps the check and states the narrowing at the value, in the spelling SGL already gives every explicit conversion.
(0, 0, 0, 1) is the fill a sampled texture's load uses for a missing channel, so widening and loading agree.

The checker recognizes the conversion by its spelling, an `as` whose type is written `texel[...]` (`is_texel_type_expr` in `check_expr.cc`), and not by the type it resolves to.
Once type aliases land, `type t = texel[F]` followed by `v as t` loses the width conversion and is checked as a plain `as`.
And a user generic named `texel` is shadowed there: `v as texel[X]` takes the texel conversion whatever `texel` names in scope.
Resolving the type first and asking whether it came from the builtin is the fix either case wants.

## CHK-368

`globallycoherent` is the attribute every port of a cross-workgroup handoff already has, one to one, and a per-member fact sg can carry.
Device-scope acquire and release on atomics would be the precise tool, and HLSL has no orderings on `Interlocked*`.
So dx12 would write `globallycoherent` and fences anyway, and the memory model they need is the hardest text a language spec holds.
WGSL has neither coherence nor ordering across workgroups, so a WebGPU build of such a pass is two dispatches whatever SGL offers.

## CHK-369

A host that stages a whole C struct, as AMD's FSR host code does, needs the layout promised rather than generated.
The natural rule is the fast one (EMIT-110), so packing is the exception a shader asks for, never the default.
It costs a memory form on WGSL and MSL wherever a vector lands off its alignment, and the wide loads that alignment buys.
The attribute names where padding goes rather than a rule's name, so the matrix and array cases it will grow are spelled alike.

## CHK-421

HLSL and GLSL convert a constructor's scalars implicitly, so `float3(a * 4u + b, c, 1.0)` is what every port writes, and SGL made it `float3(uint3(…))`.
A plain vector is a layout of scalars, so converting into one is what it is for; the strong vectors keep their meaning and convert nothing.
The rule runs only after an exact match fails, so no call that resolved before changes, and a literal keeps CHK-253's own conversions.

## CHK-371

RDNA runs a compute shader in subgroups of 32 or 64, and AMD tunes some of FSR's passes for 64, which are correct at either size.
A preference is exactly what that annotation means, and it keeps a portable shader portable: no feature, and no device refuses it.
A shader that is correct at one size alone needs a requirement, a later and separate spelling, since turning a preference into one would refuse shaders that work today.
The name is not `@subgroup_size`, which is the stage input that reads the size the shader got.

## CHK-372

A buffer's atomic is a property of the place, not of the call, so a plain access can never race an update; an atomic image keeps that by type.
Methods on any 32-bit integer image were the alternative, and they allow a plain `store` to race an atomic update of the same texel.
An image used atomically in one pass and plainly in another is two members, or two bindings of one view.

## CHK-374

CHK-283 makes every read of workgroup memory non-uniform, since a thread may store between a barrier and the read.
So a branch on a flag one thread published cannot hold a barrier.
Proving the read uniform in the pass would be an analysis of memory, which crosses every inlined call and loop, and WGSL's own analysis would still refuse the text.
A trusted annotation would be a hang where it is wrong.
WGSL's `workgroupUniformLoad` is sound by construction, and HLSL and MSL need nothing but a barrier before the load.

## CHK-375

An `if` with an `else` is a `case` over a `bool` in all but its spelling, and it is lazy.
An arm with an effect, or one that must not be computed, runs only where it is taken.
That is the control-flow half of HLSL's `?:`; `select` is the other half (CHK-365).

## CHK-568

A feature of its own would make portable code ask a second question that only Vulkan can answer differently, and on Metal it would refuse code whose stages are compute there.
Vulkan reports subgroup stages per stage because it covers more hardware; D3D12 grants wave operations in every DXR stage with `WaveOps`, so a desktop device with ray tracing has them.
The cost is a Vulkan device with ray-tracing pipelines whose `supportedStages` lacks one of the four bits: it loses `subgroups` whole.
Of the reports on vulkan.gpuinfo.org with ray-tracing bits (2026-11-24), 4 of about 3,980 lack the callable bit, and 53 lack the any-hit bit, which these stages do not need.
The any-hit and intersection stages run as often and in such groups as the traversal decides (CHK-404's reasoning), so a subgroup there is no group a program can reason about.

## CHK-569

DXR and Vulkan let the device regroup a ray-tracing stage's invocations wherever it calls another shader, which is how a hit's invocations come from rays of other launch positions.
SER's reorder does it on purpose.
A reduction and an elect taken between two such calls are exact over the invocations that ran them together, which is all a count of a stage's invocations needs.
Checking that no lane-naming value crosses a regroup would be a data-flow analysis of its own, so the rule states the meaning and leaves the check for later.

## CHK-376

The whole family is designed at once so that it has one naming pass, one feature and one uniformity rule; the quad swaps a single-pass mip reduction needs are three of them.
`subgroup_` is WGSL's and Vulkan's word, and no one vendor's, where `Wave` is HLSL's and `simd` MSL's.
One feature is the shape WebGPU's own has, and splitting quad operations out would buy only devices that report a partial set.

## CHK-377

Every target defines a subgroup operation over the invocations active at the call, and they disagree on what is active after a divergent branch.
Requiring uniform control flow is sound on every target with no new analysis, and it relaxes additively, where a permissive rule could not be taken back.
A result is non-uniform for SGL's pass because uniform across a subgroup is not uniform across a workgroup.

## CHK-380

HLSL forms a compute stage's quads from its threads' ids, as it forms the quads a derivative compares: four consecutive ones of a workgroup that is one row, and 2x2 squares of one that is not.
DXC writes them for vulkan in the same derivative groups, which is why sg's vulkan grants `subgroups` only with linear compute derivatives.
WGSL and MSL form quads of four consecutive invocations of a subgroup, which agree with the row and with no square.
One row whose length is a multiple of 4 is the one shape every target forms alike, and it is the shape a single-pass reduction already takes.

## CHK-389

A loop worth unrolling is one whose index picks an element of a local array, a channel, or a branch, and what pays is the index becoming a constant.
An array indexed by a constant stays in registers, where one indexed at run time is memory on every GPU.
The target's own hints cannot promise that the same way everywhere.
HLSL's `[unroll]` is the one a compiler must obey, MSL has only clang's `#pragma unroll`, which is advisory, and WGSL has none at all.
So the compiler writes the copies itself, and every target compiles the same straight-line text.
A hint over the loop would leave WebGPU the slow path on the very shaders that asked.
Copying is also where the index can be a constant to SGL's own rules, which folds a branch on it as CHK-356 folds any other.
The limit of 256 copies bounds the text a mistyped bound can write, and nesting is where one multiplies, so a nest's copies count together.
A loop that long wants a loop, and it means what it meant without the attribute, so it compiles as one and the warning tells its author the copies were not written.
Unrolling every small constant-range loop without the attribute was not chosen: register pressure and text size would change behind the author's back, with no way to keep a loop a loop.

## CHK-578

A loop whose bound is known only at run time cannot be written out, and a target hint is how other languages ask for it in part: DXIL's `llvm.loop.unroll.count`, SPIR-V's `PartialCount`.
Each driver honours such a hint its own way, and some not at all, so one shader would get a different loop on every backend.
The front end writing the copies itself gives every backend the same code, as CHK-389's copies do for a constant range.
It was measured on a depth-of-field dilate pass, a pixel shader whose loop runs about 83 by 83 times over bounds known at run time, on an RTX 5080.
NVIDIA's driver unrolls a loop that tests at its head about 7 times, and a loop that tests at its end not at all, which was 38% slower; a 4x unroll by the front end recovers the time.
A main loop and a remainder's loop are the shape a compiler's own partial unroll gives: each value runs in its order, once, so nothing of the loop's meaning changes.
The trips are counted in `uint` from the difference of the bounds, never forming the number of values, since the whole `int` range holds 2^32 of them and no 32-bit integer does.
Each bound is converted to `uint` before the subtraction, since the `int` difference of two far bounds overflows.
A copy's value is formed in `uint` and converted with its bits kept wherever an `int` sum could pass the range.
The last trip steps past the last value, which no `int` holds past the largest one, so the step is a `uint` too.
So the lowering relies on no signed overflow, and means the same where a signed overflow has no value.
With `@max_iterations(m)` the loops are `for` loops over constant bounds that leave once their trips are run, as EVAL-147 writes a bounded loop.
Without it they are `while` loops counting in `uint`, which reverse mode does not follow (DIFF-21).
The loop without the attribute is a bounded loop reverse mode follows, so a `while` would refuse a derivative the loop has.
The attribute changes only the shape a target sees, never which programs compile.
The second loop runs `min(count, m) % n` values, so `n - 1` slots at most, and no more than m.
A copy of a trip runs for many values, so its variable is no constant, unlike CHK-389's, and the loop is judged as it is without the attribute.
A range of constants no longer than n has nothing to repeat, so it is CHK-389's copies; a trip loop around them would never run twice.
The body is written n + 1 times, n in a trip and one in the remainder's loop, and that is what the limit counts.

## CHK-397

A rotation or a normal matrix is a `mat3`, and building one from three columns is the common case in a body.
Its layout in GPU memory is a decision of its own: a constant block starts each column on a row of 16 bytes, a buffer's element may pack it into 36, and each target's memory form differs.
The natural rule took it (EMIT-110): a `mat3` is three `float3` columns, each at 16, so it takes 48 bytes wherever it stands, and `@padding(.none)` packs it into 36.
Ray data is a layout of its own, which no target agrees on yet, so it still refuses one at its line, the way an array is refused (CHK-291).
A vertex input and a stage link take one as its columns (CHK-422), and a pixel output never does.
A `mat2` waits for a shader that needs one in memory: HLSL starts each of its two columns on a row, which no other target does.

## CHK-422

A normal matrix or a tangent frame handed from the vertex to the pixel stage is common, and so is a small array of weights.
No target carries either across a link the same way: WGSL takes neither, HLSL takes a matrix but spends a location per row, and MSL a column.
A location per column or element is what each one can say, and it is what a hand-written port does with the members it splits.
A vertex input is the same split on the host's side: the generated struct keeps the member whole, a `tg::mat3f` or a `cc::fixed_array`, and its layout names an attribute per piece.
A matrix in a vertex buffer is the usual instanced transform, and four `float4` members are how a shader without one spells it.
A pixel output is a render target per location, which an array would silently spread across.
Nesting is refused because the text would need a name per path, and no shader in the corpus wants one yet.

## CHK-408

An affine map is named by what it is rather than by its shape, as `pos3` and `vec3` are.
A generic `mat3x4` would carry the shape's two names along, since GLSL calls the same matrix `mat4x3`, and the corpus already shows bgfx mixing them up.
The type decides the `w` instead: a position is translated and a direction is not, so no caller writes the `1.0` or the `0.0`.
Three rows of four is how DXR, Vulkan and Metal hand a hit's transform over, so a hit's placement needs no conversion to become one.

## CHK-518

Three rows of 16 bytes is the layout D3D12's and Vulkan's instance descriptions already give a transform, so a scene's instances and a shader's buffer can share one.
WGSL's `mat3x4f` and MSL's `float3x4` place their three columns of four exactly so, which makes the rows their columns at no cost.
HLSL's `float3x4` is three rows, which only `row_major` keeps in that order, and DXC honours the qualifier on a field but not in a buffer's template (EMIT-259).

## CHK-404

An atomic counts the invocations that reach it, so it means something only where the program can say how many there are.
Workgroup memory is a buffer the group's other invocations see, so a store to it from a decision has the buffer's problem, and the decision's own locals and the enclosing body's stay writable.
A raygen runs once per launch index, a miss once per ray that leaves the scene, a closest hit once per trace that hit, and a callable once per call.
An any hit runs for each candidate the traversal asks about, including candidates a nearer hit later replaces, in an order the device picks.
DXR and Vulkan may run it more than once for one candidate, unless the geometry sets `NO_DUPLICATE_ANYHIT_INVOCATION`, and Metal has no such flag.
An intersection runs as often as the traversal reaches its box, which the acceleration structure's build decides.
So a counter in either holds a number no spec defines, and one that differs between devices and between builds of one structure.
A plain store is worse: the same undefined count, and a read-modify-write that races with itself besides, so the rule is one for every write through a binding rather than one for atomics.
Every target compiles the atomic itself in all six stages, so the refusal is SGL's, and its detail says why rather than only that the stage is left out.
An inline trace runs the same two decisions inside a loop of its own stage, as often as the same traversal asks, so the rule follows the decision rather than the entry point.
What it gives up is every write whose count the program tolerates: a traversal-cost heat map, and multi-hit collection appending each candidate through an atomic counter.
Both would come back as a relaxation that breaks no program, the second better served by a decision that answers through its payload.

## CHK-563

CHK-312 exists for WGSL, which refuses a non-finite const-expression.
Writing the named constants through their bits (EMIT-287) keeps EMIT-13's promise on every target, so the names can be constants.
A non-finite value that arithmetic makes from finite constants is still refused, since such a result is almost always a bug; naming it says it is meant.
There is no "quiet": GPUs raise no floating-point exceptions, so a signalling NaN behaves as any other, and the word would promise a distinction no target keeps.
Its use is a value written to memory for hardware to read, such as a vertex position that disables a triangle: a copy and a store, never arithmetic.
At `.fast` a target may assume no NaN or infinity arises: DXC's fast math, Vulkan without `SignedZeroInfNanPreserve` and WGSL may each fold or rewrite one.
So SGL cannot promise them there, and refuses them instead.
`.fast` is the common default, so the fix is local: the function that means a NaN states `.specials`, and the guarantee is that scope's.
A target that can only keep it for the whole entry point, as DXC's `-Gis` does, raises the entry point, which costs speed, not meaning.
The check judges the source, which knows no floor, as CHK-436 does; a floor only ever raises the level, so what passes stays sound.
A check that no run-time NaN or infinity reaches `.fast` code, such as a `from_bits` of a run-time word, is left for later.

## CHK-405

`log10` is the product DXC compiles HLSL's `log10` to, `log2(x)` times 0x3E9A209B, so a port stays bit for bit with its HLSL twin on dx12.
MSL's own `log10`, and a SPIR-V that wrote one through its own extended set, would each round otherwise, so SGL writes the product on every target rather than the target's function.
A `double` overload waits for a `log2` of a `double`.

## CHK-531

The stages left out of the atomics and the image stores were left out for WebGPU, whose vertex stage writes no storage, and what WebGPU lacks there is the feature sg already had for `print`.
Vulkan asks the device for the same feature for a vertex, a geometry and a tessellation stage alike, and for a store as for an atomic, so one feature covers all of it.
D3D12 and Metal ask for nothing.
A plain buffer store was taken in those stages with no feature at all, so it needs the feature as the rest does.
Before, it wrote WGSL that WebGPU refuses, and a vulkan pipeline that a device without the feature refuses.
WebGPU and Metal draw a geometry or a tessellation stage as a compute pass or a mesh stage, where a write is free, so the feature costs only a native stage that needs it.
How often those stages run is another matter, which the feature leaves to the program.
Vulkan runs each of them at least once per vertex, output point or primitive, with no promise of exactly once.
It names the vertex and the evaluation stage as ones whose count of writing invocations is undefined.
So a counter in any of them holds a number no spec defines, as CHK-404 says of a decision, and only a polyfill, a compute pass of one thread each, counts exactly.
An update that means the same however often it runs, a `max` or a store of what the invocation was given, is what these stages are for.
They are not refused for a count, since a count is still what a device ran, which is what a profiling counter wants, and an append through a counter still records every primitive.

## CHK-522

The rule that a struct has one layout (EMIT-114) is there so a program's C++ side is the same on every backend: the struct a package generates is what every target reads.
A record a GPU API reads, such as a partitioned TLAS's write-instance argument, has no such layout: D3D12 and Vulkan hold the same fields in different orders.
So a struct with a target layout gives up the host mirror and keeps the portability.
The shader writes its fields by name, each target lays them out natively, and the host only sizes the buffer, through sg.
Nothing translates the records at run time, which is what the GPU-written tier of a build exists to avoid.
The first branch is the one the check judges, so a field read, a default and a constructor mean one thing on every compile, and only the bytes move.
It stays in the modules SGL ships, since a program's own struct is one the host writes too, and one layout is what lets the host write it.

## CHK-538

A local array indexed at run time is a memory operation on most GPUs, and nothing in the source said so.
DXC keeps every such array as an `alloca`, which a driver places in scratch, and a texture encoder ported from HLSL ran 2.4 times slower for per-subset endpoints indexed by a subset read from a table.
Whether a driver spills cannot be known to the compiler, and whether an index comes from data can, so that is what the rule asks about.
It follows what CHK-532 follows for padding: a cost that would surprise the author is never implicit.
A loop counter is stated because the loop is in the source, where a reader sees the trip count; unrolled, every index is a constant.
`.select` writes what the restructured encoder wrote by hand, separate locals chosen by the index, which keeps the values in registers and measured as fast as the hand-written form.
It stops at 8 elements, since each read is a choice over all of them, and a larger array costs more in choices than scratch does.
The annotation stands on the `let`, since that is where the cost is decided: a parameter is whatever its call passes after inlining, so a helper needs no annotation of its own.

## CHK-540

A struct with cases is one carrier whatever its case, so the rest of the pipeline sees an ordinary struct: no legalizer, emitter or native writer knows a struct has cases.
Every target lacks a union it could use, and WGSL cannot reinterpret memory, which is why the variant region is words that each field is the bits of.
The 32 leaves are a mask of one word, which is what a case set is held as wherever the check pass keeps one.

## CHK-543

Two sibling cases that name a field alike share nothing by accident: sharing is declared, by `@cases`, so a field's offset never depends on what its siblings happen to call theirs.
A part of a variant field as a place is its words read, changed and written back, which only an assignment does: a `mut` argument hands a place over, and the words are none.

## CHK-545

A constructor per leaf is what lets the compiler write the tag and the fields a `@when` fixes, which no caller could get wrong then.
A case that holds cases has none: a value is always in a leaf, so naming an inner case says too little to build one.

## CHK-549

A range is a fact attached to the field, not a type of its own: overloading, generics and arithmetic would otherwise each need a rule for it.
No `as` can name it for the same reason, so the store is where a value meets it: a constant is judged there, and any other value is checked where `SC_SHADER_UNDEFINED` asks for checks.

## CHK-553

A constant `flags` decides at check time which candidates a loop can meet, whether a commit ends the search, and which flags the target is never handed together.
It is also what HLSL's `RayQuery<flags>` takes as its template (EMIT-159), so every query of a compile is specialized on its flags.
A mask is data on every target and decides nothing the checker reads, so it stays any `int`.

## CHK-554

A query is the target's traversal state: SPIR-V holds it in a `Function` variable of `OpTypeRayQueryKHR` that nothing copies or stores.
HLSL's `RayQuery` and MSL's `intersection_query` are objects of the same kind.
A candidate is no state of its own, only the query read at one step, and a read is valid only in the state the query is in where it stands (EMIT-243).
So both stay where they were made, as a hit object does (CHK-516), and `c.triangle()` and `c.box()` are how a program keeps what it read.

## CHK-555

One loop in the `let`'s block, at its level, is a rule a reader checks by eye and the checker checks without following any control flow.
It also makes "stepped through once" true at run time: no loop around the candidate loop that is not around the `let` too, and no branch that skips the traversal and then reads its hit.
`continue` costs nothing to allow, since leaving a candidate uncommitted is what every target does with a candidate the shader does not commit.

## CHK-557

A member of the other kind on a single-kind query can only be a mistake, so it is an error.
On `.mixed` the kind is known at run time alone, and a program reads such a member under `if c.is_triangle`.
Refusing it would need flow typing, and the hit types already leave the other kind's fields undefined.

## CHK-558

Vulkan's valid usage, and WebGPU's draft, require a generated hit to lie between the ray's `t_min` and the committed `t`, and DXR leaves one outside undefined.
So SGL tests it before the target's commit, and an out-of-range commit means what an out-of-range report already means: no hit.
The `bool` is what tells the body whether to keep its attributes, since the query keeps only `t`.
No target's commit takes more than that, `CommitProceduralPrimitiveHit(t)` and `commit_bounding_box_intersection(t)` alike.
A commit of the other kind is a branch on the candidate's type, which costs a compare and makes `.mixed` defined where the targets leave it undefined.
`accept_first_hit_and_end_search` ends a DXR query at a shader's commit, and SGL writes the end itself where a target might go on, as the prelude's procedural trace already does.
The body still runs to its end, which is what lets a trace's procedural decision keep what it reported after the commit that ended its search.

## CHK-559

Inside the loop, what is committed changes with every step, and a read there would be a hit the traversal has not settled.
The target's committed reads are defined there, so it is SGL that refuses, to keep `q.hit` the trace's answer.
`void` attributes make the hit types the same ones a trace gives, so code that shades a trace's hit shades a query's.

## CHK-560

Stating the trace as the loop makes the two one feature with one meaning, and the native form of a trace already is this loop with its decisions inlined.
A trace keeps taking flags that are no constant, which a query does not, so the equivalence is stated for a constant `flags`.

## CHK-561

The workaround is a feature of the device rather than of the target, because the bug is a driver's.
NVIDIA's driver and WARP get such an atomic right, so a text for them keeps the native atomic and costs nothing.
It is written in the flattener, as prelude SGL, so every target and the interpreter take one form rather than an emitter each.
A loop over the distinct indices of the subgroup is no workaround while each round's invocations update together: Intel's driver gets a round wrong even with its index unmarked.
One update per round by one invocation is right on both drivers, and costs what a correct driver's combining does, one update per element and subgroup.
A compare-exchange per invocation is the form for the rest, right on AMD's driver and on Intel's in most runs.
[The reproduction](../../../../../../../docs/bugs-external/nonuniform-indexed-atomics-count-other-lanes/readme.md) measures each form on both.
The value before is each invocation's own in both forms, so the workaround changes no program's meaning, only its cost.
