# Checking

*Tracer: deliberately thin.*

The check pass reads the ASTs of one program and the modules it uses, resolves names, checks types and builds the flat tree of every entry point.
It is one pass, not three, and it carries what three samples need.
They are [cube.sgl](../../../tests/samples/cube.sgl), [helpers.sgl](../../../tests/samples/helpers.sgl) and [matrices.sgl](../../../tests/samples/matrices.sgl).
Back to the [semantics](_index.md); the reasons are in [why/checking.md](why/checking.md).

## The pass

* **CHK-1** The check pass reads the [ASTs](../syntax/ast.md) of the prelude, of the program's file and of the modules the program reaches, and it changes none of them.
* **CHK-2** The files of the prelude stand in front, then the library files of the modules the program reaches (CHK-346), then the program's file.
  A file is named by its position in that order ([why](why/checking.md#chk-2)).
* **CHK-3** A `module` line names the module its file belongs to (CHK-346).
  A program file without one is a module of its own, which no `use` can name.
* **CHK-4** The files stay separate, so a span points into the source of its own file, and a diagnostic names its file.
* **CHK-5** The check pass is total: any ASTs give a checked module and a list of diagnostics, `invalid` nodes and earlier diagnostics included.
* **CHK-6** What did not check has the **error type**.
* **CHK-7** The error type never causes a second diagnostic: whatever meets it is silent ([why](why/checking.md#chk-7)).
* **CHK-8** A construct of the language that the pass does not carry is the normal error `unsupported-yet`, and its detail names the construct ([why](why/checking.md#chk-8)).
* **CHK-9** The pass gives a construct it does not carry no meaning: its type is the error type.

## Symbols

* **CHK-10** A **symbol** is a `fun`, a `struct`, an `enum` or a `binding` declared at the top level of a file, named by its file and its declaration.
* **CHK-11** The module scope is unordered: a symbol may be used above its declaration.
* **CHK-12** A name is declared once in one scope, unless every declaration of it is a function, or one is a `struct` and every other a function (CHK-240).
  A later declaration is the normal error `duplicate-declaration`.
* **CHK-13** Several functions of one name are an **overload set**.
* **CHK-188** The module scope has two levels: the files of the prelude share the outer one, and the files of each module share an inner one of that module's own ([why](why/checking.md#chk-188)).
  A declaration of a module's file **shadows** what the prelude declares of its name, so a `struct vec3` there is no duplicate, and it shadows that struct's constructors with it.
* **CHK-189** Where both scopes declare nothing but functions of one name, the functions of both are one overload set.
  So are they where the prelude declares a struct and the program nothing but functions of its name: a program's `fun float4(v: float)` joins `float4`'s constructors.
* **CHK-192** Where a call matches functions of both scopes, those of the program's file are its only matching candidates ([why](why/checking.md#chk-192)).
  It is applied before CHK-254 ranks them, so two matches in one scope are still ranked.
* **CHK-190** A lookup from a prelude file sees the prelude's scope alone, and never a name of a module.
  An operator is looked up the same way: `a - b` in a prelude file chooses among the prelude's `@operator` functions alone.
* **CHK-191** What the check pass needs of the prelude by name is always the prelude's, whatever the program's file shadows.
  That is the type of a literal, of a condition and of a `for`, and `raster_pipeline_description`.
* **CHK-14** `type name = value` is an **alias**: a symbol whose name stands for the type its value names, in every type position.
  A value of the alias is a value of that type, so an alias makes no type of its own, and two aliases of one type are one type.
  An alias of a struct is called as the struct is, through its overload set as seen where the struct is declared, and reaches its type scope.
  An alias of an enum names its cases, `curve.linear`.
  An alias of a function type stands where that type does, a parameter's whole type alone (CHK-317); anywhere else it is `wrong-kind-of-name`.
  An alias that names itself, directly or through other aliases, is a `dependency-cycle`.
  An alias is no value, as its type's own name is none (CHK-63), and no type of a `fun T.name` extension yet, which is `unsupported-yet`.
  A `const` is carried by CHK-219.
  An `enum` is a symbol of its own, by CHK-142.
* **CHK-15** `notation` is `unsupported-yet`; `use` is CHK-347.
* **CHK-16** A symbol is in one of four states: untouched, in compilation, checked, or failed.
* **CHK-17** Compilation is on demand: needing a symbol that is untouched compiles it first ([why](why/checking.md#chk-17)).
* **CHK-18** Needing a symbol that is in compilation is the normal error `dependency-cycle`, its detail names the loop, and what needed it gets the error type.
* **CHK-19** A failed symbol gives whatever needs it the error type, without a diagnostic.
* **CHK-20** Compiling a function means its signature; a body is checked after every signature is known, except by CHK-135 ([why](why/checking.md#chk-20)).

Two structs that hold each other report `dependency-cycle` with the detail `a -> b -> a`.

```sgl sketch
struct a:
    x: b

struct b:
    y: a
```

## Modules

The program is checked with a **library**: the files of the module directories its caller was given, which the caller reads.

* **CHK-346** A library file belongs to the module its `module` line names, and every library file naming one module is a file of it ([why](why/checking.md#chk-346)).
  A library file without a `module` line belongs to no module and is not read.
  A module's name may be dotted, `module sv.scene`, and is then that whole name: no module `sv` holds it, nor is it one of a module `sv` (CHK-347).
  Only the modules the program reaches through `use`, directly or through another module, are checked.
  A program file whose `module` line names a module of the library is checked as one more file of that module.
* **CHK-523** SGL ships modules of its own, which a program uses as it uses any other, with no module directory of its own: `accel` alone so far.
  A shipped module joins the library where the program or a library file has a `use` of it.
  A library file handed in as that module's own file, `shaped-graphics-language/prelude/accel.sgl`, stands in for the shipped one, and so does a program that is that file.
* **CHK-347** `use m` binds the name `m`, and `use m as n` the name `n`, to module `m`, in the file that writes it alone ([why](why/checking.md#chk-347)).
  It brings no name of `m` into the file: what `m` declares is reached as `m.name` (CHK-348).
  `use a.b` binds `b`, the last part of the module's name, so two modules whose names end alike need `as` to be used by one file.
  A module is no value, so its name where a value or a type stands is `wrong-kind-of-name`.
  A `use` of a module no library file declares is `unknown-module`, and one of the file's own module `use-of-own-module`.
  A `use` in a function body is `unsupported-yet`.
  Two `use` lines binding one name, or a `use` binding a name a declaration of its file's module or of the prelude has, is `duplicate-declaration`, and that `use` binds nothing.
* **CHK-348** `m.name`, where `m` is a name a `use` of the file binds and no local hides, stands for the module-level name `name` of module `m` wherever a bare name could stand.
  That is a value, a call, a type, an entry of a binding list, a binding member, an enum case and `m.T.f(…)`.
  It finds what `m` declares and nothing of the prelude.
  A call `m.f(…)` takes the functions `m` declares as `f` alone: CHK-247's type scope of the first argument does not widen it.
  A literal converts to a struct of another module by the functions of its name visible where the struct is declared, its constructor among them, as a call finds them by CHK-247.
* **CHK-349** Modules that `use` each other in a loop are the normal error `module-cycle`, reported at the `use` that closes it, and its detail names the loop ([why](why/checking.md#chk-349)).
  A program file that joins a module (CHK-346) counts as that module.
* **CHK-350** A module the program uses is a library, and the tracer refuses what it cannot carry of one yet as `unsupported-yet` ([why](why/checking.md#chk-350)).
  Its entry points, pipelines and tests are not built when another file is compiled.
  Its `@operator` functions apply in every file that uses it, since an operator has no qualified spelling, and in no other.
  One binding list may name two bindings of one name from different modules, each its own group (EMIT-85).

```sgl sketch
// view.sgl, a file of a module directory
module view

binding frame:
    exposure: float

// a program
use view

@pixel fun shade(p: pixel_input){view.frame} -> target:
    return { color = float4(view.frame.exposure, 0.0, 0.0, 1.0) }
```

## Types

* **CHK-21** A type is canonical: two expressions name the same type exactly when they resolve to the same type, and nothing converts implicitly but a literal, by CHK-81 and CHK-253.
* **CHK-22** Each `struct` declaration is one type, whatever its fields.
* **CHK-23** A type position holds a name that resolves to a `struct` or an `enum`, or `void` (CHK-215); every other expression there is `unsupported-yet`.
  The exceptions are named where they are specified: a resource type (CHK-198), an array (CHK-285), a function type (CHK-317), a type parameter (CHK-338) and an instance of a generic struct (CHK-339).
  Cases of a struct are one too, where a position keeps them (CHK-541).
* **CHK-24** A name in a type position that is not declared is the normal error `unknown-name`, and one that stands for a function or a binding is `wrong-kind-of-name`.
* **CHK-25** A format is not a type: nothing such as `rgba8` exists.
* **CHK-26** A field, a binding member and a parameter have a type; one without is the normal error `missing-type`.
* **CHK-27** A `mut` member is `unsupported-yet`; defaults, properties and methods are [members](#members-and-constructors).
* **CHK-28** Two fields of one struct, two members of one binding and two parameters of one function differ in name, or the later one is `duplicate-declaration`.
* **CHK-381** `half`, `short` and `ushort` are the prelude's 16-bit float, `int` and `uint` ([why](why/checking.md#chk-381)).
  Their vectors are `half2` to `half4`, `short2` to `short4` and `ushort2` to `ushort4`.
  A literal converts to one by CHK-253, so `h * 0.5` with `h` a `half` is a `half` product, and `as` converts by CHK-197.
  The bit operators and the bit functions take no 16-bit integer yet, and the derivatives take no half, which WGSL's do not.
  A buffer whose element, placed by EMIT-111, is no whole number of 4-byte words is `unsupported-yet` ([why](why/checking.md#chk-381)).
  sg binds a buffer by whole words, so `buffer[half2]` is one and `buffer[half]` is not.
* **CHK-382** A builtin type's record may name the feature a value of it needs, as a builtin function's record may (CHK-322).
  `half` and its vectors name `shader_f16`, and `short`, `ushort` and their vectors name `shader_int16`.
  An entry point whose flat tree holds a value of such a type needs its feature, and a binding member that holds one is a form CHK-201 judges.
* **CHK-450** `long`, `ulong` and `double` are the prelude's 64-bit `int`, `uint` and `float`.
  Their vectors are `long2` to `long4`, `ulong2` to `ulong4` and `double2` to `double4`.
  A literal converts to one by CHK-253.
  A literal from 2^63 to 2^64 - 1 is held by a `ulong` alone, written `18446744073709551615u64` or wherever a `ulong` is asked for; no operator folds one with another number (CHK-394).
  Their operators are the arithmetic, the comparisons, a vector beside its scalar, and for `long` and `ulong` the bit operators; `abs`, `min`, `max`, `clamp` and `select` take them too.
  A double's maths functions are CHK-458's, and no subgroup operation takes a 64-bit value yet.
* **CHK-458** A `double` and its vectors take `sqrt`, `inverse_sqrt`, `floor`, `ceil`, `trunc`, `round`, `fract`, `sign` and `saturate`.
  They take `is_nan`, `is_inf`, `mix`, `step`, `smoothstep` and `fma` too, the vectors `dot`, `length`, `distance` and `normalize`, and a `double3` `cross`.
  No transcendental takes one, `sin` to `pow`: no target computes one in 64 bits, and a call is `no-matching-overload` whose detail says so; `x as float` takes the float's.
  Neither DXIL nor DXC's SPIR-V has a double `sqrt` or rounding, and DXC narrows a double handed to its float functions without a word, so the prelude writes each in SGL (EMIT-219).
* **CHK-451** `long`, `ulong` and their vectors name the feature `shader_int64`, and `double` and its vectors `shader_f64`, as CHK-382 says of the 16-bit types.
* **CHK-383** A 16-bit value crosses no stage edge: a member of one, at any depth of a struct an entry point takes or returns, is `unsupported-yet`.
* **CHK-454** A 64-bit value crosses a stage link, flat as an integer does (CHK-273), on every target that has its type (EMIT-196).
  A scalar or a two-vector takes a location, and a three- or four-vector two, so the next member's location is two on.
  A 64-bit value in a vertex input or a pixel stage's target is `unsupported-yet`, since no API has a format for it.
* **CHK-388** `bytes` and `mut bytes` are resources of their own kind, and `out bytes` is an error.
  The prelude's loads take either, its stores `mut bytes` alone, and `@coherent` applies to `mut bytes` as to a `mut buffer`.
* **CHK-387** An `@inline` binding holds no 16-bit value: a member that is one, or holds one at any depth, is `unsupported-yet` ([why](why/checking.md#chk-387)).
  It holds no 64-bit value either, whose push-constant layout no test has shown yet.
* **CHK-453** A constant block holds no 64-bit three- or four-vector, at any depth: one is `unsupported-yet`.
  It is wider than a 16-byte row, and EMIT-110 lays no vector of a constant block across one; a buffer holds it.
* **CHK-397** `mat3` and `mat2` are the prelude's 3x3 and 2x2 matrices of floats, column-major like `mat4` ([why](why/checking.md#chk-397)).
  `mat3(c0, c1, c2)` makes one of three `float3` or three `vec3` columns, `c0` first, and `mat2(c0, c1)` one of two `float2` columns.
  `m * v` of a `mat3` and a `float3` or a `vec3` gives the same type, and of a `mat2` and a `float2` a `float2`.
  `m * n` of two of one size is their product, which applies `n` first.
  `transpose(m)` of any matrix is its rows as columns, which is how a row vector times a matrix, HLSL's `mul(v, m)`, is spelled.
  `m.column(i)` and `m.row(i)` read one column and one row (CHK-407); none has another function yet, and no `==`.
  A local, a parameter, a result and a field of a struct a body holds may be one.
  **A `mat3` also stands in GPU memory**: a constant block, a buffer's element and workgroup memory, at its layout of EMIT-110 and EMIT-168.
  **A `mat2` stands there too**, its two columns back to back in 16 bytes, at its layout of EMIT-175.
  A member of a vertex input or a stage link may be either, as CHK-422 has it; any other struct that crosses a stage edge holding one is `unsupported-yet`.
  That is a pixel output, and a struct or an array in a vertex input or a stage link that holds the matrix.
  So are the ray data of CHK-326: a ray set's payload, a stage's payload, the attributes a hit carries or an intersection reports, and a callable's parameter.
  It is judged before an array holding it is (CHK-291), so the detail names the matrix and the path down to it.

## Members and constructors

* **CHK-407** `m.column(i)` and `m.row(i)` of any matrix are its column and its row `i`, a vector of its size, for an `int` index that may be known only when it runs.
  A matrix has no subscript `m[i]`: HLSL's is a row and WGSL's and MSL's a column, so the name says which one is read.
  An index outside the matrix has no value, as EVAL-84 has it of a call no target defines.
* **CHK-408** `affine3` is the prelude's affine map of space: a linear part and a translation, held as three rows of four `float`s ([why](why/checking.md#chk-408)).
  GPU memory holds it as CHK-518 states, and no stage edge carries one.
  `affine3.from_rows(r0, r1, r2)` makes one of its three `float4` rows, and `a.row(i)` reads one back, as CHK-407 reads a matrix's.
  `a * p` of a `pos3` translates it and gives a `pos3`, `a * v` of a `vec3` does not and gives a `vec3`, and `a * v` of a `float4` takes its own `w` and gives a `float3`.
  A ray-tracing stage's hit, candidate or box holds its placement as `object_to_world` and `world_to_object`, and crosses no stage edge for them: the flat tree builds it in place.
* **CHK-518** An `affine3` in GPU memory is its three rows of four `float`s, 16 bytes apart: 48 bytes at an alignment of 16 ([why](why/checking.md#chk-518)).
  That holds in a constant block, in a buffer and in a struct alike, and the host fills it as `slib::gpu_affine3`.
* **CHK-233** A struct and an enum each have a **type scope**: the properties and functions declared in its block, and its extensions (CHK-237).
  A field and a case are members of the type, and no function.
* **CHK-234** A `fun` in a type's block whose first parameter is `self` is a **method**, and `self` is a parameter of that type; `mut self` is CHK-48.
* **CHK-235** A `fun` in a type's block without `self` is a **static**, a function of the type scope like a method.
* **CHK-236** A property `name => value` is a function of the type scope whose one parameter is `self`, and whose result is the type of `value` by CHK-122.
  An extension property with `-> T` returns `T`, and its value is expected to be of `T` by CHK-82.
  A property's `=>:` block yields on every path, or it is `missing-return`, as CHK-125 has a function return; an extension property without a body is `expected-body`.
  A property is read-only: an assignment to it, or to a member of it, is `not-assignable`.
* **CHK-237** An extension `fun T.name` (AST-142) declares a function of the type scope of `T` from outside it: a method with `self`, a static without, and a property without parameters (AST-143).
  It is visible where a name of its file is visible, so one of the program's file is none of the prelude's (CHK-190).
  `T` names a struct or an enum, or it is `wrong-kind-of-name`.
  An extension inside a type's block is `unsupported-yet`; it is meant to extend `T` where that block alone sees it.
* **CHK-238** A type scope holds one kind of thing per name: a field, a case, a property and functions of one name are the normal error `member-name-clash`, at the later one.
* **CHK-239** A `struct` with a block has a **synthesized constructor**: a function of the struct's name, declared where the struct is, which returns the struct.
  A struct with cases has a constructor per leaf instead (CHK-545).
  Its parameters are the fields in field order, each with the field's type, default and named-only mark.
* **CHK-240** Functions of a struct's name may be declared wherever a `fun` may stand, and they are one overload set with its synthesized constructor where they are visible.
* **CHK-241** Two functions of one overload set in one scope whose parameters agree in type, name and named-only mark, in order, are `duplicate-declaration`, at the later one.
  The synthesized constructor is one of them.
  Across the prelude and the program's file, CHK-192 hides the prelude's instead.
* **CHK-242** A parameter may carry a default, `= value`, which makes it optional; a field's default is the default of its constructor parameter.
  So a field's default reads the fields before it bare, `inner: float = radius * 0.5`: they are the constructor's parameters, and no `self` exists yet.
* **CHK-243** A default may read the parameters before it and what its function's scope sees, and never what the call sees ([why](why/checking.md#chk-243)).
  A method's `self` is one of them, so a default reads `self.scale`.
  It is checked once, where it is declared, and it is of its parameter's type or `type-mismatch`.
* **CHK-244** A named-only parameter (AST-144) binds by name alone, and a named-only field makes its constructor's parameter named-only.
* **CHK-245** `self` in the body of a method or a property is its receiver, and anywhere else it is `unknown-name`.
* **CHK-384** `@swizzle` on a struct gives it swizzles ([why](why/checking.md#chk-384)).
  Its fields are two to four, each named by one character, and all of one element type that has a vector family: `float`, `int`, `uint`, `bool`, `half`, `short` or `ushort`.
  A struct that breaks this is `invalid-attribute-arguments`, and the detail names the field.
  The prelude's vectors carry it: `float2` to `float4`, `int2` to `int4`, `uint2` to `uint4`, `bool2` to `bool4`, the 16-bit vectors (CHK-381), `vec3`, `pos3` and `hpos4`.
* **CHK-385** A **swizzle** `v.zyx` names two to four fields of a `@swizzle` struct by their letters, in any order and with repeats.
  It is a value of the plain vector of the element type and the letter count: `float3` from a `vec3`, a `pos3` and a program's `rgb` alike ([why](why/checking.md#chk-385)).
  One letter is the field itself, by CHK-64.
  A letter that names no field, or a fifth letter, is `unknown-member`, and the detail names the letter.
* **CHK-409** `@swizzle(letters)` gives the struct a second alphabet, one letter per field in order, none of them a field's own ([why](why/checking.md#chk-409)).
  A swizzle takes its letters from one alphabet alone, so `c.rgb` and `c.xyz` read, and `c.xg` is `unknown-member`.
  One letter of the second alphabet is its field, as CHK-64 has a field's own.
  The prelude's plain vectors carry `rgba`: `float4` is `@swizzle(rgba)` and `float2` `@swizzle(rg)`, while `vec3`, `pos3` and `hpos4` carry none, so a position has no red.
  Every swizzle of either alphabet is a member by CHK-386.
* **CHK-386** Every swizzle of a `@swizzle` struct is a member of its type scope, as a field is (CHK-233) ([why](why/checking.md#chk-386)).
  So `v.xy` is the swizzle before any function is consulted (CHK-249).
  A function named `xy` visible at the use changes nothing, and `v.xy(…)` is still a call of it.
  A property or a function of the type scope, an extension included, whose name is a swizzle of the type is `member-name-clash`, at that declaration.
* **CHK-352** A swizzle whose letters are distinct is a place wherever its operand is one (CHK-112), so `=` and every `op=` take it.
  Its operand's indices are evaluated once, before any component is written, as a mut argument's are (CHK-316).
  One with a repeated letter, `v.xx = p`, is `not-assignable`.
  It is a mut argument too, `f(mut v.zx)`: the body reads and writes exactly those lanes, and a field or a swizzle of the parameter is one of them.
  A swizzle of a struct of the program is a new value built of its fields, which no body can write through, so as a mut argument it is `unsupported-yet`.

```sgl
struct falloff:
    radius: float
    inner: float = radius * 0.5
    .sharpness: float = 1.0
    width => self.radius - self.inner
    fun at(self, d: float) -> float => saturate((self.radius - d) / self.width)
    fun unit() -> falloff => falloff(1.0)

fun falloff.doubled => falloff(self.radius * 2.0, sharpness = self.sharpness)
```

A swizzle reads a struct of the program as it reads a prelude vector, and gives a plain vector either way.

```sgl sketch
@swizzle struct rgb:
    r: float
    g: float
    b: float

fun tint(c: rgb, clip: hpos4, p: float4) -> float4:
    let ndc = clip.xyz / clip.w     // float3, from an hpos4
    let mut q = p
    q.zw += ndc.xy                  // a swizzle with distinct letters is a place
    return float4(..c.bgr, q.w)     // c.bgr is a float3, never an rgb
```

## Void

* **CHK-215** `void` is a reserved name ([AST-137](../syntax/ast.md#atoms)): in a type position it is the type `void`, and anywhere else it is that type's one value.
* **CHK-216** `void` is a type like any other: a local, a parameter, a field and a result may be of it, and `let`, `return` and `print` take its value.
* **CHK-217** `==` and `!=` over two `void` values are the language's own and give `true` and `false`: both operands run, and the answer is known before either does.
* **CHK-214** A binding member of type `void` is `type-mismatch`: a member is a slot of the group's layout, and a void one fills none.

```sgl
fun note(x: float) -> void:
    print x

fun f(x: float) -> float:
    let done = note x
    if done == void => return x
    return 0.0
```

## Consts

* **CHK-219** A `const` at file scope stands for its value wherever it is named, and that value is known before the program runs ([why](why/checking.md#chk-219)).
  An `int` or `float` literal, `-` in front of one, an enum case or another `const` is that value as written.
  A `uint` literal with its `u` suffix is one too, which is never negative and fits 32 bits.
  A written `int`, `uint` or `float` converts an unsuffixed literal by CHK-253, as a `let` of that type does: `const a: uint = 5` is a `uint`.
  A leading dot names a case of the written type, `const f: pixel_format = .rgba8_unorm`, by CHK-152.
  Any other value is **computed**: checked as a test's body is, in a scope that lists no binding, and run once on the abstract machine, in `f32` as at run time.
  It may call the program's own functions, and be of any value type: a vector, a matrix, an array or a struct.
  A call that needs a binding is `binding-not-listed`, and a run that has no value, takes more than 100000 steps or fails an assert is `constant-without-value`.
  A computed `int`, `uint`, `float` or enum case is the same constant a literal is, so an array length or a `case` pattern takes it.
  A written type the value does not have is `type-mismatch`.
* **CHK-413** A `const` in a function body is one of CHK-219, named from its line to the end of its block, and it takes no attribute.
  Its value reads the file's names and the consts its body declared before it, and none of the function's parameters or locals: one of those is `unknown-name`.
* **CHK-221** A `const` whose value is an enum case names that case as a `case` pattern, so it counts for exhaustiveness as `e.case` does (CHK-159).
* **CHK-222** `true` and `false` are `@shadowable(false)` consts of `core.sgl`, whose values are the cases of `bool` (CHK-218).
* **CHK-405** `pi` is a `float` const of `core.sgl`, and a program's own `pi` hides it, as any shadowable name of the prelude is (CHK-220).
  `radians(d)` and `degrees(r)` of a `float` or a plain float vector convert an angle by it.
  `log10(x)` of a `float`, a `half` or a vector of either is `log2(x)` times the value of its type nearest log10(2), on every target ([why](why/checking.md#chk-405)).
  `mod(a, b)` is the remainder that floors, `a - b * floor(a / b)`, as GLSL's does, with `b` a scalar or of `a`'s type.
  The float `%` truncates instead, as C's `fmod` does (CHK-313, EVAL-83).
* **CHK-353** `@option` on a file-scope `const` makes it an **option**: a value the host sets for each compile, whose written value is its default ([why](why/checking.md#chk-353)).
  An option is a `bool`, a scalar or an enum case, an image format among them; one of another type is `unsupported-yet`.
  A value for a `float` option is written as its literal is, an integer among them, and the option holds the float nearest it.
  A value for a `uint` option is an integer literal from 0 to 2^32 - 1.
  A computed `const` reaches every option its value reaches, wherever it is named (CHK-355).
* **CHK-519** An option whose default names another option, directly or through what it computes, **follows** that option ([why](why/checking.md#chk-519)).
  A compile that gives it no value computes its default from the value the compile gives the one it names, and a value given for it stands instead.
  It reaches every option it follows, so an entry point that names it is compiled anew for each value of those.
  A host's options struct holds it unset, as a `cc::optional`, so a host that sets only the option it follows has it follow.
* **CHK-354** A compile names a value for each option it sets, and the option stands for that value wherever it is named, as CHK-219 has a `const` stand for its own.
  So a compile judges every rule on a constant with the values it gives, and a test with the defaults: no rule judges a value no compile gives.
  An option of the program's own module is named by its name, and one of a module the program uses by its qualified name, `common.taps` (CHK-348) ([why](why/checking.md#chk-354)).
  So a program's `taps` and a module's `common.taps` are two options, each set on its own.
  A value for a name no option is named by, a value of another type than the option's, and a second value for one name are each `invalid-option`, and the detail names it.
  A test runs with every option at its default.
* **CHK-355** An entry point's options are those named by its own declaration, by every function it calls at any depth, and by the bindings it lists ([why](why/checking.md#chk-355)).
  They are named by the structs any of those name too, a struct being named by a signature, a local or a member of its type.
  The structs a reached struct's own fields name are reached in turn.
  That takes in its workgroup size, its subgroup-size preference, an array's length and an image's format, and a branch CHK-356 removes too.
  Each distinct set of their values is one compile, so an option the entry point does not reach multiplies nothing.
  `sgl describe` reports them per entry point, and a pipeline's options are those of its stages together.

```sgl
const steps = 4
const scale = -0.5

fun sign(b: bool) -> float:
    return case b:
        true => 1.0
        false => scale
```

An option is read like any `const`, and a branch on it leaves the text with whatever only that branch used (CHK-356).

```sgl sketch
@option const lowres_motion_vectors = false
@option const tile = 8

@compute(tile, tile, 1) fun reproject(@thread_id id: int3){inputs}:
    let mut mv = float2(0.0)
    if lowres_motion_vectors:
        mv = inputs.mv_low[id.xy / 2].xy    // with the option off, mv_low is in neither the text nor the footprint
    else:
        mv = inputs.mv[id.xy].xy
    inputs.out[id.xy] = mv
```

## Enums

* **CHK-142** An `enum` declaration is a symbol and one type, whose kind is `enumeration`; two declarations are two types, as CHK-22 says of a `struct`.
* **CHK-143** A member of an `enum` block that is a case gives the type one **case**, named by that member, in the order written.
* **CHK-144** A case has an `int` value: the one it writes, or one more than the case before it, and 0 for the first.
* **CHK-145** Two cases of one enum may hold one value, so `all = 7` beside `red = 1` is a legal alias; two that hold one name is `duplicate-declaration` by CHK-28.
* **CHK-146** The written value of a case is an `int`, computed once before anything runs, as a const's value is (CHK-219).
  So `vertex = 1 << 0` and `double = lanes * 2` are case values, a function of the module among what they call.
  A value that reaches an option is `unsupported-yet`, since an enum is one type for every compile.
  A value that names a case of its own enum needs the enum it is part of, which is a `dependency-cycle`.
* **CHK-147** `enum.case` is an expression of the enum's type, and a name the enum has no case of is `unknown-member`.
* **CHK-148** An enum's own name is no value, by CHK-63.
* **CHK-149** `==` and `!=` over two values of one enum are the language's own, as `and` is by CHK-116: no function declares them, and each gives a `bool`.
  A leading dot on either side is a case of the other side's enum, by CHK-152: `api == .vulkan`.
* **CHK-150** An enum converts implicitly to no type and no type converts to it, `int` included, and it has no other operator ([why](why/checking.md#chk-150)).
  `e as int` is the one explicit conversion: the value of `e`'s case, written or counted (AST-115), so a case can be stored in a buffer without a `case`.
  It does not hold for a `@builtin enum`, whose value is its record's, and nothing converts back.
* **CHK-151** A nested declaration in an `enum` block is `unsupported-yet`; its properties and methods are those of a struct (CHK-233).
* **CHK-218** `bool` is a `@builtin enum` of the prelude with the cases `false` and `true`, in that order, so `bool.true` is a value like `light_kind.sun`.
  Its record makes it the targets' bool: CHK-149 and CHK-150 do not hold for it, since its `==` is the prelude's and `and`, `or` and `not` take it (CHK-116).
* **CHK-321** `@bitflags` on a `@builtin enum` makes its cases bits, which combine: its registry gives `|`, `&` and `has`, and a value may be several cases or none.
  `ray_flags` is one, with DXR's values.
  A `case` over one needs a `_` arm (CHK-159), which is where a combined value goes.
  `@bitflags` on an enum of the program is `unsupported-yet` ([enum futures](../incubator/enum-futures.md)).

```sgl
enum light_kind:
    point
    spot
    sun
```

## Structs with cases

* **CHK-540** A `struct` whose block declares a struct case (AST-162) is a **struct with cases** ([why](why/checking.md#chk-540)).
  Each case is a struct of its own that holds every field above it, and a case that holds cases is the set of the **leaves** below it.
  A value of a struct with cases is always in one of its leaves.
  A struct holds 32 leaves at most, and one with more is `unsupported-yet`.
  Two cases of one struct differ in name, or the later one is `duplicate-declaration`.
  A case is a member of its struct's type scope as a field is (CHK-233), so a property or a function of its name is `member-name-clash`.
  A struct with cases that is also a text type, a generic, a `@swizzle` struct, an edge struct or a ray set is `unsupported-yet`.
* **CHK-541** `S.c` in a type position names the leaves at or below case `c` of `S`, and `S.c or S.d` the leaves of either.
  A parameter, a result, a `let` and the type of `as` may name them, and any other type position is `unsupported-yet`.
  The type such a position names is `S` itself: no overload, conversion or layout tells `S.c` from `S`.
  What it adds is a fact the check pass keeps of each value of `S`: the leaves it is known to be in.
  A value stands where only some leaves may when each leaf it may be in is one of them, or it is `type-mismatch`, whose detail names the leaves beyond them.
  That is judged of an argument for a parameter, a returned value for a result, and the value of a `let` with a written type or an assignment to one.
  A `let` with a written type holds what it says, one without that is no `mut` what its value is known to be, and a `let mut` without one any leaf.
* **CHK-542** `v is p` is a `bool`: whether `v`, a value of a struct with cases, is in the leaves the pattern `p` names, and `v is not p` whether it is in none of them.
  A pattern is a leading dot `.c`, a case written out `S.c`, or patterns joined by `or`.
  A value of a struct without cases is `type-mismatch`, and a pattern that names no case of it `unknown-member`.
  **`is` narrows**: where `v` names a local or a parameter that is no `mut`, what a test says of it holds of the name wherever control reaches only through that test.
  A path of fields of such a name, `o.body`, narrows as the name does, and so does `self`, which no body assigns.
  So a branch of an `if` sees its condition hold and each condition before it fail.
  The second operand of `and` sees the first hold, that of `or` the first fail, and `not` swaps the two.
  A `while` body sees its condition hold, and the statements after an `assert` see its condition hold.
  The statements after an `if` chain see what every path that falls through it agrees on, the chain skipped where it has no `else`: after `if v is not .c: return`, `v` is in `c`.
  A `mut` name is never narrowed, since an assignment could change its case between the test and a read; a `let` of it is.
* **CHK-543** A field a case declares, in its paren list or its block, is a **variant field** ([why](why/checking.md#chk-543)).
  A value reads it where every leaf the value is known to be in holds the field.
  Elsewhere it is `unknown-member`, whose detail names the leaves that hold it.
  A field of the paren list without a name is named by its position, `.0`, as a tuple's element is.
  Two fields one leaf holds differ in name, or the later one is `duplicate-declaration`.
  Two sibling cases' fields of one name are two fields whatever their types, and neither is read where the value may be in either case.
  A variant field is a place where its object is one, and so is a part of it, `v.f.x = 1.0`: the field is read, the part assigned, and the field written back whole.
  A part of one as a `mut` argument is `unsupported-yet`, since a body would write through no place of its own.
  A variant field holds a scalar of 32 or 16 bits, a plain enum, a vector of those, or a struct or an array of what it holds; a 64-bit value or a matrix there is `unsupported-yet`.
  The tag and the words of the carrier (EMIT-275) are no member a name reaches, and a common field of their names, `_tag` or `_w0`, is `duplicate-declaration`.
* **CHK-544** A struct with cases that has a level its `@when`s do not tell apart holds a **tag**, a `uint`.
  A value's tag is its leaf's position among the leaves, each case counted before the cases it holds.
  A struct of one leaf, and one whose every level `@when`s tell apart, holds none.
* **CHK-545** Each leaf `c` of `S` has a **case constructor** `S.c(…)`, a function of the type scope of `S` whose result is `S` in leaf `c` ([why](why/checking.md#chk-545)).
  Its parameters are the common fields in field order, then the fields `@cases` gives the leaf, then each case's fields from the outermost down to `c`.
  A case's fields are its paren fields, then its block's, which are named-only where it has paren fields too.
  The fields a `@when` on the path fixes are the constructor's to write, and no parameter of it (CHK-546).
  A struct with cases has no constructor of its own name (CHK-239), since a value of it is always in a leaf.
* **CHK-546** `@when(condition)` on a case says which values are in it: a condition over the fields of its struct's root and of the cases above it, and never over a variant field of its own.
  Every case of one level carries one or none does, or it is `invalid-attribute-arguments`.
  A nested `@when` adds to its outer case's: a value is in the inner case where both hold.
  The **checked fragment** is a condition made of fields that are a `bool`, an enum, an `int`, a `uint` or a `float`, compared with constants and joined by `and`, `or` and `not`.
  Within it, two cases of one level that one value is in are `overlapping-cases`, whose detail names that value.
  A level **covers** where every value of its outer case is in one of its cases; a field with a range is judged over its range alone (CHK-549), and a float as though no NaN arises (CHK-435).
  A condition outside the fragment is `invalid-attribute-arguments`, unless `@unchecked` stands on its case, and a value is then in the first case of its level whose condition holds.
  A leaf whose every `@when` on its path is a conjunction of equalities of fields and constants is built by its constructor, which writes each such field to its constant.
  Any other leaf is a **view**: its constructor is `wrong-kind-of-name` where it is called, and `as` states a value is one (CHK-550).
  A field a `@when` reads is `not-assignable` through its struct, since an assignment would change the case under a reader; a whole value assigned changes it.
* **CHK-547** `@tag(.external)` on a struct with cases says no value holds its own case: it holds no tag and takes no `@when`.
  `is` and `case` over it are `wrong-kind-of-name`, and `as` states a case of it unchecked under every profile.
  `@tag` with any other argument is `invalid-attribute-arguments`, and so is `@tag` on a struct without cases.
* **CHK-548** `@cases(.c, .d)` on a field of a struct's root shares it among the cases it names: a variant field that every leaf at or below them holds, at one offset in each.
  An argument that names no case is `invalid-attribute-arguments`, and so is `@cases` on a struct without cases.
* **CHK-549** A field may name the range of its values, `x: int in 0..<10` (AST-163) ([why](why/checking.md#chk-549)).
  The field is an `int` or a `uint`, and its range two integer literals, the last included after `..=`.
  The field is of its type alone, so overloading, conversions and arithmetic see a plain `int`, and only a store into it is judged.
  A constant outside the range is `literal-not-representable`, and any other value is guarded by LEGAL-73 where it is stored.
  A range on another type is `unsupported-yet`, and so is one on a binding member.
* **CHK-550** `v as S.c` of a value of `S` states that it is in the leaves `S.c` names, which the check pass then knows of its result.
  Where `v` is known to be in them already it is `v` itself; otherwise it is guarded by LEGAL-73, unless `S` is `@tag(.external)`.
  `v as S.c` of a value of another type is `no-matching-overload`.
* **CHK-552** A method or a property a case's block declares is one of its struct's type scope, whose receiver takes a value of that case's leaves alone.
  So `self` is narrowed to the case in its body, and a call whose receiver may be in another case is `type-mismatch` by CHK-541.
  Two cases' methods of one name and one signature are `duplicate-declaration` by CHK-241, since a call resolves by its arguments and never by a case.
* **CHK-551** `case v:` over a struct with cases takes its arms apart by the leaves their patterns name (CHK-542), never by `==`.
  An arm runs for the leaves its patterns name that no arm before it took, and narrows the scrutinee to them where CHK-542 narrows it.
  An arm left no leaf is `unreachable-code`.
  It is exhaustive where its arms take every leaf the scrutinee is known to be in and its struct covers (CHK-546), or where it carries a `_`.
  Otherwise it is `non-exhaustive-case`, whose detail names the leaves left.

```sgl
struct shape:
    tint: float3
    case sphere(center: float3, radius: float)
    case flat:
        normal: float3
        case disk(radius: float)
        case plane

fun area_of(s: shape) -> float:
    if s is not .sphere:
        return 0.0
    return 4.0 * 3.14159 * s.radius * s.radius

test area_of(shape.sphere(float3(1.0), float3(0.0), 1.0)) > 12.0
test area_of(shape.plane(float3(1.0), float3(0.0, 0.0, 1.0))) == 0.0
```

A struct's own fields may say its case instead, as a material's type index does.

```sgl
struct material:
    kind: int in 0..<2
    roughness: float
    @when(kind == 0)
    case glass:
        ior: float
    @when(kind == 1)
    case metal:
        f0: float3

fun specular(m: material) -> float => case m:
    .glass => m.roughness * 0.5
    .metal => m.f0.x

test specular(material.metal(0.0, float3(0.9))) == 0.9
```

## Tests

* **CHK-224** A `test` is checked as a function of no parameter that returns `void`, on its own, wherever it stands: at file scope, in a struct or an enum, or in a function body.
  Its bindings are the ones it lists (CHK-333).
  One in a function body is checked after that body, and it never runs where it stands, so no jump in front of it makes it unreachable.
  Every `test` the source spells is run or fails, and none is ever left out.
  One whose surroundings are never checked, a function whose signature failed or a test inside a test, is checked as one at file scope.
* **CHK-225** In a test, and not in a function nested in one, an expression statement of type `bool` is a **check**: it must be true when it runs ([why](why/checking.md#chk-225)).
  Any other expression statement there that is no paren or juxtaposition call, and whose type is not `void`, is the warning `no-effect`, which the AST pass leaves to this one (AST-140).
* **CHK-226** The last code line of a test is a check, or it is `test-must-end-in-check` ([why](why/checking.md#chk-226)).
  The last code line is the last statement of its body, through the last branch of an `if`, the body of a loop and the last arm of a `case`.
  A test whose asserts are what it checks ends in `true // why`.
  A test that expects `.fail`, `.assert` or `.discard` is exempt, since it cannot pass without its run ending so, and so is a test with no statement, which the AST pass reported.
* **CHK-227** `assert condition` takes a `bool`, in a test or anywhere else, and `assert condition, message` a message too (CHK-424).
* **CHK-424** A message is a quoted literal, and it is no value: a string has no type, and a quoted literal anywhere else is `unsupported-yet`.
  A multi-line message is its content lines joined by `\n`, past the opening line's indentation, as STR-15 to STR-21 give a multi-line string.
  Each interpolation is checked where the message stands, and is a scalar, a plain vector of one, or an enum; anything else is `type-mismatch`.
  An `assert` message that is no quoted literal is `unsupported-yet`.
  `print value` with no quotes prints the one value, of any type.
  A condition that writes a buffer, prints, or calls a builtin with an effect is `unsupported-yet`, since no target writes an `assert` (LEGAL-53) and its effect would happen on the interpreter alone.
* **CHK-228** A test reads nothing of the function it stands in: a parameter, a local or a binding member of it is `test-captures-runtime-value`, since the test runs on its own.
  Those names are still visible, so they hide what the module has of the name; a `const` is no value of a run and may be read.
  A binding member the test lists is its own and no capture, whatever the function lists.
  A callee that needs a binding the test does not list is `binding-not-listed` by CHK-131, with a note that listing it gives it.
* **CHK-333** `test {a, b}:` lists the bindings the test reads, as a function's `{...}` does, and the driver that runs the test gives their values (EVAL-94).
  A binding it lists holds values, buffers, acceleration structures, textures, images and samplers, whose texels the driver binds too (EVAL-120).
  A test may state a texture's texels and a dynamic sampler's state itself, where its driver binds none (EVAL-127, EVAL-128).
  A `@workgroup` binding needs no listing (CHK-295).
* **CHK-229** In the flat tree a check or an `assert` is a `check` statement, whose body leaves every node of the condition in a `var` of its own.
  A node is an `and`, an `or`, a `not`, a comparison, a comparison chain, or a leaf any other expression is; it runs in the order and under the conditions the condition itself would run it.
* **CHK-230** A test whose body checked clean, and whose every callee inlines whole, has a flat tree of its own, of no stage and without a parameter.
  A test that expects a diagnostic has none, and neither has one in whose text the parser or the AST pass found an error.
* **CHK-231** `@expect` on a test names what it does, one argument each: `.fail`, `.assert`, `.discard`, `error = "kind"` or `warning = "kind"`.
  In a kind, `*` stands for any run of characters and `?` for one.
  An empty kind is `invalid-attribute-arguments`.
  Any other argument is `invalid-attribute-arguments`.
* **CHK-278** A test that expects `.discard` passes where its run ends at a `discard`, and like one that expects `.fail` or `.assert` it need not end in a check.
* **CHK-298** A test whose run reaches a builtin that takes derivatives runs as a quad of lanes (EVAL-140), and each such call stands in uniform control flow, as CHK-282 says of an entry point's.
  A barrier waits for nobody in it, and an atomic updates the memory its lanes share (EVAL-92, EVAL-93).
* **CHK-512** `test_texel`, `test_state`, `test_lane` and `test_lane_count` are called by a test alone, since they state what its run binds and which lane it is (EVAL-127, EVAL-141).
  An entry point that reaches one is `stage-not-allowed` at that call, and no target writes one.
* **CHK-232** In a test with an `error` or a `warning` expectation, every diagnostic of any phase inside it is the test's, and is reported nowhere.
  Inside is from its keyword to the end of its body.
  One expected diagnostic usually brings others with it, and the test exists to show that the one it names is reported.
  An expectation none of them meets is `unmet-expectation`, and a test that expects a diagnostic is judged by that alone and never run.
  A test with an unmet expectation reports what it took after all, since that is the likeliest reason, such as a parse error that kept the check from ever reaching what it names.
  A test that expects `.fail` passes where a check or an `assert` of its run is false, and one that expects `.assert` where its run stops at a false `assert`.
  Several of them on one test must all hold of its one run.

```sgl sketch
fun shade(k: float) -> float:
    @expect(error = "test-captures-runtime-value")
    test k > 0.0
    return k

@expect(.fail)
test 1 > 2
```

```sgl
fun square(x: float) -> float => x * x

test square 3.0 == 9.0

fun shade(k: float) -> float:
    test:
        let x = square 2.0
        x == 4.0
    return k
```

## Builtins and the prelude

* **CHK-29** The prelude is SGL source, and each of its files is checked like the program's file; CHK-138 says which files it has.
* **CHK-30** A declaration that carries `@builtin` stands for one record of the compiler's **builtin registry**.
  The key of a `struct` or an `enum` is its **name**, and the key of a `fun` is its name together with its parameter types, so every overload is a record of its own ([why](why/checking.md#chk-30)).
* **CHK-31** A `@builtin` declaration no record has the key of is the normal error `unknown-builtin`.
  That is a name the registry does not hold, a name it holds as the other kind of declaration, or parameter types no overload of the name takes.
* **CHK-32** A `@builtin fun` has no body, and every other `fun` has one, or it is the normal error `expected-body`.
* **CHK-33** A `struct` without a block is **opaque**: it has no fields and no constructor.
* **CHK-34** An opaque struct carries `@builtin`, or it is the normal error `opaque-struct-needs-builtin`.
* **CHK-35** A builtin struct with a block has real fields, and they are read like the fields of any struct.
* **CHK-36** `@operator("*")` on a function names the operator it stands for, as one quoted literal; anything else is the normal error `invalid-attribute-arguments`.
* **CHK-37** An `@operator` function is found through its operator alone: its own name is in no scope ([why](why/checking.md#chk-37)).
* **CHK-38** The pass knows the attributes of the table below, each on the node kind the table names.
* **CHK-39** Any other attribute, anywhere, is `unsupported-yet`, and arguments on a known attribute that takes none are `invalid-attribute-arguments`.
  An attribute that names a pipeline setting is known where CHK-181 says, and takes its value.
* **CHK-106** `@pure` on a function says that a call of it has no [effect](evaluation.md#effects); a `@builtin` without it is assumed to have one ([why](why/checking.md#chk-106)).

| on | the known attributes |
|---|---|
| a function | `@builtin`, `@pure`, `@barrier`, `@subgroup`, `@derivatives`, `@operator`, `@vertex`, `@pixel`, `@compute`, `@geometry`, `@tessellation_control`, `@tessellation_evaluation`, `@stages`, `@shadowable`, `@expect`, `@internal`, `@preferred_subgroup_size` |
| a function, as a ray-tracing stage | `@raygen`, `@miss`, `@closest_hit`, `@any_hit`, `@intersection`, `@callable` |
| a struct | `@builtin`, `@vertex`, `@pixel`, `@shadowable`, `@no_padding`, `@internal`, `@swizzle`, `@target_layout` |
| an enum | `@builtin`, `@shadowable`, `@bitflags`, `@internal` |
| a const | `@shadowable`, `@option` |
| a test | `@expect` |
| a binding | `@inline`, `@workgroup`, `@shadowable`, `@no_padding`, `@padding` |
| a binding member | `@unfilterable`, `@non_filtering`, `@sampler`, `@coherent`, `@atomic` |
| a struct field | `@bits` and `@absent` in a branch of a `@target_layout` struct (CHK-526), `@position`, `@per_instance`, `@stream`, `@interpolate`, `@format` on a `@vertex struct`, `@depth` and `@sample_mask` on a `@pixel struct`, `@per_draw`, `@edge_factors` and `@inside_factors` on any other |
| a parameter | the stage inputs of CHK-271 |
| a pipeline | `@raster`, `@compute`, `@raytracing` |
| a `for` statement | `@unroll`, `@max_iterations` |
| a `while` statement | `@max_iterations` |

* **CHK-323** `@internal` on a declaration of the prelude makes it the prelude's alone: no lookup from the program's file finds it, and the prelude's files still do.
  That holds for every path a lookup takes: a name, the type scope and declaring scope of a first argument's type (CHK-247), and `T.f(…)` (CHK-248).
  A builtin step that a function of the prelude wraps is `@internal` too, such as a step of a ray query or of a pipeline's trace.
  On a declaration of the program's file it hides nothing.
* **CHK-324** A function of the prelude may take a resource, as a function of the program may (CHK-366).
  Inlining substitutes it: the argument stands wherever the parameter is named, since no target holds a resource in a local.

```sgl
@builtin struct float

@builtin struct vec3:
    x: float
    y: float
    z: float

@builtin @pure fun dot(a: vec3, b: vec3) -> float
@builtin @pure @operator("+") fun add(a: float, b: float) -> float
```

## Bindings

* **CHK-40** A `binding` with a block is a symbol whose members have a name and a type; the composition form is `unsupported-yet`.
* **CHK-41** `@inline` on a binding is recorded on the checked binding, since an emitter needs it.
* **CHK-42** Each entry of a function's binding list is the name of a binding, bare or of a module (CHK-348); any other entry is `unsupported-yet`.
* **CHK-351** A binding listed twice in one list, by any two spellings of its name, is `duplicate-declaration` at the second.
* **CHK-43** A binding list is checked and never passed ([why](why/checking.md#chk-43)).
* **CHK-44** `binding.member` is an expression of the member's type, inside a function whose binding list names that binding.
* **CHK-45** In any other function it is the normal error `binding-not-listed`.
* **CHK-46** A binding is no value: its bare name in an expression is `unsupported-yet`.
* **CHK-171** A buffer member is known to the host by its path, `binding.member`, and a group's constant block by the binding's name ([why](why/checking.md#chk-171)).
  A module's binding is named as the program names it (CHK-348), `view.frame.exposure` and `view.frame`, whatever alias its `use` gave the module.
  So is it in the module's own description, so a group generated from the module and a shader that lists the binding name it alike.
  Every name of a binding the host reads says so: the interface's, the description's, a footprint's, an entry point's list and a pipeline's layout.
* **CHK-198** A texture, an image and a sampler are types of a binding member, as a buffer is, and none is a value: [bindings.md](../bindings.md) is the model.
  Two mentions of one such type are one type, and a member names each of them as its spelling does: `texture_2d[float4]`, `out image_2d[.rgba8_unorm]`.
* **CHK-199** A texture's argument is `float`, `int` or `uint`, one to four wide, and a texture without its argument is `wrong-kind-of-name`.
  Another type as the argument is `wrong-kind-of-name` too, and a name that is no type is `unknown-name` by CHK-24, so `texture_2d[rgba8]` is the latter.
* **CHK-200** An image's argument is exactly one enum case naming one of sg's image formats, `.rgba8_unorm`, or a `const` whose value is one, an option included (CHK-353).
  In a generic it may be a `pixel_format` value parameter, `image_2d[f]`, which each instance replaces by its case and an image argument deduces (CHK-339).
  Every rule that judges the format judges the value the `const` has.
* **CHK-201** A form some backend lacks is the normal error `needs-feature` on every target alike, unless a `require` grants its feature ([Features](#features)):
  `texture_2d_ms_array`, an image outside the portable image formats, and a `mut` image outside the three `r32` formats.
  The six 16-bit normalized formats are outside the portable ones, and a `mut` image of one needs `readwrite_norm16_image_formats` in place of `readwrite_image_formats`.
* **CHK-202** `@unfilterable` stands on a texture member of floats, and on any other binding member is `wrong-kind-of-name`.
  Elsewhere it is an attribute the pass does not know, by CHK-39.
* **CHK-203** `@non_filtering` stands on a `sampler` member, and on any other binding member is `wrong-kind-of-name`.
  Elsewhere it is an attribute the pass does not know, by CHK-39.
* **CHK-204** A `sampler name:` block in a binding is a member whose type is `comparison_sampler` where it sets `compare`, and `sampler` otherwise.
  Its settings are `sg::sampler`'s fields, each an enum case or a number; an unknown setting or value is `invalid-attribute-arguments`.
  The settings apply in source order, and a later one overrides what an earlier one set, `filter` over `mip_filter` included.
  An attribute on the block is judged as on any other binding member.
* **CHK-205** A static sampler in an `@inline` binding is `wrong-kind-of-name`, since such a binding holds constants only.
* **CHK-206** A texture, an image and a sampler are parameters of a `@builtin` function, of a function of the prelude (CHK-324) and of a function of the program (CHK-366).
  A buffer is a parameter of the last two.
  Anywhere else a value stands each is `unsupported-yet`.
* **CHK-207** A builtin's image parameter names the texel it loads or stores instead of a format, `out image_2d[float4]`, and is a pattern:
  it takes every image of that shape whose format's texel is that type, and which the shader may read where the pattern reads, or write where it writes.
* **CHK-194** A builtin's bare `texture_2d` or `image_2d` parameter is a pattern too, which takes every texture, or every image, of that shape, whatever it holds and however it is read.
  It is for what depends on neither, such as a size.
* **CHK-210** A call that hands a builtin an `@unfilterable` texture member, or one of integers, and a sampler member that filters is `type-mismatch`, and its detail names both.
  A sampler a texture's `@sampler` supplies counts as handed (CHK-279).
  A `sampler` member filters unless it is `@non_filtering`, and a static sampler filters unless every filter is `.nearest`.
* **CHK-211** `max_anisotropy` is an `int` literal from 1 to 16, and anything else is `invalid-attribute-arguments`.
* **CHK-212** A static sampler whose `max_anisotropy` is above 1 has every filter `.linear` once its settings are applied, or it is `invalid-attribute-arguments`.
* **CHK-279** `@sampler(name)` stands on a texture member and names a sampler member of the same binding, static or dynamic, or a file-scope sampler (CHK-314).
  A member of the binding hides a file-scope name.
  On any other member it is `wrong-kind-of-name`; a name neither the binding nor the file has is `unknown-member`, and one that is no sampler `wrong-kind-of-name`.
  A texture method called without its sampler takes the texture's `@sampler`, which is `missing-sampler` where the texture has none,
  and `type-mismatch` where it is not the kind the call takes: a `comparison_sampler` for a comparison, and a `sampler` otherwise.
* **CHK-280** A texture method's `offset` and `component` are constants: a literal, an enum case, a `const`, or a construction of those.
  An offset's literals are from -8 to 7, and a comparison's `level` is the literal `0.0`; anything else is `invalid-constant-argument`.
* **CHK-281** A call that samples a depth texture through a sampler that filters is `type-mismatch`, as CHK-210 is for an `@unfilterable` texture.
  A comparison takes a `comparison_sampler`, which is none of the samplers this counts.
* **CHK-535** `t.lod(coord, smp)` is the level of detail a `sample` of `t` at `coord` would read, clamped to the levels `t` has, a `float`.
  `t.lod_unclamped(coord, smp)` is the same level unclamped.
  They are methods of a `texture_2d` and a `texture_2d_array` of floats, and an array's takes no layer, since the level is the same in every layer.
  Each is `@stages(.pixel)` and takes derivatives, so it stands in uniform control flow as an implicit `sample` does (CHK-282).
  dx12 and metal ask the hardware, and vulkan's `OpImageQueryLod` gives both levels at once.
  WebGPU has no such query, so its text computes the level from `dpdx` and `dpdy` of `coord` and the size of level 0 (EMIT-273).
  That polyfill ignores the sampler's bias and its level clamps, and is an approximation: GPUs already disagree on an anisotropic level.
* **CHK-314** A `sampler name:` at file scope is a symbol whose type is `comparison_sampler` where it sets `compare`, and `sampler` otherwise.
  Its settings and its attributes are judged as CHK-204 judges a binding's static sampler.
  It is used by its name, handed to a builtin as CHK-206 says, or through a texture's `@sampler` (CHK-279).
  Either way it filters as a static sampler does for CHK-210 and CHK-281.
  Its name anywhere else is `unsupported-yet`; a test names it as a function does, and samples a texture its driver binds with it.
* **CHK-366** A function of the program may take a resource as a parameter: a buffer, `bytes`, a texture, an image, a sampler or an acceleration structure ([why](why/checking.md#chk-366)).
  Inlining substitutes it as it does a prelude function's (CHK-324).
  Its argument is a binding member of exactly the parameter's type, an element of a binding array, a file-scope sampler, or a parameter of that type handed on.
  Anything else does not match it, by CHK-70, and the access is part of the type: a `buffer[float]` is no argument of a `mut buffer[float]`, nor the reverse.
  `mut` on a buffer, `bytes` or an image is its access, as on a binding member, and never a caller's place (CHK-315).
  The parameter stands for its argument wherever it is named, so the member's access, its `@sampler` and its footprint are the parameter's, and the function lists no binding for it.
  A buffer or `bytes` parameter is subscripted, its `length` read, or handed to a call; a texture, an image or a sampler is handed to a call.
  A `let` of a resource is CHK-536; a `let mut`, a field and a result of a resource type stay refused.
* **CHK-536** `let t = v` of a resource names it as a parameter does (CHK-366): `v` is handed to the `let` as an argument is, and the name stands for it wherever it is read.
  So `v` is a binding member, an element of a binding array, a file-scope sampler, or a name that stands for one, and no local holds it on any target.
  An element's index is evaluated once, where the `let` stands, and keeps its `nonuniform` or `uniform` mark at every use.
  A resource chosen at run time, `if c => a.x else a.y` or a `case` of them, is `wrong-kind-of-name`, since no one member is what each use reads.
  So is a `let mut` of a resource, which could be assigned another, and an assignment to a name of a resource is `not-assignable`.
  A test names what it lists the same way (CHK-333).
* **CHK-367** `img[xy]` is a texel of an image member: a read of it is `img.load(xy)`, and an assignment to it is `img.store(xy, v)` ([why](why/checking.md#chk-367)).
  The subscript takes the arguments `load` takes, so an array's layer is named, `img[xy, layer = 2]`.
  It is judged as the call it stands for, so a read of an `out` image is `no-matching-overload`, and `img[xy] += v` reads and writes a `mut` one.
  A texel is stored whole, so a member of one is no place, and no `mut` argument hands one over: `img[xy].x = v` is `not-assignable`.
* **CHK-514** `t[xy]` is a texel of a texture member, as CHK-367's is of an image: `t.load(xy)`, whose arguments the subscript takes, so `t[xy, level = 2]` names a level.
  It takes level 0 unless told otherwise, as `load` does, and a cube has neither.
  A texture is only read, so an assignment to one is `not-assignable`.
* **CHK-390** `texel[F]` is a type: the texel of the image format `F`, which is what an image of that format loads and stores ([why](why/checking.md#chk-390)).
  `F` is judged as an image's argument is (CHK-200), so it may name an option, and the type is then decided per compile.
  Its component is `float` for a `_float`, `_unorm` or `_snorm` format, `uint` for a `_uint` one and `int` for a `_sint` one.
  Its width is the format's channel count: 1 for `r`, 2 for `rg`, 3 for `rg11b10_float`, and 4 for a four-channel format such as `rgba`, `bgra` or `rgb10a2_unorm`; a width of 1 is the scalar.
  An argument that is no image format is `wrong-kind-of-name`.
  The type needs no feature of its own: `texel[.r8_unorm]` is a `float` anywhere, and only an image of that format needs `extended_image_formats` (CHK-201).
* **CHK-391** `x as texel[F]` converts a scalar or a plain vector whose component is the texel's component to the texel ([why](why/checking.md#chk-391)).
  A wider `x` keeps its leading components, and a narrower one takes the components it lacks from (0, 0, 0, 1) in the texel's component type.
  An `x` of the texel's own width is `x`, by CHK-196.
* **CHK-392** An `x` whose component is not the texel's is `type-mismatch`, a conversion of kind being CHK-197's to write first: `(v as float4) as texel[F]`.
  A conversion that changes a width is `as texel[F]` and nothing else, so `float4 as float2` stays `no-matching-overload` by CHK-195.
  A literal keeps its own type rather than taking the texel's component, so `1 as texel[.rg32_uint]` is `type-mismatch` and `1u` is what converts.
  An `x` that is no scalar and no plain vector, `vec3`, `pos3` and `hpos4` among them, is `no-matching-overload`.
* **CHK-368** `@coherent` on a `mut buffer` or a `mut` image member makes it **coherent** across the workgroups of a dispatch ([why](why/checking.md#chk-368)).
  A write to it that its workgroup follows with a barrier, `storage_barrier` for a buffer and `texture_barrier` for an image, is visible to every invocation of the dispatch.
  That holds for every invocation that has read the result of an atomic update made after that barrier by an invocation of the writer's workgroup.
  On any other member it is `wrong-kind-of-name`, and it needs `device_coherence`, a form CHK-201 judges.
* **CHK-369** `@padding(.none)` places GPU memory as a C++ compiler places a struct of the generated host types, and promises that layout to the host ([why](why/checking.md#chk-369)).
  On a binding it places the binding's constant block (EMIT-154) and every buffer's element (EMIT-167); on a buffer member, that buffer's element.
  Without it, or with `@padding(.natural)`, memory is placed at its natural alignment (EMIT-110).
  On any other member it is `wrong-kind-of-name`, since a constant takes its block's padding.
  `@padding(.every_element)` on a constant block's member that is an array of values starts each element on a row (EMIT-172).
  On any other member it is `wrong-kind-of-name`, and on a binding `invalid-attribute-arguments`, since it stands on the array it pads.
  `.every_column` is `unsupported-yet`, since a `mat3`'s columns stand 16 bytes apart already.
  Any other argument, and the attribute on a `@workgroup` binding, is `invalid-attribute-arguments`.
* **CHK-532** A buffer whose element is a builtin that strides past its C++ host type states its `@padding`, on the member or on the binding.
  `buffer[float3]` strides by 16 where `tg::vec3f` takes 12, and `buffer[mat3]` by 48 where `tg::mat3f` takes 36; without either it is `padding-not-stated`, naming both strides.
  `@padding(.natural)` keeps the natural layout (EMIT-110) and `@padding(.none)` takes the host's.
  A host that writes its own values sees no generated struct, so a padding that would surprise it is never implicit; a struct's element is the generated struct the host writes, and needs no statement.
* **CHK-539** A binding member `m: constants[T]` is a constant buffer of its own, holding one `T` ([bindings.md](../bindings.md#constant-buffers-of-their-own)).
  `binding.m` is an expression of type `T`, read whole or by field as a plain member is.
  It takes a slot of its group as a resource does, in declaration order, and its footprint names `binding.m`; it is no field of the group's block of plain members.
  `T` is a struct of the program, laid out as a constant block holds it under the binding's `@padding`; a builtin or any other type is `wrong-kind-of-name`, and so is anything but one argument.
  It is a constant: an assignment to it or into it is `not-assignable`, and `mut` or `out` on it is `wrong-kind-of-name`.
  In an `@inline` binding, in a `@workgroup` binding, and anywhere but a binding member's type it is `wrong-kind-of-name`.

```sgl
@inline binding constants:
    view_projection: mat4

@vertex fun main_vs(v: cube_vertex){constants} -> pixel_input:
    return {
        position = constants.view_projection * v.position
        normal = v.normal
        color = v.color
    }
```

## Functions

* **CHK-47** A function has typed parameters, and its return type stands behind `->`; one without returns `void`, by CHK-121.
* **CHK-48** A function with `mut self` is `unsupported-yet`, and it fails as a whole; type parameters are [CHK-338](#generics).
* **CHK-315** A parameter `p: mut T` over a value type is a **mut parameter**: the caller's place, which the body may assign like a `let mut` local ([why](why/checking.md#chk-315)).
  Over a resource or a stream, `mut` is its access instead (AST-128).
  An entry point takes no mut parameter but a ray-tracing stage's payload (CHK-328), and `mut p: T` is `unexpected-keyword`, since a parameter's `mut` is written on its type.
* **CHK-49** A function whose signature holds the error type is failed.
* **CHK-50** A function body is an ordered scope: a parameter is visible from the start, and a local from the statement after its `let`.
* **CHK-51** `let name = value` introduces an immutable local of the type of `value`.
* **CHK-52** `let name : type = value` needs `value` to be of `type`, or it is the normal error `type-mismatch`.
* **CHK-53** A local **shadows** every earlier local and parameter of its name, in its own block or an enclosing one, from the statement after its `let`, as in Rust ([why](why/checking.md#chk-53)).
  The value it is given still sees the one it hides, and its type may differ.
* **CHK-54** A local or a parameter may have the name of a module-level symbol, and shadows it as it shadows a local ([why](why/checking.md#chk-54)).
* **CHK-420** A `scope:` block (AST-156) is a scope of its own: a local declared in it ends with it, and one of the enclosing block stays visible and may be shadowed.
  What the block does to the flow is what the statement does, so a `return` in it makes what follows unreachable as an `if` that returns on every path would.
  Types and values share one namespace, so behind it the name is the local wherever it stands: a call of it is CHK-78, and a type position holding it is the normal error `wrong-kind-of-name`.
  A parameter's type is resolved before any parameter is in scope, so `light: light` is fine.
* **CHK-220** A symbol that carries `@shadowable(false)` is hidden by nothing, and it stays what its name means.
  A declaration of the program, a local, a parameter or a `for` variable of its name is `shadows-unshadowable`.
  Its one argument is `false` or `true`, on any declaration it stands on, and anything else is `invalid-attribute-arguments`.
* **CHK-266** Every type of `builtins.sgl` is `@shadowable(false)`, and the types of `core.sgl` are not.
  A program's own `int` would be a second type that reads like the first, while a literal stays of the prelude's, so `level: int = 0` would read `expected int, got int`.
* **CHK-55** `let _ = v` evaluates `v` and binds nothing, which says a value is dropped on purpose; `let mut _` and a `let _` with no value are `wrong-kind-of-name`.
  Any other pattern in a `let` is `unsupported-yet`; `let mut` is CHK-111.
  A `let mut` with a written type may stand without a value, `let mut v: float`, and holds nothing until it is assigned.
  Every read of it must come after an assignment of it whole on every path to the read, or it is the normal error `read-before-assignment`.
  A `while` or a `for` may run its body no time, so what only the body assigns counts nowhere after it; after a `loop:` it counts on the paths through each `break`.
  It is judged on the tree an entry point or a test inlines, so a branch on a constant counts only as the branch it takes (CHK-356).
  A `let` without a value that is no `let mut`, or has no written type, is `unsupported-yet`.
* **CHK-56** `return value` needs `value` to be of the function's return type, or it is `type-mismatch`.
* **CHK-57** An arrow body `=> value` is `return value`.
* **CHK-58** A block body that returns a value does so on every path, by CHK-123 to CHK-125.
* **CHK-59** A declaration inside a function is `unsupported-yet`, a `test` excepted (CHK-224).
  `assert` is CHK-227, a call is a statement by CHK-137, and every other statement is [control flow](#control-flow).

## Expressions

* **CHK-60** A number literal with a DOT or an exponent, in decimal and without a suffix, is a **float literal**, whose **default type** is the prelude's `float`; a sign directly on it is part of it.
  At its default type as anywhere else, it is one `float` holds by CHK-253, or `literal-not-representable`.
* **CHK-61** A decimal literal of digits alone is an **integer literal**, whose default type is the prelude's `int`, and a sign directly on it is part of it.
  A number literal is of its default type wherever no other type is asked of it by CHK-253.
  An integer literal is held in 64 bits, signed or as a `ulong` (CHK-450), and one beyond them is `unsupported-yet`, as is a literal with a `p` exponent; a suffix is CHK-357.
  One the type it ends up with does not hold, its default type included, is `literal-not-representable`: `let u: uint = 3000000000` is legal and `let i = 3000000000` is not.
* **CHK-269** A literal of hexadecimal digits behind `0x`, or of binary ones behind `0b`, is an integer literal like a decimal one ([why](why/checking.md#chk-269)).
  Its value is the number it spells: `0xffff'ffff` is 4294967295, which a `uint` holds and an `int` does not, and `-0x8000'0000` is the most negative `int`.
* **CHK-357** A literal with a suffix ([NUM-15](../syntax/numbers.md#inside-the-symbols)) is of the type its suffix names wherever it stands, and converts to no other ([why](why/checking.md#chk-357)).
  `i`, `u` and `f` name `int`, `uint` and `float` at the width 32, `short`, `ushort` and `half` at 16, and `long`, `ulong` and `double` at 64; any other width is `unsupported-yet`.
  An `f` on digits alone makes a float literal of the value they spell, so `1f` is `1.0`, and an `i` or a `u` on a float literal is `literal-not-representable`.
  A value its type does not hold is `literal-not-representable`, as by CHK-253.
* **CHK-62** A name resolves to a local or a parameter first, and to a symbol of the module after that; one that resolves to nothing is `unknown-name`.
  A body reads the members of its receiver through `self` alone: a bare `radius` in a method is no field of `self` ([why](why/checking.md#chk-62)).
* **CHK-63** A name that stands for a struct, a function or a binding is no value by itself: it is `unsupported-yet`.
* **CHK-64** `value.name` is the field `name` of the struct type of `value` where it has one, and a call by CHK-249 otherwise.
  A name with neither a field nor a candidate is the normal error `unknown-member`.
* **CHK-65** `(x)` is `x`.
* **CHK-152** `.name` is the case `name` of the enum the context expects.
  Today that is the scrutinee of a `case`, the field a pipeline setting assigns (CHK-178), the written type of a `const` (CHK-219) and the parameter a call's argument meets.
  A leading-dot argument binds only a parameter of an enum that has its case, so two candidates of different enums that both have it are `ambiguous-overload`.
  A leading dot where no type is expected is `unsupported-yet`, and one whose expected type is no enum, or has no such case, is `unknown-member`.
* **CHK-66** Every expression kind not named in this section is `unsupported-yet`.

## Calls and overloads

* **CHK-67** A paren call `f(x)` and a juxtaposition call `f x` are the same call.
* **CHK-68** An infix or a prefix operator is a call of the `@operator` functions of its spelling, with its operands as arguments.
* **CHK-69** Operators, functions, methods, properties and constructors are one mechanism: each call resolves by CHK-70 to CHK-73.
* **CHK-247** The **candidates** of a call of `foo` are the functions named `foo` visible at the call, and those of the type scope of its first argument's type.
  They also include the functions named `foo` visible where that type is declared.
  A dot call `a.foo(…)` has `a` as its first argument, so it and the free call `foo(a, …)` have the same candidates ([why](why/checking.md#chk-247)).
  A free call has them whatever else `foo` names at the call, a struct or a const included, and is `wrong-kind-of-name` only where it has none.
* **CHK-248** `T.foo(…)`, where `T` names a struct or an enum, has the functions of the type scope of `T` as its candidates, and `T` is no argument.
* **CHK-249** `a.foo` without an argument list is the field `foo` where the type of `a` has one, and a call of `foo` with `a` as its one argument otherwise.
  A field takes part in no call: `a.foo(…)` has the candidates of CHK-247 whatever the fields of `a` are.
* **CHK-250** A candidate **binds** a call's arguments to its parameters: a positional argument fills the parameter at its position, and a named argument the parameter of its name.
  The receiver of a dot call is position 0.
* **CHK-251** A positional argument after a named one binds only where every argument before it stands at its own parameter's position ([why](why/checking.md#chk-251)).
* **CHK-252** A candidate does not bind where an argument names no parameter, a parameter is filled twice, a positional argument reaches a named-only parameter or lies past the last.
  It does not bind either where a parameter without a default is left unfilled.
  A parameter left unfilled takes its default.
* **CHK-317** A **function type** `(A, B) -> R` is the type of a parameter and of nothing else ([why](why/checking.md#chk-317)).
  A local, a field, a member, a result or an element of one is `wrong-kind-of-name`.
  So is one under a parameter's `mut`, since a function is no place, and one as a type argument, `report[(float) -> float]`.
  Two function types of the same parameter types and result are one type.
* **CHK-318** A parameter of function type takes a function's name, an arrow lambda `x => value`, or a parameter of the same function type handed on.
  A name takes the one function of its name whose parameters and result are the type's exactly, none of them `mut`; a builtin or an entry point is none.
  A lambda takes the type's parameter types, a parameter type it writes must be the same, and its value must be the type's result.
  It is checked where it stands, and it sees every name visible there; any other lambda is `unsupported-yet`.
  A function or a lambda meets no parameter of any other type, and its chain has length 0.
* **CHK-319** A call of a parameter of function type is a call of the function it was handed, inlined where the parameter is called.
  A lambda is written out there with the names it saw where it was written, so a function value is never a value of any target.
  So a function handed over reads the bindings it lists itself, and the function it is handed to lists none of them: a library calls back into a shader without knowing its bindings.
* **CHK-316** `mut x` in a call hands over a place, and it fills a mut parameter alone ([why](why/checking.md#chk-316)).
  A mut parameter takes an argument marked `mut` and nothing else, and a marked argument binds to nothing else.
  So a default on a mut parameter is `default-not-allowed-here`, at the declaration.
  The argument is a place by the rules of an assignment's left side, or `not-assignable`, and its type is the parameter's exactly, so its chain has length 0.
  Its indices are evaluated once, where the call binds it, and the body reads and writes that one place wherever it names the parameter.
  A call that a candidate would match but for its marks is `no-matching-overload`, and its detail names each parameter and says whether it takes the mark.
  That is a mark missing on an argument of a mut parameter's type exactly, or one written on an argument of another parameter.
* **CHK-416** A dot call's receiver that is a place meets a mut first parameter as `mut x` would, with no mark written, and any other parameter as a value.
  A free call marks its argument because it could be any expression, and a receiver standing before a dot is visibly the place it names.
  A receiver that is no place, `f().bump()` or an immutable local, meets no mut parameter, and the detail says why it is none.
  Where the argument a mark is missing on is no place this rule takes, the detail says why it is none instead, since the mark would fix nothing.
  Several marks, and a dot call, which has nowhere to write one, are shown as the whole call written with every mark right: `twice(mut v)`.
* **CHK-70** A candidate **matches** when it binds, and each argument converts to its parameter's type by a **conversion chain**.
  An argument of the parameter's type does so by a chain of length 0, and so does one a pattern parameter takes (CHK-194, CHK-207); a literal converts by CHK-81 or CHK-253.
* **CHK-253** A number literal converts to a numeric type that holds it: by a chain of length 0 to its default type, and of length 1 to any other ([why](why/checking.md#chk-253)).
  An integer type takes an integer literal whose value it holds exactly.
  A float type takes a float literal rounded to nearest within its range, once, from the decimal it spells, never through a double on the way, and an integer literal it holds exactly.
  A float literal converts to no integer type.
  A literal that meets one expected type which does not hold it is the normal error `literal-not-representable`, and in a call its candidate does not match.
* **CHK-580** An integer literal, written or folded (CHK-394), that `x as T` converts to an integer type `T` holding it is a literal of `T` ([why](why/checking.md#chk-580)).
  The conversion states the type, as an expected type states it, so `0x8000'0000 as uint` and `(1 << 31) as uint` are the `uint` 2147483648.
  It holds for `int`, `uint`, `short`, `ushort`, `long` and `ulong`: `40000 as ushort` and `0x8000'0000 as long` are literals of their types too.
  Nothing reinterprets bits: a literal `T` does not hold converts from its default type, as any value does.
  So `(1 << 31) as int` stays `literal-not-representable`, `-1 as uint` stays CHK-197's conversion of an `int`, which a constant refuses (CHK-312), and `70000 as ushort` has no conversion.
  A float literal and a float `T` are not this rule's: `1.5 as int` truncates the `float` 1.5.
  An integer literal converted to a float type converts as before, so `16777217 as float` converts the `int`.
* **CHK-254** Of two matching candidates, one is **better** when its chain is no longer for any argument and shorter for at least one ([why](why/checking.md#chk-254)).
  The best is better than every other.
  A default costs nothing, so `f(x)` beside `f(x, y = 1)` leaves `f(v)` without a best.
* **CHK-255** Among matching candidates whose chains are of equal length at every argument, a function of a type scope is better than one found by name at the call.
* **CHK-257** An operator whose operands are all integer literals, and whose best candidate converts one of them, is the normal error `literal-needs-type` ([why](why/checking.md#chk-257)).
  `7.0 / 2` is the float `/`, since one operand is no integer literal.
* **CHK-270** A `<<` or a `>>` whose count is a constant outside 0 to 31 is the normal error `shift-out-of-range`, whatever it shifts; a count computed at run time keeps its low five bits (EVAL-86).
* **CHK-452** Of a `long` or a `ulong` the count is 0 to 63, and one computed at run time keeps its low six bits (EVAL-104).
* **CHK-310** A **constant** is a literal, an enum value, or a construction, a member, a logical operator or a call of a `@pure` builtin whose operands are all constants.
  It is judged on the flat tree of each entry point and each test, where a literal argument of an inlined call stands for its parameter (EVAL-48), and folded by the abstract machine.
  A `let` holds no constant, even of one: WGSL folds what it creates the shader from, and a local is no part of that.
  WGSL refuses at shader creation what CHK-270, CHK-311 and CHK-312 refuse, so they hold on every target, and an entry point is written for all of them or none (EMIT-13).
* **CHK-311** A call with no value is the normal error `constant-without-value`.
  That is an integer `/` or `%` by a constant with a zero component, whatever it divides, and a call of constants that EVAL-84 or EVAL-87 leaves without a value.
  One that stands in a prelude body is reported at the program's call that reached it, since a program cannot fix the prelude.
* **CHK-312** A call of constants whose value its type cannot hold is the normal error `constant-not-representable`, which WGSL folds exactly and refuses.
  That is an `int` sum, difference, product, negation, absolute value or left shift outside the `int`s, and a `uint` shifted left past its top bit.
  It is the same of a `short` and a `long`, whose overflow has no value (EVAL-150), though WGSL has neither: one outside the `short`s or the `long`s, and a `ulong` shifted left past its top bit.
  It is also a negative `int` converted to `uint`, and a `float` result that is infinite or NaN that arithmetic or a conversion makes from finite operands: an overflow, `0.0 / 0.0`.
  So is a constant integer converted to an integer type that does not hold its value, by `as` or by `T(x)` ([why](why/checking.md#chk-312)).
  `short(-40000)`, `100000 as short`, `int(3000000000u)` and `ushort(-1i16)` are refused, and `short(-32768)` and `uint(5u64)` keep their values.
  A conversion at run time keeps CHK-197's low bits, as it did.
  A call of constants with `T.nan`, `T.infinity` or one made of them among its operands stands (CHK-563), such as `T.infinity * 2.0` and `min(c, T.infinity)`, and EMIT-287 writes it.
  `T.from_bits` of a constant whose result is non-finite stays refused, so a NaN or an infinity is written by its name.
  A `uint` sum, difference and product wrap, as WGSL folds them, and so do a `ushort`'s and a `ulong`'s.
* **CHK-563** `T.nan` and `T.infinity` are constants of `T` for `half`, `float` and `double` ([why](why/checking.md#chk-563)).
  `T.nan` is a NaN, whose bits are `0x7E00`, `0x7FC00000` and `0x7FF8000000000000`; a program that needs other bits, a payload, writes `from_bits` of a `let`.
  `T.infinity` is positive infinity, and `-T.infinity` negative.
  One that stands where the float guarantee is `.fast` (CHK-435) is `non-finite-at-fast`, whose detail says to state `@float(.specials)` on the function that uses it.
  That guarantee is the strictest `@float` of the entry point and of each function the expression was inlined through, so a `.specials` function elsewhere in the entry point keeps none of it.
  A const that holds one is judged where it is named.
  A compile's floor counts for nothing here, since the check pass judges the source, and a test, which runs on the abstract machine alone, names them freely.
  Where the guarantee is `.specials` or stricter, a copy, a store, a construction, `select` and `.bits` keep their bits, and arithmetic, a comparison or a conversion on them is IEEE's.
* **CHK-313** A `/` or a `%` whose operands are all integer literals is the normal error `literal-needs-type`, although `int` has both ([why](why/checking.md#chk-313)).
  So `1 / 3` is an error, and `1.0 / 3`, `(1 as int) / 3` and a division of two `int` locals are not.
* **CHK-394** A prelude operator whose operands are all number literals is a **folded literal**, a number literal of the value it gives ([why](why/checking.md#chk-394)).
  It converts by CHK-253 where it is used, as a written literal does.
  It folds an integer in 64 bits where every operand is one, exactly, and a float wherever one operand is, as the IEEE operations of the type it ends up with (EVAL-153).
  Each literal of a float fold is rounded once to that type, and each operator is one operation of it, so `16777216.0 + 1.0 + 1.0` is 16777216.0 as a `float` and 16777218.0 as a `double`.
  An integer literal among its operands converts by CHK-253, so a type that does not hold it exactly does not hold the fold: `0.5 + 2049` is no `half`, and `16777217 + 0.5` no `float`.
  `+`, `-`, `*`, `&`, `|`, `^`, `<<`, `>>`, a prefix `-` and `~` fold over integers, and `+`, `-`, `*` and `/` over floats.
  An integer `/` or `%` is CHK-313's error and folds to nothing, nor does a float `%`, a shift whose count CHK-270 refuses, or a sum past 64 bits.
  The type a folded literal ends up with holds its value, or it is `literal-not-representable`: `2147483647 + 1` is no `int`, and is a `uint`.
  A comparison of two number literals is a `bool` literal, so a branch on it is flattened on the side it takes (CHK-356).
  Float literals compare as the floats they fold to, so `0.1 + 0.2 == 0.3` is true.
  An operator the program declares is a call, and never folds.
* **CHK-71** No matching candidate is the normal error `no-matching-overload`, and its detail spells the call with its argument types and says why each candidate did not match.
* **CHK-72** Matching candidates without a best are the normal error `ambiguous-overload` ([why](why/checking.md#chk-72)).
* **CHK-73** The best matching candidate is the call's target, and its return type is the call's type.
* **CHK-256** The spelling is checked on the target: `a.foo` whose target is no property, and `a.foo(…)` whose target is a property, are the normal error `call-spelling`.
  Its detail gives the other spelling.
  A free call may reach a property: `length(v)` is legal where `length` is a property ([why](why/checking.md#chk-256)).
* **CHK-74** A call of a function that is not `@builtin` resolves like any other, and it is inlined, by CHK-127 to CHK-132.
* **CHK-75** A call whose callee names a struct is a call of that struct's overload set: its synthesized constructor and the functions of its name (CHK-240).
* **CHK-76** A call whose target is a synthesized constructor is a **construction**, and its type is the struct.
* **CHK-77** A splat argument `..value` in a call of a struct's name stands for the fields of `value`, in order, as positional arguments.
  `value` is of a struct type with fields, or it is `type-mismatch`.
* **CHK-78** A splat in any other call, a call of a local and type arguments after a struct's name are `unsupported-yet`.
* **CHK-79** A callee that names a binding is `wrong-kind-of-name`.
* **CHK-80** `and`, `or` and `not` are no functions: CHK-116.
* **CHK-195** `x as T` is a call of the `@operator("as")` function whose one parameter is the type of `x` and whose result is `T`.
  The result takes part in the match, since the overloads of `as` differ in it; no such function is `no-matching-overload`.
* **CHK-196** `x as T` where `x` already has the type `T` is `x`.
* **CHK-411** An `as` whose type is an arithmetic or bit operator run is the normal error `as-precedence`.
  `as` binds looser than every one of them (OP-5), so `x as float - y` converts to the type `float - y`.
  It is reported once, over the whole run of operators and `as`, with the fix that gives each `as` the operand before it: `(x as float) - y`.
* **CHK-197** The prelude converts between `float`, `int` and `uint` of one width, and nothing else ([why](why/checking.md#chk-197)).
* **CHK-421** The constructor of a plain vector, `floatN`, `intN` or `uintN`, converts each scalar argument of another of those kinds to its own, as `as` converts it ([why](why/checking.md#chk-421)).
  It is tried only where no candidate matches the arguments as written, and a literal converts by CHK-253 instead.
  A strong vector, `vec3`, `pos3` or `hpos4`, converts nothing, and no width changes: a `half` is no `float` component.
  Every target writes the conversion, so the text never leans on a target's implicit rules.
  Each family also converts between its widths: `half` and `float`, `short` and `int`, `ushort` and `uint` (CHK-381), and `double` and `float`, `long` and `int`, `ulong` and `uint` (CHK-450).
  A `bool` and its vectors convert to `float`, `int` and `uint` of their width as 1 where true and 0 where not; nothing converts to a `bool` but a comparison.
  A float whose truncation the integer holds becomes that integer, truncated toward zero.
  A float out of the integer's range, and a NaN, become a value the language does not specify, and it may differ between targets.
  Between `int` and `uint` the bits stay.
  The interpreter's choice of the unspecified value is saturation at the integer's bounds, and 0 for a NaN.
* **CHK-417** `h.bits` of a `half` is its 16 bits as the low bits of a `uint`, whose high bits are zero, and `half.from_bits(u)` is the `half` the low 16 bits of `u` are.
  The bits travel in a `uint` on every target, since WGSL has no 16-bit integer (EMIT-109), so the arithmetic on them is ordinary `uint` arithmetic.
* **CHK-517** `d.bits` of a `double` is its 64 bits as a `uint2`, the low word first, and `double.from_bits(u)` is the `double` the two words of `u` are.
  No `ulong` stands between, so neither needs `shader_int64`, and every bit comes back as it went, a NaN's payload too.
* **CHK-412** `vec3` and `pos3` convert to `float3`, and `hpos4` to `float4`, with `as`, and back: the value as the other vector of its width, each component kept.
  An `as` names what the numbers become, as the constructor `vec3(..v)` does, and writes nothing on any target.
  One strong vector does not convert to another: `pos3 as vec3` is `no-matching-overload`.
* **CHK-396** `T(x)`, where `T` is a numeric scalar or a plain vector, is `x as T` wherever `as` converts the type of `x` to `T`, and `x` where it is a `T` already ([why](why/checking.md#chk-396)).
  So `float(k)` of an `int` is `k as float`, and `float3(n)` of an `int3` converts each component, by CHK-197 and with its unspecified values.
  Each is a function of `T`'s name beside its constructors (CHK-240), so a literal meets the overload of its own type.
  `float(1)` converts the `int` 1, and `uint(-1)` is `constant-not-representable` as `(-1) as uint` is.
  A literal meets these functions at its default type alone, as it meets `as`: `short(1.5)` and `half(1)` are `no-matching-overload`, since `1.5 as short` and `1 as half` are.
  An integer literal that an integer `T` holds is the exception, as with `as` (CHK-580): it meets the function that takes a `T` alone.
  So `uint(0x8000'0000)` is the `uint` 2147483648, and `int(0x8000'0000)` stays `literal-not-representable`.
  A type `as` does not convert takes no such call: `float(true)` and `int2(v)` of a `float3` are `no-matching-overload`, and a `bool` or a `bool32` converts by `as` alone.

```sgl
let n = normalize p.normal
let key = saturate dot(n, normalize vec3(0.45, 0.8, -0.4))
let lit = p.color * (0.25 + 0.8 * key + 0.25 * fill)
let color = float4(..lit, 1.0)
```

## Vectors

The prelude's vectors are structs of one element type, so `float3` is `x`, `y` and `z` of `float`, and `v.x` is a field.
The **plain vector families** are `float2` to `float4`, `int2` to `int4`, `uint2` to `uint4` and the 16-bit vectors: plain numbers, all of whose arithmetic is componentwise.
`vec3`, `pos3` and `hpos4` keep their own arithmetic, since `pos3 + 0.5` means nothing.

* **CHK-358** Every arithmetic operator, `+`, `-`, `*`, `/` and `%`, takes a plain vector and its element type on either side, and is componentwise ([why](why/checking.md#chk-358)).
  So do `&`, `|`, `^`, `<<` and `>>` for the integer families, so `id.xy % 2` and `mask >> 4` need no construction, and unary `-` for the signed families.
* **CHK-410** A prefix `+` of every number, every plain vector and `vec3` is the value itself, unchanged, so `float2(+h.x, -h.y)` reads as its original.
* **CHK-359** `min`, `max` and `clamp` take every integer vector family as they take the float ones, and `abs` and `sign` take the signed ones.
* **CHK-398** `mix(a, b, t)` of two `float` or `half` vectors takes `t` as one scalar of their element type, or as a vector of their type, one `t` per component.
  Every target's own `mix` or `lerp` takes both, so neither form needs a construction.
* **CHK-406** `min(v, b)`, `max(v, b)` and `clamp(v, low, high)` of any vector take each bound as one scalar of its element type too, which stands for the vector of it.
  `smoothstep(low, high, x)` of a vector takes its two edges as scalars the same way.
  Each is a generic of the prelude over `scalar_of[V]` (CHK-423), whose body is the vector's call with the vector's one-value constructor (CHK-360) around each scalar.
  There is no implicit scalar-to-vector conversion: these functions are the whole of it.
* **CHK-423** `scalar_of[T]` in a type position is the scalar type of a vector or a matrix: `float` of `float3`, `mat3` and `vec3`, `half` of `half4`.
  Of a type parameter it is open, and each instance makes it the scalar of what the parameter stands for.
  Of a type that is no vector or matrix, a scalar or a plain struct, it is `wrong-kind-of-name`.
  A candidate whose signature it leaves no type is no candidate, so `max(1.0, 2.0)` meets the scalar `max` alone.
  It binds nothing, so the argument it types is matched once the others have bound what it names.
* **CHK-360** Every vector of the prelude has a one-value constructor, `float3(x)`, whose every component is `x`; it is a function of the vector's name beside its synthesized constructor (CHK-240).
* **CHK-361** `fwidth(x)` is `abs(ddx(x)) + abs(ddy(x))`, and like `ddx` it is `@stages(.pixel)` and takes derivatives (CHK-282).
* **CHK-362** `<`, `<=`, `>` and `>=` over two plain vectors of one family are componentwise, and give the `bool` vector of their width ([why](why/checking.md#chk-362)).
  A comparison chain over vectors is `type-mismatch`, since CHK-117 makes each of its links a `bool`.
* **CHK-363** `==` and `!=` over two vectors of one type compare the whole value and give one `bool`: `a == b` holds where every component is equal.
  So a `case` over a vector matches it whole (CHK-154).
  `equal(a, b)` and `not_equal(a, b)` are the componentwise comparisons, which give the `bool` vector.
* **CHK-364** `any(m)` and `all(m)` take a `bool` vector, and give whether any of its components is true, or every one.
* **CHK-365** `select(cond, if_true, if_false)` evaluates all three in that order, and gives `if_true` where `cond` holds and `if_false` where it does not ([why](why/checking.md#chk-365)).
  With a `bool` condition both values are of one scalar or vector type; with a `bool` vector both are plain vectors of its width, and it picks per component.
  It is a function like any other, so `cond.select(a, b)` is the same call (CHK-247).
  The condition stands first, where WGSL writes it last.
  A call whose arguments would match with the last one moved to the front is `no-matching-overload`, and its detail says the condition comes first.
  It names the candidate those arguments convert to by the shortest chains: `select(1, 2, c)` is `select(bool, int, int)`.

```sgl sketch
fun shade(uv: float2, id: int3, a: float3, b: float3) -> float3:
    let checker = id.xy % 2                 // int2
    let centred = uv - 0.5                  // float2
    let nearer = a < b                      // bool3, per component
    if a == b => return float3(0.0)         // one bool, for the whole value
    return select(nearer, a, b) * centred.x
```

## Literals

* **CHK-81** A tuple or an object literal where a type `T` is expected converts to `T`: it is a call of `T`'s name whose arguments are its elements ([why](why/checking.md#chk-81)).
  A tuple's elements are positional arguments and an object's are named ones, and a round literal may hold both.
* **CHK-82** A type is expected at an argument, the value of a `return`, a `yield` of a property with `-> T`, a `let` with a type, an assignment and a field's value.
  A tuple or an object literal anywhere else is `unsupported-yet`.
* **CHK-83** Only a literal written where the type is expected converts, and a value of a structural type converts to nothing.
* **CHK-84** The chain of a converted literal is 1 longer than the longest chain of its call, and an element that is itself a literal converts to the parameter of the candidate it meets.
  A candidate one of whose literal elements has no target by CHK-73 does not match.
* **CHK-85** The target of a conversion to `T` returns `T`, or it is the normal error `literal-conversion-result`; a function of `T`'s name that returns another type may still be called by name.
* **CHK-86** A shorthand element and a splat of an object are `unsupported-yet`.

```sgl
struct span2:
    lo: float
    hi: float = 1.0

fun width(s: span2) -> float => s.hi - s.lo

fun f() -> float:
    let s: span2 = (0.25, 0.75)
    return width({lo = 0.5}) + width(s)
```

## Entry points

* **CHK-87** A function that carries `@vertex` or `@pixel` is an **entry point** of that stage; one that carries two stages is the normal error `invalid-entry-point`.
  `@compute`, `@geometry`, `@tessellation_control` and `@tessellation_evaluation` make an entry point too, each of its own stage.
  So do the ray-tracing stages of [CHK-326](#ray-tracing).
* **CHK-88** A vertex or pixel entry point takes at most one parameter without a stage input's attribute, its **stage struct**, which is of a struct type with fields and comes first.
  A `@pixel fun` takes one; a `@vertex fun` may take none, and then draws from no vertex buffer.
* **CHK-89** The stage struct of a `@vertex fun` is of a `@vertex struct`.
* **CHK-271** A parameter marked with a stage input's attribute is a **stage input**: a value the GPU hands the invocation ([why](why/checking.md#chk-271)).
  Each is of one stage and one type, and an entry point takes each at most once, after its stage struct:

| attribute | stage | type |
|---|---|---|
| `@vertex_index`, `@instance_index`, `@first_instance` | vertex | `int` |
| `@is_front_facing` | pixel | `bool` |
| `@sample_index` | pixel | `int` |
| `@sample_mask` | pixel | `uint` |
| `@primitive_id` | pixel, geometry, tessellation control and evaluation | `int` |
| `@domain_location` | tessellation evaluation | `float3` or `float2` (CHK-306) |
| `@thread_id`, `@local_thread_id`, `@workgroup_id` | compute | `int3` |
| `@local_thread_index` | compute | `int` |
| `@subgroup_size`, `@subgroup_invocation_id` | pixel, compute | `int` |
| `@launch_id`, `@launch_size` | every ray-tracing stage (CHK-327) | `int3` |
| `@view_index` | vertex, pixel (CHK-437) | `int` |

  A `@compute fun` takes stage inputs alone.
  `vertex_index` and `instance_index` count from the draw's first vertex and first instance on every target.
* **CHK-273** `@interpolate(kind, sampling)` on a member of the struct the vertex stage returns says how the member crosses to the pixel stage ([why](why/checking.md#chk-273)).
  The kind is `.perspective`, the default, `.linear` or `.flat`; the sampling is `.center`, the default, `.centroid` or `.sample`, and `.flat` takes none.
  An `int` or `uint` member, and a vector of them, crosses only `.flat`, or the entry point is `invalid-entry-point`, and no member that crosses no stage edge carries `@interpolate`.
  A flat member takes the value of the primitive's first vertex.
* **CHK-393** `@per_draw` on a member of the struct a vertex stage returns says the member is the same in every invocation of a draw ([why](why/checking.md#chk-393)).
  It crosses flat, which it implies; `@interpolate` beside it names `.flat` or nothing, and a `@position` member is no `@per_draw` one.
  The vertex stage is held to it: what each `return` gives the member, and the control flow the `return` stands in, are uniform by CHK-283, or it is `non-uniform-per-draw`.
  So the pixel stage reads the member as uniform: an index by it takes no `nonuniform`, and a derivative after a branch on it stands in uniform control flow.
  A geometry or tessellation stage that writes such a member is `invalid-entry-point`, since nothing yet judges what it writes, and a member no stage edge crosses takes no `@per_draw`.
* **CHK-275** `@format(.case)` on a member of a `@vertex struct` names the `sg::vertex_attribute_format` its bytes are, and never a pipeline setting ([why](why/checking.md#chk-275)).
  The format decodes into the member's type, or it is `type-mismatch`: `.rgba8_unorm` into a `float4`, `.rgba8_uint` into a `uint4`.
  A member without one reads the format its type has at full width: `float3` is `vec3f`, `uint` is `u32`.
* **CHK-277** An entry point whose inlined body reaches a `discard` is a `@pixel fun`, or it is `stage-not-allowed` at the `discard` ([why](why/checking.md#chk-277)).
  A path that ends in a `discard` needs no value, as one that ends in `return` does.
* **CHK-564** `@early_depth_test` stands on a `@pixel fun` and takes no argument; anywhere else, or with one, it is `invalid-attribute-arguments` ([why](why/checking.md#chk-564)).
  The depth test, the stencil test and their writes run before the stage, and a pixel that fails either runs none of the stage, its writes through a binding included.
* **CHK-565** A pixel stage with it whose result has a `@depth` or a `@sample_mask` member (CHK-276) is `invalid-entry-point`, since the tests and their writes are decided before the stage runs.
* **CHK-566** A `discard` in such a stage keeps the pixel's depth and stencil, which the tests have written already.
  A pixel stage whose inlined body reaches one warns `early-depth-keeps-discarded` at the `discard`.
  Where that is meant, the entry point says so with `@allow("early-depth-keeps-discarded")` (CHK-576), and is built as before.
* **CHK-567** It needs `early_depth_test` where it changes a result: where the inlined body writes through a binding (CHK-404's writes) or reaches a `discard`.
  Elsewhere it needs no feature, and a target without the attribute may leave it out, since a stage that writes no memory, no depth and never discards is tested early or late with one result.
  sg grants `early_depth_test` on dx12, vulkan and metal on every device, and webgpu on none, so a `wgsl` compile of a stage that needs it is `target-lacks-feature` (EMIT-109).
* **CHK-276** A member of a `@pixel struct` marked `@depth` is the pixel's depth, a `float`, and one marked `@sample_mask` the samples it writes, a `uint` ([why](why/checking.md#chk-276)).
  Neither is a color target, so neither takes a location or a `color_targets` entry, and a struct holds one of each at most.
  `@depth(.greater_equal)` and `@depth(.less_equal)` promise that the written depth only moves that way from the rasterized one.
  A pipeline whose pixel stage writes depth has a `depth_stencil_format` other than `.undefined`, or `invalid-pipeline`.
* **CHK-274** A pixel stage that takes a member interpolated `.sample` runs once per sample, and needs `sample_rate_shading` of a device.
* **CHK-272** `@primitive_id` needs `primitive_index` of a device and `@sample_index` needs `sample_rate_shading`, as a binding member needs its feature (CHK-261).
  The feature is the pixel stage's alone: the geometry and tessellation stages have the primitive's index wherever they have the stage.
  `@subgroup_size` and `@subgroup_invocation_id` need `subgroups` in every stage that takes them.
  `@first_instance`, the draw's first instance that `@instance_index` counts from, needs `first_instance`, which WGSL has no builtin for.
* **CHK-90** A `@vertex fun` returns a struct with at most one field that carries `@position`, and that field is of the type `hpos4`.
* **CHK-581** The `@position` field may carry `@invariant`: every pipeline that computes it by the same code from the same inputs gets the same bits.
  Without it a target may compute one expression differently in two pipelines, a depth prepass's and its color pass's, since each is compiled on its own.
  So a pass that tests depth for equal or nearer against a prepass fails at pixels a rounding apart, and leaves holes.
  On a field without `@position` it is `invalid-entry-point`, and with an argument `invalid-attribute-arguments`.
  It costs what the position is computed from its reordering and its contraction alone (EMIT-310).
* **CHK-419** A field of the struct a `@vertex fun` returns may carry `@layer`, at most one, a `uint`: the layer of a layered render target its primitive draws into.
  The rasterizer reads it, so it takes no location and no `@interpolate`, and a pixel stage that takes the struct reads the layer its primitive went to.
  Each stage whose struct holds one needs `vertex_layer_output`, which WebGPU has on no device, so its WGSL is `target-lacks-feature`.
  A layer past the target's last layers draws nothing.
* **CHK-534** A field of that struct may carry `@viewport_index` likewise, at most one, a `uint`: the viewport its primitive draws into, and the scissor that clips it.
  It takes no location and no `@interpolate`, and a pixel stage that takes the struct reads it as `@layer` is read.
  Each stage whose struct holds one needs `multi_viewport`, which WebGPU has on no device, so its WGSL is `target-lacks-feature`.
  A host sets the viewports with `set_viewports`; an index past the last one set is the API's to define, and SGL does not.
  The struct that reaches the rasterizer carries exactly one, which CHK-307 asks of the pipeline.
* **CHK-571** A field of the struct the last stage before the rasterizer hands it may carry `@clip_distances`, at most one, of type `float[N]` with `N` from 1 to 8 ([why](why/checking.md#chk-571)).
  That struct is what a vertex or a tessellation evaluation stage returns, what a geometry stage appends to its stream, or what a mesh stage writes per vertex.
  The rasterizer reads it, so it takes no location, no `@interpolate` and no `@per_draw` (CHK-393).
  A second such field, another type, `N` outside 1 to 8, or one of those attributes beside it, is `invalid-entry-point`, and the attribute with an argument is `invalid-attribute-arguments`.
  On a struct that reaches no rasterizer it is `invalid-entry-point` too: a vertex stage's input, a control stage's factors, a task stage's payload, and what a mesh stage writes per triangle.
  So is one in what a geometry or tessellation stage takes from the stage before it, which CHK-573 makes no last stage.
  A polyfilled geometry, tessellation or mesh stage that writes one (CHK-524, CHK-525, CHK-527) is `unsupported-yet`: no polyfill carries clip distances yet.
* **CHK-572** Each lane is a distance from one plane: the rasterizer keeps the points of a primitive where every lane, interpolated linearly across it, is 0 or more.
  It cuts the primitive at the lanes' zeros.
  So what it hands the pixel stage, and the depth test, covers the kept part alone.
  A lane that is a NaN or an infinity clips as the target clips it, which SGL does not specify.
* **CHK-573** Only the struct that reaches the rasterizer clips ([why](why/checking.md#chk-573)).
  A stage another stage follows hands on no clip distance, as an ordinary link member or otherwise.
  A pipeline whose vertex stage hands one to a tessellation or a geometry stage, or whose evaluation stage hands one to a geometry stage, is `invalid-pipeline` (CHK-307).
* **CHK-574** A pixel stage that takes the struct reads no `@clip_distances` field: a read of it is `unsupported-yet` there, since WGSL has no such input ([why](why/checking.md#chk-574)).
  A link matched by location leaves the field out of the pixel stage, so the pixel stage needs nothing of it.
  dx12 matches its stages by register, so there the pixel stage declares the lanes, unread, where the stage before it writes them, whichever of CHK-571's stages that is.
* **CHK-575** The stage that writes one needs `clip_distances` ([why](why/checking.md#chk-575)).
  That is a vertex or an evaluation stage whose result holds one, a geometry stage whose stream does, or a mesh stage whose output does.
  sg's dx12 and metal backends grant it on every device, vulkan with `shaderClipDistance`, and webgpu with the feature `clip-distances`, so WGSL writes it where the device has the feature.
* **CHK-437** `@view_index` is which view of a draw of several the invocation renders, from 0, and the pipeline's `view_count` says how many.
  View `i` renders into layer `i` of every target, so a stereo frame is one draw into a two-layer array, and the shader picks each eye's camera by it.
  The count is the host's, so one shader serves one view and two alike: a pipeline of one view reads 0.
  It needs `view_instancing`, which WebGPU has on no device, so its WGSL is `target-lacks-feature`.
* **CHK-515** A pipeline of more than one view whose pixel stage takes no `@view_index` is `pixel-stage-ignores-view`, a warning.
  Intel's dx12 driver may draw nothing for one, so a pixel stage takes the view and multiplies its color by `keep_view(view)`, which costs nothing elsewhere.
  A hand-built pipeline is not a `pipeline` declaration, so nothing reports it.
* **CHK-91** A `@pixel fun` returns a `@pixel struct`, one color value, or nothing (CHK-418).
* **CHK-418** A `@pixel fun` that returns one numeric scalar or plain vector of `float`, `half`, `int` or `uint` writes it as its one color target, named `color`.
  It stands for a `@pixel struct` of that one member, which the compiler declares as `<entry>_target`, or under a name past it where the module has that one.
  The attributes of its result type are the target's settings, as a member's are (CHK-181): `-> @blend(.none) float4`; no other function's result takes an attribute.
  One that returns nothing writes no color target, so its pipeline has none: it writes memory alone, and draws with a depth target or none.
* **CHK-92** An entry point is neither `@builtin` nor `@operator`.
* **CHK-173** `@per_instance` and `@stream(name)` are attributes of a struct field, recorded on the member; `@stream` takes one bare name.
* **CHK-208** `@stages(.pixel)` on a function, builtin or not, names the stages it may be reached from, each an enum case of a stage.
  The cases are `.vertex`, `.tessellation_control`, `.tessellation_evaluation`, `.geometry`, `.pixel` and `.compute`.
  The ray-tracing stages are cases too: `.raygen`, `.miss`, `.closest_hit`, `.any_hit`, `.intersection` and `.callable`.
  A function without it may be reached from every stage, and any other argument is `invalid-attribute-arguments`.
* **CHK-193** An entry point whose inlined body reaches a function whose `@stages` leaves out the entry point's stage is `stage-not-allowed`, at that call.
  It is judged per entry point once everything is inlined, since a function in between says nothing about where it is reached from.
  `sample` without a `level` is `@stages(.pixel)`: its level comes from derivatives, which only a pixel stage has on every target.
* **CHK-93** Breaking one of CHK-88 to CHK-92 is `invalid-entry-point`, and its detail names the rule.
* **CHK-370** Each workgroup size of `@compute(x, y, z)` is an `int` literal, or names an `int` `const`, an option included; each is at least 1, or it is `invalid-attribute-arguments`.
  More than three sizes is `invalid-attribute-arguments` too, and none is CHK-520's.
* **CHK-520** A bare `@compute` states no size, and the compile chooses one from the axes of `@thread_id` its inlined body reads.
  That is 64 where it reads `id.x` alone or no thread id, 8 × 8 where it reads `id.y`, and 4 × 4 × 4 where it reads `id.z` or hands the vector on whole.
  Each is a multiple of 64, which fills a wave of 32 and of 64, and Intel's modes of 8 and 16 lanes.
  Nothing the entry point reaches may read the group it runs in, so no size is observable.
  A barrier, a uniform load, a subgroup or quad operation the inlined body reaches is `invalid-entry-point` at that call.
  So is a `@workgroup` binding it lists, and `@local_thread_id`, `@local_thread_index`, `@workgroup_id`, `@subgroup_size` or `@subgroup_invocation_id` among its inputs.
  The host dispatches it by threads alone, and a thread past the grid sg writes returns before the body; sg refuses a dispatch by groups.
  dx12, vulkan and WebGPU read the grid from the reserved `sg_dispatch_grid`, and metal dispatches exactly the grid's threads ([reserved-bindings.md](../../reserved-bindings.md)).
* **CHK-521** A stated size whose entry point a bare `@compute` could have sized warns `workgroup-wastes-lanes` where it wastes what that one would not.
  Such a size is habit rather than its algorithm's, which a barrier, workgroup memory or an input of CHK-520's would make it, and only then is it judged.
  It wastes lanes below 32 threads but for 1, a serial kernel's, and at a total that is no multiple of 32.
  So does one past WebGPU's 256 threads, or 256, 256 and 64 along the axes.
  And so does a group along more than one axis over a body that reads `id.x` alone, whose rows but the first lie past a grid of one row.
  The detail names the size a bare `@compute` would choose.
* **CHK-371** `@preferred_subgroup_size(n)` on a `@compute` entry point asks for subgroups of `n` invocations where the device runs that size, and promises nothing ([why](why/checking.md#chk-371)).
  The shader is correct at any size, reads the size it got through `@subgroup_size`, and needs no feature.
  `n` is a power of two from 4 to 128, written as an `int` literal or as an `int` `const`.
  Any other `n`, and the attribute on any other function, is `invalid-attribute-arguments`.
* **CHK-435** `@float(.specials)` on a function states the least float guarantee its body needs: `.fast`, `.specials`, `.precise` or `.ieee`, each stricter than the one before.
  It guarantees that level for every operation in its body, and in the functions it inlines that state none stricter, and a function that states none is at `.fast`.
  An operation's guarantee is the strictest of the functions it stands in, the entry point and the compile's floor included.
  How a target keeps a scope's guarantee is the target's own (EMIT-185): it may keep it per operation, or raise the whole entry point.
  SGL's own DXIL and SPIR-V keep it per operation: each operation keeps the strictest of the functions it stands in, the entry point and the floor.
  The HLSL and MSL texts raise the entry point, to the strictest guarantee of every function it inlines, since their compilers take one level for the whole entry point.
  Raising is a quality of implementation, never a change of meaning.
  A compile may ask for a floor, a level every entry point is raised to as if it stated it, which then names no function; one that reaches a stricter level keeps its own.
  What each level lets a target do to a float is EVAL-6's, and what a target keeps is EMIT-185's.
  Any other argument is `invalid-attribute-arguments`.
* **CHK-436** A float compared with itself, `x != x` or `x == x`, in code at `.fast` by its own level (CHK-435) is the warning `nan-test-at-fast`.
  It tests for a NaN, which a target may assume never arises at `.fast` and fold.
  `is_nan` and `is_inf` test the bits on every target, and hold at every level.
* **CHK-267** `@expect(footprint = "slot: access, ...")` on an entry point pins its [footprint](../bindings.md#footprint): each touched slot once, as `read`, `write` or `read write`, in any order.
  A footprint that differs is `unmet-expectation`, whose detail spells the one the code has.
  On a function that is no entry point, or with any other argument, it is `invalid-attribute-arguments`.
* **CHK-403** `@expect(error = "kind")` or `@expect(warning = "kind")` on an entry point, of any stage, takes the diagnostics judged of its inlined body (CHK-402), wherever in the program they stand.
  It takes them as a test's expectation takes those inside the test (CHK-232), and one none of them meets is `unmet-expectation`.
  Such an entry point is judged by them alone and never built, as such a test is never run.
  So a declaration that names one is `invalid-pipeline` at the name: a pipeline's stage, a hit group's shader, a ray-tracing pipeline's `raygen` or `miss`, and a callables table's entry.
  It is still the file's entry point: `describe` lists it apart, as one that expects a diagnostic, so it is never built.
  A compile or a link that names it is refused in those words, never as a name the file does not hold.
  An entry point that is built and means a warning says so with `@allow` (CHK-576), never with `@expect`.
  On a function that is no entry point it is `invalid-attribute-arguments`.
* **CHK-576** `@allow("kind")` on an entry point, of any stage, says that a warning of that kind judged of its inlined body (CHK-402) is intended ([why](why/checking.md#chk-576)).
  Such a warning is reported nowhere, and the entry point is built as it is without the attribute.
  Another entry point the same warning was judged of keeps it, since the allowance is of one entry point's body.
  Each argument names one warning by its kind, exactly as its diagnostic spells it, and several arguments or several `@allow`s name several.
  Only a warning judged of an inlined body can be allowed: `early-depth-keeps-discarded`, `nan-test-at-fast`, `needless-nonuniform`, `unroll-too-long` and `workgroup-wastes-lanes`.
  Every other warning is reported for the whole file, a pipeline or a generic, and belongs to no entry point.
  So an allowance of it, such as `@allow("no-effect")`, is `invalid-attribute-arguments` where it is written, since nothing could ever meet it.
  A warning a test's body reaches as well stays the program's (CHK-402), and no allowance meets it.
  A kind no diagnostic has, an error's kind and a pattern are `invalid-attribute-arguments`, since an error is never intended and a pattern would allow warnings nobody named.
  So are an `@allow` with no argument, a named argument, and an `@allow` on a function that is no entry point.
  An allowed warning is nothing an `@expect` of the entry point meets (CHK-403), which stays a test of diagnostics.
* **CHK-577** An allowance is met where a warning of its kind is judged of its entry point's inlined body in any compile of the file ([why](why/checking.md#chk-577)).
  Where none is, it is `unmet-expectation` at its argument.
  So an allowance whose warning stands in a branch on the target or an option is met in every compile, the ones that leave the branch out and `describe` among them.
  The compiles it is judged across are each target, no target and the four a compile writes for, all with the device of the compile at hand, as a link gives one device to every target it checks for.
  Each is checked with every combination of the values of the options the entry point reaches (CHK-355): both of a `bool`'s, and every case of an enum the program or a module declares.
  An option of a number or of an image format has more values than could be tried, so it stays at the compile's value and is tried at its default too.
  The other compiles are checked only where the compile at hand meets no warning of an allowance, and stop at the first that meets every one.
  It is a diagnostic of that entry point (CHK-402), so a compile of another entry point of the file does not report it.
  An entry point that is never built, or whose own body did not check, has no inlined body judged, and reports none.

## Features

A feature is what a device may lack, so using one makes a shader non-portable on purpose.
[bindings.md](../bindings.md#features) lists the forms each one grants.

* **CHK-258** A `require` names features as `sg::feature` names them, and only those a shader can use:
  `binding_arrays`, `extended_image_formats`, `readwrite_image_formats`, `multisampled_array_textures`, `ray_query` and `raytracing_pipeline`.
  The 16-bit types add `shader_f16` and `shader_int16` (CHK-382), the 64-bit ones `shader_int64` and `shader_f64` (CHK-451), and the subgroup operations `subgroups` (CHK-376).
  Coherent memory adds `device_coherence` (CHK-368), image atomics `image_atomics` (CHK-372), and a pixel stage's strong compare-exchange `helper_lane_query` (EMIT-163).
  A `@layer` field adds `vertex_layer_output` (CHK-419), and `@view_index` adds `view_instancing` (CHK-437).
  A vulkan entry point at `@float(.specials)` or above adds `float_specials`, and at `.ieee` `float_denormals`, which no program needs to name (EMIT-185).
  What `has` asks rather than a `require` needs adds `float_atomic_add` and `shader_execution_reordering` (CHK-426).
  The stages and stage inputs a device may lack add `primitive_index`, `sample_rate_shading`, `geometry_shader` and `tessellation_shader`.
  A write through a binding in a vertex, geometry or tessellation stage adds `vertex_pipeline_stores` (CHK-531).
  A `mut` image of a 16-bit normalized format adds `readwrite_norm16_image_formats` (CHK-201).
  `@early_depth_test` on a pixel stage that writes memory or discards adds `early_depth_test` (CHK-567).
  A `@clip_distances` field of what the last stage before the rasterizer hands it adds `clip_distances` (CHK-575).
  Any other name is the normal error `unknown-feature`, and its detail lists the names.
* **CHK-259** A `require` at file scope grants its features to everything in the file ([why](why/checking.md#chk-259)).
* **CHK-260** A `require` in a binding grants its features to that binding's members.
* **CHK-261** A binding requires what its own `require` lines name and what its members use, and an entry point that lists it needs all of that of a device ([why](why/checking.md#chk-261)).
* **CHK-262** An entry point declares a feature by a `require` of its file, of a binding it lists, or among the lines of its own body ([why](why/checking.md#chk-262)).
  A `require` inside a nested block is `unsupported-yet`.
* **CHK-263** What an entry point needs of a device is what it uses, never what it merely may use ([why](why/checking.md#chk-263)).
  It needs what the bindings it lists require, its stage inputs (CHK-272), a member it takes per sample (CHK-274) and its stage itself (CHK-301, CHK-304, CHK-306, CHK-326).
  It needs what the builtins its inlined body calls need, by CHK-322.
  It is judged once every body is checked, and a use is counted wherever it stands, reached or not, but in a branch CHK-356 removes.
* **CHK-322** A builtin's record may name the features a call of it needs, and an entry point whose inlined body reaches such a call needs them too ([why](why/checking.md#chk-322)).
  It declares them as any other, by CHK-262, and one it does not is `feature-not-declared` with a note at the call.
  So a body's `require` that such a call needs is used, which CHK-265 judges once every entry point is flattened.
  The prelude's `trace` is how a program reaches one: its steps need `ray_query`.
* **CHK-264** A feature an entry point needs and does not declare is the normal error `feature-not-declared` at its name, with a note at each listed binding that needs it.
* **CHK-426** A compile writes for one target and one device, and an inlined body reads them as constants: `target_api`, `target_language` and `has(.f)`.
  `target_api` is a `graphics_api`, `.none`, `.dx12`, `.vulkan`, `.metal` or `.webgpu`, and `target_language` a `shading_language`, `.sgl`, `.hlsl`, `.wgsl` or `.msl`.
  `has(.f)` is whether the device has feature `f`, named as a `require` names it, and its feature is a constant once inlined or the call is `invalid-constant-argument`.
  A test is written for no target and runs on no device: `.none`, `.sgl`, and `has` false for every feature.
  A const is one value for every compile, so one whose value reads any of the three is `invalid-constant-argument`; a function that returns it is inlined where it is called.
  A branch whose condition is `has(.f)`, or an `and` of it, is granted `f` where the device has it, so a call there that needs `f` needs no `require`; a use outside that branch still does.
  So `const if has(.subgroups):` (CHK-425) keeps a fast branch on a device with the feature and the other one where it lacks it, and neither is an error.
* **CHK-427** A function's body may be a target's own text: a run of tagged strings (STR-46), one per language, `"hlsl`, `"wgsl` or `"msl`.
  The run stands as the whole body, or as the whole branch of a `const if` that is the whole body, at any depth of such chains; anywhere else it is `invalid-target-text`.
  A compile writes the alternative in its own language where the call stands, and one with no alternative in it is `invalid-target-text` at the entry point; a test runs none.
  `$name` is the parameter of that name, as the argument written, and `$result` a local of the result type the text assigns, which is the call's value.
  A function with a result has `$result` in every alternative and none without one, and no parameter is named `result`.
  `$name.member`, a run of fused `.symbol` pairs (STR-25), is the target's member of the argument, which a target writes as a primary.
  The text is not checked, so a call of such a function is what its declaration says (CHK-431); what GPU memory it touches is what its parameters' marks say, and the footprint reads them.
  A description writes for no target, so it reads such a body as any of its alternatives, whose footprint is the same.
  A text inside a branch a `has(.f)` granted (CHK-426) uses `f`: the entry point's features name it, and a compile reads what it needs from them, a shader model among it.
* **CHK-431** A function whose body is a target's text declares what its text does, since the check reads nothing of the text.
  `@pure` makes a call of it a value of no effect, as uniform as its arguments; without it, a call has an effect and gives a value that may differ between invocations.
  `@barrier`, `@subgroup` and `@derivatives` say that its text waits for the workgroup, exchanges values in the subgroup, or takes derivatives across a quad of pixels.
  Each makes the call need the uniform control flow a builtin of its kind does (CHK-282, CHK-377), and what a `@subgroup` call gives is unproven as a builtin's is.
  What it writes through a `mut` parameter is what the call gives.
  On a function whose body is SGL, each of the three is `unsupported-yet`, and a `@barrier` function that is `@pure` is `invalid-attribute-arguments`, since a barrier is an effect.
* **CHK-432** A struct whose body is a `const if` chain (AST-160) is a **text type**, which each compile spells as the first branch whose condition holds.
  A branch of members is its SGL branch, which a text type has at most one of, or the second is `invalid-target-text`: its fields are one list for every target.
  Any other branch spells the type in a target's text, a tagged string per language, which holds no placeholder and reads as one line.
  The check judges the type by its SGL branch alone, as a struct of those fields; without one it is opaque, with no field and no constructor.
  A condition reads `target_api`, `target_language` and `has(.f)`, joined by `and`, `or` and `not`, and anything else is `unsupported-yet`.
  A compile that spells it in its target's text writes that text wherever the type stands, declares no struct for it, and hands it to a text body as is.
  There a field read or a construction of it is `invalid-target-text`, since its fields are its SGL branch's alone, and so is a compile that takes no branch or one with no spelling in its language.
  A text type is a value of function bodies alone (CHK-397), so no binding, buffer or stage edge holds it, whatever branch a compile takes.
  A test runs on no target, so it takes the SGL branch, and one that takes another is `invalid-target-text`.
* **CHK-522** `@target_layout` on a struct whose body is a `const if` chain lays its fields out per target ([why](why/checking.md#chk-522)).
  Each branch declares the same fields, in the order that target's memory holds them.
  It exists for the records a GPU API reads, whose order differs between APIs, so only a module SGL ships declares one (CHK-523); elsewhere it is `unsupported-yet`.
  A branch that is a target's text, or one whose fields differ from the first branch's in a name or a type, is `invalid-target-text`.
  `@target_layout` on a generic struct, or on a body that is no chain, is `invalid-attribute-arguments`.
  The check judges the struct by its first branch: its fields, their defaults and its constructor's parameters are that branch's for every compile.
  A compile writes the struct of the branch its target takes wherever the struct stands, so EMIT-110 places that branch's order, and a field is the same field in every branch.
  A construction is written in that order too, and one with two arguments that have an effect is `unsupported-yet`, since the order would tell.
  A compile for a target that no branch names reports the first use of the struct as `invalid-target-text`; a description and a test write for no target and take the first branch.
  It stands as a buffer's element and as a value of a body, and in nothing else: a struct field, an array element, a constant block member, a stage edge or a payload holding one is `unsupported-yet`.
  No host code mirrors it, so a program's C++ side stays the same on every backend: the host sizes a buffer of one through sg, which knows each backend's stride.
* **CHK-526** In a branch of a `@target_layout` struct, `@bits(n)` places a `uint` field in the next `n` bits of a 32-bit word, and `@absent` declares a field the target's record lacks.
  A run of `@bits` fields shares a word, lowest bits first, and a field that would cross its top starts the next word; any other field ends the run.
  A construction packs each field into its bits, masked to them, and drops an absent one, whose argument may then have no effect.
  A read or a write of a packed or an absent field alone is `unsupported-yet` on a compile that takes such a branch, so a shader builds the record whole.
  `@bits` takes 1 to 32, and either attribute outside a branch of a `@target_layout` struct, or `@bits` on a field that is no `uint`, is `invalid-attribute-arguments`.
* **CHK-428** A tagged string at file scope (AST-159) is that file's preamble in its language.
  It is written once ahead of an entry point that writes a body in a target's text from that file in that language.
  Its language is one a target writes, or it is `invalid-target-text`, and so is a placeholder in it, since it belongs to no call; `$$` is a dollar.
* **CHK-529** A preamble in a branch of a file-scope `const if` chain (AST-161) is written only by a compile that takes that branch, which its condition decides as CHK-426 does.
  A branch holds where the chain's condition holds, no earlier branch held, and its own condition does, so a chain nests.
  A branch that holds anything but preambles and such chains is `invalid-target-text`.

```sgl
const if target_api == .vulkan:
    "hlsl
        float only_vulkan(float x);
    "
else if has(.subgroups):
    "hlsl
        float with_subgroups(float x);
    "
```
* **CHK-265** A `require` in a body that is not the declaration an entry point needs is the warning `unused-require`, and so is a second `require` of a feature in one body.
  A `require` in a test's body or a helper's is used where a call that body reaches, inlined, needs the feature (CHK-322).
  A `require` of a file or of a binding is never unused: each declares an intent, whether anything uses the feature or not ([why](why/checking.md#chk-265)).

```sgl
require extended_image_formats

binding post:
    dst: out image_2d[.r8_unorm]
```

A `require` in a test's body that nothing in it uses is `unused-require`, and a name that is none is `unknown-feature`.

```sgl
@expect(warning = "unused-require") test:
    require ray_query
    1 == 1

@expect(error = "unknown-feature") test:
    require raytracing
    1 == 1
```

## Pipelines

[pipelines](../pipelines.md) is the model; these are its rules.

* **CHK-174** A `pipeline` declares a symbol of the module scope, named `pipeline` where it has no name of its own; it shares that scope with the file's functions (CHK-12).
* **CHK-175** Its stages are the settings `vertex` and `pixel`, each the name of one entry point of that stage; in the short form each entry point takes the stage its attribute names.
  A short form's settings block names no stage.
  A pipeline has one vertex stage and at most one pixel stage, and a compute entry point is in none.
* **CHK-176** Every other setting assigns one field of the prelude's `raster_pipeline_description`, and the settings apply in source order, each over the ones before it.
* **CHK-177** The left side of a setting is a path of field names; its first name, where it is no field of the description, stands for the one field of that name below it.
  A name that is no field anywhere, or two, is `invalid-pipeline`, and the detail names both paths.
* **CHK-178** A value is `true` or `false` for a `bool`, a number literal for an `int` or a `float`, and a case for an enum (CHK-152).
  A paren literal writes a struct whole and names each of its fields once, or it is `missing-field`, `unknown-field` or `duplicate-field`.
  An `int` is held to the range sg keeps its field in: a stencil mask is 0 to 255, `sample_count` a power of two from 1 to 64, and `patch_control_points` 0 to 32.
* **CHK-179** Under `color_targets` stands one entry per member of the pixel stage's `@pixel struct`; a setting whose path names no member there is one per member.
  A pixel stage that returns one color value has the one entry `color`, and one that returns nothing has none (CHK-418).
* **CHK-180** `.host` stands only for a target's `format`, the `depth_stencil_format` and the `sample_count`, and `.none` only for a target's `blend`.
* **CHK-181** An attribute of a `@vertex` or `@pixel` entry point, of a `@vertex struct` or of a `@pixel struct` is a setting when its name alone is one field.
  A geometry or tessellation entry point takes no setting yet, and one there is `unsupported-yet`.
  On a member of a `@pixel struct` it is one of that target's fields.
  Such an attribute takes one value.
  One whose name is two fields is `invalid-pipeline`, and the detail names both and says to set it in the pipeline, since an attribute has no path.
* **CHK-182** A pipeline's settings apply in this order: the attributes of its vertex input, then of its `@pixel struct` and its members.
  Then the attributes of its vertex stage and of its pixel stage, in that order, then its own.
  Two sources of one step that set one field differently are `invalid-pipeline`, unless the pipeline sets that field itself.
  A part and a field inside it count as one field here, so `blend = .none` meets every field of another source's blend, and the pipeline's own `blend = .none` settles them.
* **CHK-183** What a stage returns has the members the next stage takes: as many, with the same names and types, in the same order, and `@position` on the same one.
  CHK-307 says what each stage between the vertex and the pixel stage takes and returns.
* **CHK-308** A pipeline with a geometry stage whose pixel stage takes `@primitive_id` is `invalid-pipeline`.
  D3D and vulkan hand the pixel stage the id only where the geometry stage writes it, which an SGL geometry stage cannot yet.
  The geometry stage takes `@primitive_id` itself and passes it on as an `@interpolate(.flat)` int member of what it appends.
* **CHK-184** Its stages' binding lists, `@inline` bindings left out, name the same binding at every position they share.
  The longest is the pipeline's layout, and the stages list one `@inline` binding at most.
* **CHK-185** Every target has a format at the end: a case other than `.undefined`, or `.host`.
* **CHK-186** `@compute` on a pipeline is `unsupported-yet`; `@raytracing` is [CHK-331](#ray-tracing).
* **CHK-187** Breaking one of CHK-175 to CHK-185 is `invalid-pipeline`, unless a rule names another kind, and its detail says what broke.

## Arrays

`T[N]` is N values of `T`, a value like a struct: copied where it is passed or assigned, and read and written by element.

* **CHK-285** A square group applied to a complete type in a type position makes an array of it: `float[5]`, `polygon[3]`, `texture_2d[float4][64]`.
  Every length is an `int` literal or an `int` `const`, at least 1, or `invalid-constant-argument`.
  An array of arrays is one group, outermost first, `float[3, 5]` for three arrays of five; two groups in a row are `wrong-kind-of-name` ([why](why/checking.md#chk-285)).
* **CHK-286** `T[]`, a group with no length, is an array whose length the host binds, which only a binding member may be; anywhere else it is `wrong-kind-of-name`.
* **CHK-287** `xs[i]` is an element of an array, and `xs[i, j]` is `xs[i][j]`: one index per dimension, at most as many as the array has.
  An index is an `int` or a `uint`, into an array, a binding array and a buffer alike, since every target indexes by either; any other type is `type-mismatch`.
* **CHK-309** An index that is an `int` or `uint` literal, or names an `int` or `uint` `const`, lies in `0 ..< N` for its dimension's length `N`, or it is `invalid-constant-argument`.
  So does an index that any expression of constants folds to, `xs[1 + 2]` or `xs[uint(3)]`, judged where the tree is folded (CHK-311), since WGSL refuses one past the end when it creates the shader.
  An index computed at run time is not judged here.
* **CHK-395** `v[i]` is lane `i` of a vector, a `@swizzle` struct whose fields share one type, of that type: one `int` index, judged as CHK-309 judges one against the lane count.
  A lane of a mutable vector is a place, which an assignment writes, and past the last lane at run time is EVAL-90's program error, as past an array's last element is.
  Every target subscripts its vectors as it does its arrays, so the text is `v[i]` on each.
* **CHK-538** An index into a local array that is no constant and is built of no loop counter states how the array is held, on the array's `let` ([why](why/checking.md#chk-538)).
  An index is **stated** where it is built only of literals, `const`s, `@option`s, the counters of `for` loops and the locals built of those, through operators and pure builtins that take an argument.
  A local is built so where every value it is given is, its declaration's and every assignment's, a part's index included, and where no branch around an assignment tests anything else.
  A `let` is its value where it stands, so a branch around it leaves it as stated as its value.
  Anything else is data: a binding member, a buffer element, a stage input, a texture read, the result of an impure builtin or of one of no argument, and a local given any of those.
  It is judged on the tree each entry point and each test inlines, so a helper's parameter is whatever its call passes: a loop counter in one call, data in another.
  A local array is a `let` or a `let mut` of an array type, an inlined parameter's included, indexed through members and elements down from it; a lane of a vector is not.
  A `let` of an array of literals nothing writes is constant data (EMIT-230), and any index reads it at no cost per invocation.
  An index of data into any other local array whose let states nothing is `indexing-not-stated`, at the index, naming the array and offering both statements.
  `@indexed(.memory)` keeps the array, which a target may hold in scratch memory: what every local array was before the rule.
  `@indexed(.select)` holds a local per element instead, an index choosing among them (LEGAL-72), so no target holds an array.
  It takes a one-dimensional array of at most 8 elements, each a scalar, a vector, a matrix, an enum, or a struct of those; any other is `invalid-attribute-arguments`, which names the bound.
  A copy of an annotated array, a parameter bound to one included, is held as that array is.
  Any other argument is `invalid-attribute-arguments`, and `@indexed` on a let of no array `wrong-kind-of-name`.
  A place of a `.select` array handed to a builtin's `mut` parameter is `unsupported-yet`, since its element is a choice and no place; no builtin takes one yet.
* **CHK-288** `xs.length` is an array's length, an `int` constant, and the one member an array has; it is never assigned.
* **CHK-460** `values.length` of a buffer is how many elements the bound buffer holds, and of a `bytes` how many bytes, a `uint` the host decides.
  It names the buffer without reading an element, as a subscript does, and is never assigned.
  Of an element of a binding array it is that element's, whose index is an index like any other (CHK-300); a binding array's own `length` is CHK-288's, or CHK-491's.
* **CHK-289** `T[N].filled(v)` is an array of `T[N]` whose every element is `v`, which converts to `T` as an argument does.
  Where `T` is an array itself, `v` may instead be its innermost element, which then stands in every scalar: `float[4, 4].filled(0.0)`.
* **CHK-290** A square literal converts to the array type expected where it stands, with exactly as many elements, each converting to the element type.
  Where no array is expected it is an array of its first element's type, and every other element converts to that.
  It holds at least one element, and no name and no splat.
* **CHK-513** `==` and `!=` of two arrays of one type are the language's own, each giving a `bool`, where the innermost element has a `==`, an enum's included (CHK-149).
  Any other array is `no-matching-overload`.
  A program's own `@operator("==")` over the type takes precedence.
* **CHK-291** An array stands in GPU memory at its natural stride (EMIT-110): in a buffer's element, at any depth of its structs, and in a constant block.
  In a constant block every element must stride by whole 16-byte rows, at any depth, since a runtime index into a shorter one needs component arithmetic.
  A `float3`, a 4-vector, a `mat3`, a `mat4` and every struct do; a scalar, a 2-vector or a 16-bit vector shorter than a row is `unsupported-yet`, and the detail names it.
  `@padding(.every_element)` on a block member that is such an array starts each element on a row instead (CHK-369).
  A buffer's element is never an array itself, which is `unsupported-yet`: a struct holding the array is the element.
  An array in a struct that crosses a stage edge is `unsupported-yet`, and the detail names the path down to it, but where CHK-422 lets one carry it.
  A tessellation factor is an array by design (CHK-305), and workgroup memory has no host side, so neither counts.
* **CHK-422** A member of a vertex input or a stage link may be a matrix, or a one-dimensional array of a value that crosses an edge itself ([why](why/checking.md#chk-422)).
  A stage link is every struct one shading stage hands the next: a vertex or an evaluation stage's result, a pixel stage's parameter, a control point, a factors struct and a stream's vertex.
  It crosses a location per column or per element (EMIT-174), and an `@interpolate` on the member applies to every one.
  An array of integers is `@interpolate(.flat)`, as an integer is (CHK-273).
  A vertex input reads it an attribute per column or element, and an array's `@format` states each element's (CHK-275).
  A pixel output takes neither: its locations are render targets.
* **CHK-299** A binding member `T[N]` of a texture, an image or a buffer is a **binding array**, which needs `binding_arrays`.
  Its `N` is at least 2, or it is `invalid-constant-argument`: one resource is a plain member.
  It is read by element alone, `name[i]`, and naming it whole is `wrong-kind-of-name`; an element is the resource, which only a builtin takes.
  `T[]` is an unbounded one (CHK-490); one of more than one dimension is `unsupported-yet`.
  An array of samplers is a binding array like the others, and an unbounded one is `unsupported-yet`, since sg sizes none per group.
  An array whose innermost element is a value is no binding array, whatever its dimensions: CHK-291 is what judges it.
  An access word stands before it and qualifies its element: `out image_2d[.rgba8_unorm][4]`.
* **CHK-490** A binding member `T[]` of a texture, an image, a buffer or `bytes` is an **unbounded binding array**, whose length each binding group decides.
  It needs `binding_arrays` and `unbounded_binding_arrays`, and is its binding's last member, or it is `member-not-allowed-here`: both APIs size only a group's last binding.
  An index into it is judged as one into any binding array (CHK-300).
* **CHK-491** `xs.length` of an unbounded binding array is an `int`: how many views its group binds, or a staging group's capacity, a vacant element among them.
  sg writes it at each dispatch or draw from the groups bound, so no binding holds it and the host never sets it; [reserved-bindings.md](../../reserved-bindings.md) has where.
  dx12 and vulkan read it from the reserved `sg_array_lengths`, at the array's position among the entry point's unbounded arrays, and metal from the array's table.
  A pipeline binds at most 16 unbounded arrays, one to a group.
* **CHK-300** An index into a binding array that the uniformity pass proves the same in every invocation needs no mark ([why](why/checking.md#chk-300)).
  Any other is marked `uniform i` or `nonuniform i`.
  Unmarked, an index the pass proves varying (CHK-399) is `non-uniform-index`, and one it proves neither way is `unproven-index`, whose detail offers both marks.
  A varying index is marked `nonuniform` even where the pass proves it varying, since the mark is what keeps its cost in the source.
  Either mark is its argument unchanged.
  A `nonuniform` mark on an index the pass proves uniform wherever the program reaches it is the warning `needless-nonuniform` (CHK-401).
  The warning names a mark of the program's own file alone: a mark of a module or the prelude serves callers this program is not.
  A mark stands only as the whole index into a binding array, `textures[nonuniform i]`; anywhere else, a `let` or an index into a value array included, it is `wrong-kind-of-name`.
  Neither is a keyword: each is a function of the prelude, written as a call without parentheses, which a program's own name of that spelling shadows.
* **CHK-561** An integer atomic's update at a `nonuniform` index into a binding array is written around the driver ([why](why/checking.md#chk-561)).
  It is so where `has(.nonuniform_atomic_workaround)` holds, which only a device whose driver needs it has.
  The updates are `add`, `subtract`, `min`, `max`, `bit_and`, `bit_or` and `bit_xor`.
  Intel's and AMD's drivers combine such an atomic's invocations before they part them by element.
  So the flattener writes it as functions of the prelude's, and the entry point consults the feature wherever it holds one, granted or not.
  In a compute stage with `subgroups`, one invocation updates each element its subgroup picked, alone, by what that element's invocations combine to.
  Elsewhere each invocation retries its own compare-exchange until no other update came between its read and its write, which AMD's driver gets right and Intel's now and then does not.
  On vulkan the first needs `quad_control` too, whose extensions let the text state maximal reconvergence (EMIT-279).
  Each invocation gets the value before its own update, as the atomic gives it: so the first form stands for `add` and `subtract`, and for the rest only where nothing reads that value.
  A pixel stage keeps its atomic, since its helper invocations would never leave such a loop.
  An entry point that holds none of these atomics is the same text whatever the feature says.
* **CHK-399** An index the pass does not prove uniform is **proven varying** where it comes from what the stage is handed (CHK-283), or from what a trace or a callable writes back.
  It may come so through values, or through a `let mut` assigned under control flow that tests such a value.
  A `let` is its value where it stands, so control flow it stands in leaves it as uniform as its value: an early `return` before `maps[draw.slot]` needs no mark.
  Every other value CHK-283 counts non-uniform is **unproven**: a read of a `mut` buffer, a `mut` image or workgroup memory, and the result of an atomic.
  So is what a subgroup agrees on, whatever it was given: a vote, a reduction and a broadcast, such as `subgroup_broadcast_first(id.x)`.
  A scan, a shuffle and a quad operation give each invocation its own, and are as varying as what they were given.
* **CHK-400** `uniform i` is the author's word that `i` is the same in every invocation where the pass cannot prove it, and every target writes it as the plain index (EMIT-121).
  On an index the pass proves varying it is `uniform-index-varies`.
  On one the pass proves uniform it costs nothing, and is no warning.
* **CHK-401** An access in a function is judged over the copies of it each entry point inlined, one per call that reaches it, and each copy by what its call passes ([why](why/checking.md#chk-401)).
  So an index a function derives from its parameter needs no mark where every call reaching it passes a value the pass proves uniform.
  An unmarked access that some copies reach uniform and others not is `mixed-index`, at the index.
  Its notes name one call of each kind, where the paths of the two copies part, and what made the other value differ.
  Its detail offers two fixes: split the function in two, one of which marks the index `nonuniform`, or mark it `nonuniform` and pay for the mark on the uniform calls too.
  A `nonuniform` mark settles it, and is needless only where every copy in every entry point of the program is uniform.
  A `uniform` mark there is `uniform-index-varies` where a copy is proven varying.
  The index of an element a resource parameter stands for is the one its caller wrote, and is judged there.
* **CHK-402** Every diagnostic judged of an entry point's inlined body belongs to the entry points it was judged of ([why](why/checking.md#chk-402)).
  Those are the uniformity pass's and the flattener's: a builtin or a write the stage refuses (CHK-193, CHK-404), and a `discard` outside a pixel stage.
  So are a quad operation in a compute stage of the wrong shape, an unrolled loop, an effectful `assert`, and a feature the body needs undeclared.
  One judged of a test's body as well stays the program's.
  A compile of one entry point reports the program's diagnostics and its own, and never another entry point's: a vertex stage never answers for a helper only a pixel stage calls.
  A check of the whole file, `sgl test` and the language server among them, reports every entry point's, each once.
  A function no entry point of the program reaches is not judged, since an index it derives from a parameter is its callers' to prove.

## Workgroup memory

* **CHK-292** A `@workgroup` binding's members are values its workgroup shares; a resource or a sampler block in one is `wrong-kind-of-name`.
  An array stands in one, since workgroup memory has no host layout, and a member of one is a place a shader assigns.
  `@inline` or `@no_padding` together with `@workgroup` is `invalid-attribute-arguments`.
* **CHK-293** A `@workgroup` binding whose members take more than 16384 bytes, laid out as WGSL lays out workgroup variables, is `invalid-attribute-arguments`.
* **CHK-294** An entry point listing a `@workgroup` binding is a compute, a task or a mesh stage, and all it lists fits the same 16384 bytes, or it is `invalid-entry-point`.
* **CHK-295** A test uses a `@workgroup` binding, and calls a function listing one, without listing it: the run holds its own.

## Atomics

* **CHK-296** `atomic[T]` is an atomic of `uint`, `int`, `float`, `ulong` or `long`, and of any other `T` `wrong-kind-of-name`.
  A 64-bit one needs `shader_int64_atomics` beside `shader_int64`, but a ulong's `min` and `max` (CHK-511).
* **CHK-510** A 64-bit atomic in workgroup memory needs `shader_shared_int64_atomics` beside `shader_int64_atomics`, since a device that has a buffer's may lack those.
* **CHK-511** `atomic[ulong]` itself, and its `min` and `max`, need `shader_int64_min_max_atomics`, which `shader_int64_atomics` grants too.
  It is the one 64-bit atomic Metal has, in a buffer alone; every other 64-bit atomic operation needs `shader_int64_atomics`.
  It is the element of a `mut buffer` or a member of a `@workgroup` binding, arrays of them included; in a read-only buffer or a constant block it is `wrong-kind-of-name`.
  Its builtins take the stages every atomic's take (CHK-531).
* **CHK-404** A traversal's decision writes no memory through a binding ([why](why/checking.md#chk-404)).
  Each such write it reaches is `stage-not-allowed`, whose detail says how often the decision runs.
  A write is an atomic, an image store, a `mut bytes` store, and an assignment to an element of a `mut buffer` or to a part of one, through a binding or a resource parameter.
  So is an assignment to a member of a `@workgroup` binding or to a part of one, since the group's other invocations see it as they see a buffer.
  The payload, the decision's result and its locals it writes freely, since they are how it answers.
  A decision is an `@any_hit` or an `@intersection` entry point, and a function an inline trace calls as one: a parameter that takes a candidate or a box makes it so, in any stage.
  The other ray-tracing stages take every atomic of a `mut buffer` and of an `@atomic` image; none of them lists workgroup memory (CHK-294).
* **CHK-531** A write through a binding in a vertex, geometry or tessellation stage needs `vertex_pipeline_stores`, as a call that needs a feature does (CHK-322) ([why](why/checking.md#chk-531)).
  A write is CHK-404's: an atomic of a `mut buffer` or of an `@atomic` image, `load()` among them, an image store, a `mut bytes` store, and an assignment to an element of a `mut buffer`.
  It needs it wherever an entry point of those stages reaches it, through a function or a resource parameter too, and a branch that `has(.vertex_pipeline_stores)` takes declares it (CHK-426).
  Every other stage takes such a write with no feature, and a local is no binding.
  D3D12 and Metal grant it on every device, Vulkan with `vertexPipelineStoresAndAtomics`, and WebGPU on none, so `wgsl` refuses such a vertex stage (EMIT-109).
  A polyfilled geometry or tessellation stage runs as a compute or a mesh entry point, which writes storage on every device, so that form needs none of it (CHK-525, CHK-527).
* **CHK-297** An expression of an atomic's type stands only as a builtin's argument or a `mut` parameter's; anywhere else, and as the place of an assignment, it is `wrong-kind-of-name`.
  A `mut` parameter of an atomic's type is the caller's atomic, so a function updates it by its methods as the caller would.
  A local, a parameter or a field of an atomic's type is `wrong-kind-of-name` as well.
* **CHK-372** `@atomic` on a `mut` image member of the format `.r32_uint` or `.r32_sint` makes each of its texels an atomic of `uint` or `int` ([why](why/checking.md#chk-372)).
  On any other member it is `wrong-kind-of-name`, and it needs `image_atomics`, a form CHK-201 judges.
  It is part of the member's type, which a resource parameter never names, so no function of the program takes such an image.
* **CHK-373** `img[xy]` of an `@atomic` member is its texel's atomic, which stands only as a builtin's argument by CHK-297: `img[xy].max(v)`.
  The buffer atomics' methods are its methods, `load()` and `store(v)` among them, and they take the stages CHK-296 gives every atomic's.
  The image's own `load` and `store` are `wrong-kind-of-name` on it, and `size` and the image's other methods take it as they take any image.

```sgl sketch
require image_atomics

binding prepare:
    @atomic depth: mut image_2d[.r32_uint]

@compute(8, 8) fun reduce_depth(@thread_id id: int3){prepare, inputs}:
    let d = inputs.depth.load(id.xy, 0)
    prepare.depth[id.xy / 2].max(d.bits)
```

## Uniformity

A barrier waits for every thread of its workgroup, and a derivative compares a pixel with the other three of its quad.
So each stands where every invocation of its group arrives together, which the check pass judges once every call is inlined.
It judges the tree an emitter prints, and must be sound for every target: what it accepts reaches each call in uniform control flow.
Its rules start from WGSL's, but refusing all that Tint refuses is no goal; where Tint refuses a sound program, the WGSL text silences it (EMIT-103).
Tint's verdict on a barrier cannot be silenced, so a barrier keeps WGSL's rules where SGL's own are finer (CHK-284).

* **CHK-282** A barrier, and a builtin that takes derivatives implicitly, in **non-uniform control flow** is `non-uniform-control-flow`, at the call.
  A note names the branch or the exit that made the flow so, and what the branch tested.
  In a candidate loop's body the note names the program's `for c in q.candidates`, and says each invocation meets its own candidates (CHK-555).
  In a trace's decision it names the program's `world.trace` call that runs the decision; neither names the prelude's own loop.
  A branch of the prelude is no line of the program, so the note names the program's call that reached it instead.
  `sample` without a `level` or gradients, `sample_compare` without a `level`, `ddx`, `ddy`, their `_coarse` and `_fine` forms and `fwidth` take derivatives.
  A subgroup operation (CHK-377) and `workgroup_uniform_load` (CHK-374) stand where a barrier does.
* **CHK-283** A value is **non-uniform** where it comes from what the stage is handed, from a `mut` buffer or a `mut` image,
  from a non-uniform value, or from a local set anywhere in non-uniform control flow.
  What a stage is handed is each of its parameters but `@workgroup_id`, `@launch_size` and `@first_instance`, which are the same in every invocation.
  Nor is a `@per_draw` member of the pixel stage's struct (CHK-393).
  So a `@per_draw` member may come from `@first_instance`, which is how one draw of an indirect batch keeps its row uniform.
  A field of a `let` that holds a construction made in uniform control flow is as uniform as the value it was built from, whatever the struct's other fields are.
  Among them are the stage struct, every other stage input, a tessellation stage's factors, and a ray-tracing stage's payload, ray, hit, candidate and box (CHK-326).
  A local a trace writes as its payload, or a callable as its parameter, is non-uniform throughout, as one set in non-uniform control flow is.
  The shaders the call ran read what their own invocations are handed.
  A ray query, raytracing.sgl's `trace` in any stage, finds what its ray and the decisions on its candidates make of it.
  So one ray that every invocation traces and decides alike hits the same instance in each of them, and any other hit is non-uniform.
  A `mut` buffer or image is so whether it is named directly or as an element of a binding array.
  Every read of workgroup memory is non-uniform, whatever was stored to it, but one through `workgroup_uniform_load` (CHK-374).
  So is the result of every atomic and of every subgroup operation (CHK-377), a compare-exchange's `old` and `exchanged` included.
  Every other value is uniform: a literal, a `const`, a member of a constant block, and an element of a read-only buffer at a uniform index.
* **CHK-284** Control flow is non-uniform inside an `if`, a `case` or a loop whose condition is non-uniform, and the right side of an `and` or an `or` whose left side is.
  It is non-uniform in a candidate loop's body (CHK-555) and in a trace's decision, whatever the ray, since each invocation meets its own candidates ([why](why/checking.md#chk-284)).
  A decision is CHK-404's, and what it returns keeps its own uniformity: a barrier after the trace is judged by the ray and by the values the trace was handed.
  It stays so after an `if` or a `case` one of whose sides leaves in non-uniform control flow, and for the rest of the entry point after such a `return`.
  A loop some invocations leave early, by a `break`, a `continue` or a `return` in non-uniform control flow, is non-uniform throughout.
  A `while` condition is tested again before every iteration, so such a loop's condition runs in non-uniform control flow too.
  After a loop whose early exits are only `break` and `continue`, control flow is as uniform as it was before the loop ([why](why/checking.md#chk-284)).
  An inlined function's early `return` leaves the block it became, so the rest of that block is non-uniform, and what follows it is as uniform as what came before it.
  A barrier and `workgroup_uniform_load` keep WGSL's rule instead.
  For them, control flow is non-uniform after a loop or a block some invocations leave early, and after a loop whose condition is non-uniform.
  A `discard` changes nothing, as in WGSL, where the pixel goes on as a helper of its quad.
* **CHK-374** `workgroup_uniform_load(m)` waits at a workgroup barrier, then reads `m`, and its result is uniform ([why](why/checking.md#chk-374)).
  `m` is a member of a `@workgroup` binding, or a field of one at any depth; an index on the way is `unsupported-yet`, and an atomic or anything else is `wrong-kind-of-name`.
  A component of a vector on the way is `unsupported-yet` too, since WGSL takes no pointer to one.
  Its value is of a builtin type, as each argument of `select` is, until SGL has generics.
  It is a barrier, so it stands only in uniform control flow (CHK-282), and it is `@stages(.compute)`.

```sgl sketch
@workgroup binding spd:
    finished: uint

@compute(256) fun downsample(@local_thread_index li: int){work, spd}:
    if li == 0:
        spd.finished = work.counter[0].add(1u)
    if workgroup_uniform_load(spd.finished) == work.groups - 1u:
        workgroup_barrier()        // uniform control flow: the load's result is uniform
```

A closest hit indexes by the instance it hit, which differs between the invocations of one wave, so the index is marked (CHK-283, CHK-300):

```sgl
require raytracing_pipeline
require binding_arrays

binding scene:
    textures: texture_2d[float4][64]
    linear: sampler
    materials: buffer[int]

struct radiance:
    color: float3

@closest_hit fun shade(h: triangle_hit, p: mut radiance){scene}:
    let t = scene.materials[h.instance_id]
    let uv = float2(h.barycentrics.y, h.barycentrics.z)
    p.color = scene.textures[nonuniform t].sample(uv, scene.linear, level = 0.0).xyz   // `[t]` is non-uniform-index
```

## Subgroups

A **subgroup** is the invocations the hardware runs in lockstep: a wave on AMD, a warp on NVIDIA, a SIMD-group on Apple.
A **quad** is four of them: in a pixel stage the 2x2 pixels a derivative compares, and in a compute stage four consecutive invocations of a subgroup.
The stage inputs `@subgroup_size` and `@subgroup_invocation_id` (CHK-271) are its size and this invocation's index in it.

* **CHK-376** The **subgroup operations** are the builtins of the table below; each needs `subgroups` (CHK-322) ([why](why/checking.md#chk-376)).
  Each is `@stages(.pixel, .compute, .raygen, .closest_hit, .miss, .callable)`, but the quad operations, which are `@stages(.pixel, .compute)`.
  A number is a numeric scalar of the prelude, and every operation that takes a number takes a vector of numbers too, componentwise.
  A lane that names no invocation of the subgroup, at run time, gives a value the language does not specify, whichever operation names it.
* **CHK-568** `subgroups` grants the raygen, closest-hit, miss and callable stages wherever it grants ray-tracing stages at all ([why](why/checking.md#chk-568)).
  A device has `subgroups` only if it has the operations in every stage it runs, which sg's `feature::subgroups` says.
  dx12's `WaveOps` covers DXR's stages already, and metal runs those stages as its raygen kernel and the visible functions it calls.
  A vulkan device with ray-tracing pipelines has it only where its `supportedStages` holds the four stages' bits too.
* **CHK-569** In a ray-tracing stage, the subgroup is the invocations the device runs together at the call ([why](why/checking.md#chk-569)).
  A trace, a callable's call (CHK-344) and a reorder (CHK-433) may regroup them.
  Uniform control flow is judged as anywhere else, so an operation at a stage's top level, or after a trace that every invocation reached, stands.
  Its result is a value like any other, but what it says of lanes names the subgroup it was taken in: a ballot's bits, an elect's answer, and a lane a shuffle computed.
  A regroup between it and its use may have changed that subgroup, and the lane then names another invocation or none, which CHK-376 leaves unspecified.
* **CHK-570** `@subgroup_size` and `@subgroup_invocation_id` stay pixel and compute inputs (CHK-271), since EMIT-147 reads them at the top of the entry point, which a regroup would leave stale.
* **CHK-377** A subgroup operation stands only in uniform control flow, judged as CHK-282 judges a barrier, and its result is non-uniform ([why](why/checking.md#chk-377)).
  Control flow that differs between subgroups alone is uniform enough for it (CHK-537).
* **CHK-378** The lane of `subgroup_broadcast` is a constant `int` from 0 to 127, and the lane of `quad_broadcast` a constant from 0 to 3, or each is `invalid-constant-argument`.
  So are the mask of `subgroup_shuffle_xor` and the delta of `subgroup_shuffle_up` and `subgroup_shuffle_down`, from 0 to 127, which WGSL and MSL require every invocation to share.
  A constant is an `int` literal or the name of an `int` `const`; 128 is the most invocations a subgroup holds on any target, and WGSL refuses a lane past it.
* **CHK-379** A test whose run reaches a subgroup operation runs as the lanes of a subgroup, once per size a target has (EVAL-140), and each call stands where CHK-377 says.
* **CHK-380** A compute entry point whose inlined body reaches a quad operation has a workgroup of one row, `(x, 1, 1)` with `x` a multiple of 4 ([why](why/checking.md#chk-380)).
  Any other workgroup makes each such call `invalid-entry-point`.
  That is the one shape whose quads HLSL forms of four consecutive invocations, as WGSL and MSL form every compute stage's.
* **CHK-533** `quad_any(b)` and `quad_all(b)` are the **quad votes**: whether `b` holds in any or in every invocation of the quad, its helpers included.
  Each needs `quad_control` beside `subgroups`, and is `@stages(.pixel)`, since only a pixel stage's quads have helpers to agree with.
  A quad vote differs between quads alone, so control flow that branches on one, and on nothing else that differs, reaches each quad whole.
  There a derivative and a quad operation stand as in uniform control flow (CHK-282); a barrier and any other subgroup operation do not.
  A `subgroup_any` gives no such thing: on WebGPU a helper may sit out a subgroup operation, which is why `quad_control` is a feature WebGPU lacks.
* **CHK-537** A vote, a reduction and a broadcast of a constant lane give every active invocation of the subgroup the same value, so each differs between subgroups alone.
  Control flow that branches on such a value, and on nothing else that differs, is taken the same way by every active invocation of each subgroup.
  There a subgroup operation stands as in uniform control flow (CHK-377); a barrier, a derivative and a quad operation do not.
  A barrier waits for the whole workgroup, whose subgroups may go different ways.
  A derivative and a quad operation read the quad's helpers, which a target may leave out of the vote, so a helper may go the other way.
  A quad's agreement (CHK-533) and a subgroup's are independent: control flow that branches on both differs within the quad and within the subgroup, as any other divergence does.
  `subgroup_elect`, a scan and a shuffle give each invocation its own value, so a branch on one is divergent.

| operation | gives |
|---|---|
| `subgroup_all(b)`, `subgroup_any(b)` | whether the `bool` `b` holds in every invocation, or in any |
| `subgroup_ballot(b)` | a `uint4` whose bit `i` is set where invocation `i`'s `b` holds |
| `subgroup_elect()` | whether this is the lowest-indexed active invocation, which exactly one invocation of the subgroup is |
| `subgroup_add(x)`, `subgroup_mul(x)`, `subgroup_min(x)`, `subgroup_max(x)` | the sum, the product, the minimum or the maximum of the number `x` over the subgroup |
| `subgroup_bit_and(x)`, `subgroup_bit_or(x)`, `subgroup_bit_xor(x)` | the same, bitwise, of an integer `x` |
| `subgroup_exclusive_add(x)`, `subgroup_exclusive_mul(x)` | the sum or the product over the invocations below this one |
| `subgroup_inclusive_add(x)`, `subgroup_inclusive_mul(x)` | the same, this invocation included |
| `subgroup_broadcast(x, lane)`, `subgroup_broadcast_first(x)` | `x` of the invocation `lane`, or of the first one |
| `subgroup_shuffle(x, lane)` | `x` of the invocation `lane`, an `int` computed at run time |
| `subgroup_shuffle_xor(x, mask)`, `subgroup_shuffle_up(x, delta)`, `subgroup_shuffle_down(x, delta)` | `x` of the invocation `id ^ mask`, `id - delta` or `id + delta`, for this invocation's `id` |
| `quad_swap_x(x)`, `quad_swap_y(x)`, `quad_swap_diagonal(x)` | `x` of the quad's horizontal, vertical or diagonal neighbour |
| `quad_broadcast(x, lane)` | `x` of the quad's invocation `lane` |
| `quad_any(b)`, `quad_all(b)` | whether the `bool` `b` holds in any or every invocation of the quad, helpers included (CHK-533) |

```sgl sketch
require subgroups

@compute(64) @preferred_subgroup_size(64) fun reduce(@local_thread_index li: int){work, tile}:
    let v = work.input[li]
    let quad_max = max(max(v, quad_swap_x(v)), max(quad_swap_y(v), quad_swap_diagonal(v)))
    let total = subgroup_add(quad_max)
```

## Geometry and tessellation stages

Two optional stages stand between the vertex and the pixel stage, each an entry point of its own and each a feature a device grants.
HLSL writes them on dx12 and vulkan; WebGPU and Metal have neither, so WGSL and MSL refuse by the feature.

* **CHK-301** `@geometry(max_vertices = N)` makes an entry point of the geometry stage, which needs `geometry_shader`.
  `N` is an `int` literal from 1 to 256, and the entry point returns nothing.
  `N` vertices of `T`, the stream's struct, carry at most 1024 scalars: `hpos4` and `float4` count 4, `float3` 3, and an array its length times its element's.
  Those are what vulkan guarantees and what D3D allows, and breaking the second is `invalid-entry-point`.
* **CHK-302** Its first parameter is an array of the struct the stage before it returns, one primitive long.
  A primitive is 1 vertex for a point, 2 for a line, 3 for a triangle, 4 for a line with adjacency and 6 for a triangle with adjacency.
  Stage inputs follow it, `@primitive_id` among them, and its last parameter is `mut point_stream[T]`, `mut line_stream[T]` or `mut triangle_stream[T]`.
  `T` is the struct it hands the pixel stage, and a stream is no value: only the entry point's parameter is one.
* **CHK-303** `s.emit(v)` appends the vertex `v`, which converts to `T`, and `s.end_strip()` ends the strip being appended; each is a geometry stage's alone.
* **CHK-304** `@tessellation_control(partitioning = p, winding = w)` makes an entry point of the tessellation control stage, which needs `tessellation_shader`.
  `p` is `.integer`, `.fractional_even` or `.fractional_odd`, and `w` is `.clockwise` or `.counter_clockwise`.
  `w` is the patch's winding: the triangles the tessellator makes wind as the corners do, where the evaluation stage weighs the control points in order by the domain location.
  Corners wind as a raster pipeline's front face reads them: where they land on the render target, x to the right and y down.
  Clip space has y up, so corners clockwise on the render target are counter-clockwise in clip space.
  HLSL names its output topology in the domain's mirrored orientation, so `.counter_clockwise` is its `triangle_cw` and `.clockwise` its `triangle_ccw` (EMIT-134).
  A triangle patch evaluated as `patch[0] * uvw.x + patch[1] * uvw.y + patch[2] * uvw.z` of counter-clockwise corners is `.counter_clockwise`.
  So is a quad patch of corners counter-clockwise from its first, blended by `uv.x` from the first to the second and by `uv.y` from that edge to the opposite one.
  Power-of-two partitioning is none of them, since vulkan lacks it.
  `max_factor = N` may follow, an integer from 1 to 64, and 64 where it is absent: every factor the stage returns above `N` is `N`, on every target.
  A NaN factor is no factor above `N`, and reaches the tessellator as it is.
  A polyfilled draw holds room for each patch cut at `N` (CHK-527), so a smaller `N` is less scratch memory.
  Its first parameter is the patch: an array of from 1 to 32 of the struct the vertex stage returns.
  Stage inputs follow it, and it returns a **factors struct**; no other parameter stands.
  A repeated argument, and a `max_factor` that is no such integer, is `invalid-attribute-arguments`.
* **CHK-305** A factors struct has exactly one `@edge_factors` member, `float[2]`, `float[3]` or `float[4]`, which makes its domain isolines, triangles or quads.
  It has one `@inside_factors` member, `float` for triangles and `float[2]` for quads, and none for isolines; any other member reaches the evaluation stage as it is.
* **CHK-306** `@tessellation_evaluation` makes an entry point of the tessellation evaluation stage, which needs `tessellation_shader`.
  Its first parameter is the patch, from 1 to 32 control points as the control stage takes it.
  Then it takes the control stage's factors struct, and `@domain_location`: a `float3` for triangles and a `float2` otherwise.
  Stage inputs stand anywhere after the patch.
  It returns the struct the stage after it takes.
* **CHK-307** A pipeline names the stages as `geometry = f`, `tessellation_control = f` and `tessellation_evaluation = f`; the two tessellation stages come together.
  Each stage takes what the one before it returns, by CHK-183's rule, and the struct that reaches the rasterizer carries exactly one `@position`.
  The patch's length is `patch_control_points` and makes the topology `.patch_list`, so naming either as a setting is `invalid-pipeline`.
  A pipeline without the tessellation stages draws no patches, and sets neither but `patch_control_points = 0`.
  A geometry stage's primitive is the one the pipeline assembles: the topology's family, or the tessellator's lines for isolines and triangles otherwise.
  A primitive with adjacency is `unsupported-yet` in a pipeline, since sg has no topology that assembles one.

## Mesh stages

A mesh stage takes the vertex stage's place: a workgroup writes the vertices and the triangles the rasterizer draws, and reads no vertex buffer.
HLSL writes it on dx12 and vulkan; WebGPU has none, and sg's metal backend does not wire Metal's up yet, so WGSL and MSL refuse it.

* **CHK-480** `@mesh(x, y, z, vertices = N, triangles = M)` makes an entry point of the mesh stage, which needs `mesh_shader`.
  `lines = M` in place of `triangles = M` makes one that writes lines; one of the two is named, once.
  One to three workgroup sizes come first, as `@compute`'s do (CHK-370), and hold at most 128 invocations together.
  `N` and `M` are what the workgroup writes at most, each from 1 to 256, and each is named once; anything else is `invalid-attribute-arguments`.
  A mesh stage takes `@thread_id`, `@local_thread_id`, `@local_thread_index` and `@workgroup_id` as a compute stage does, and lists `@workgroup` bindings (CHK-294).
* **CHK-481** Its last parameter is its output, `mut mesh_output[T]`, after its stage inputs, and it returns nothing.
  `T` is the struct it hands the pixel stage, with one `@position` field and no `@per_draw` member.
  An output is no value, as a stream is none: only the entry point's parameter is one.
* **CHK-482** `o.set_counts(v, t)` states how many vertices and triangles the workgroup writes, at most `N` and `M`.
  It is a barrier of CHK-282, so it stands in control flow every invocation of the workgroup takes, and it comes before any write.
  `o.vertex(i, v)` writes the vertex `v`, which converts to `T`, at the `uint` index `i`, and `o.triangle(i, t)` the triangle of the three vertices the `uint3` `t` indexes.
  A mesh stage of `lines` writes `o.line(i, l)`, the line of the two vertices the `uint2` `l` indexes, instead; the other of the two is `wrong-kind-of-name`.
  Each is a mesh stage's alone; an index at or past its count, or a write before the counts, is the target's undefined behaviour.
* **CHK-483** A pipeline names its mesh stage as `mesh = f`, in the vertex stage's place, with no tessellation or geometry stage beside it.
  The mesh stage says what primitives it writes, so the pipeline sets no `topology`, and one of `lines` rasterizes a line list.
  What the mesh stage writes is what the pixel stage takes, by CHK-183's rule, and the pipeline reads no vertex input.
* **CHK-484** `@task(x, y, z)` makes an entry point of the task stage, which needs `mesh_shader`.
  `@task(x, y, z, meshes = N)` also states how many mesh workgroups one task workgroup launches at most, from 1 to 2^22, which a polyfilled draw holds slots for (CHK-524).
  Its workgroup sizes are `@compute`'s, and it takes the compute stage's inputs and `@workgroup` bindings, and returns nothing.
* **CHK-485** `dispatch_mesh(x, y, z, payload)` launches `x * y * z` mesh workgroups and hands each the struct `payload`; it is a task stage's alone.
  The three counts are `uint`, and `payload` is a struct of the program, or `wrong-kind-of-name`.
  It is a barrier of CHK-282, and the entry point calls it exactly once, as the last statement of its body once inlined, or it is `invalid-entry-point`.
* **CHK-486** A mesh stage may take that struct as a parameter before its output, the payload its task stage handed it.
* **CHK-487** A pipeline names its task stage as `task = f`, before a mesh stage it launches.
  The mesh stage takes exactly the struct the task stage hands on, and a payload only where a task stage hands one, or the pipeline is `invalid-pipeline`.
  What the task stage hands on is known once its body is checked, so that part is judged after every body.
* **CHK-488** `mesh_output[T, F]` also writes the struct `F` per triangle, which has no `@position` and no `@per_draw` member.
  `o.primitive(i, f)` writes the values of the triangle at the `uint` index `i`, which convert to `F`; on an output of no `F` it is `unknown-member`.
* **CHK-489** A pixel stage may take a second struct right after its stage struct: what a mesh stage wrote for the triangle, the same for each of its pixels.
  A pipeline's pixel stage takes it exactly where its mesh stage's output names `F`, and it is that struct, or the pipeline is `invalid-pipeline`.
* **CHK-524** Where a device has no mesh stage, a mesh entry point can be polyfilled: a compute entry point that writes each workgroup's output, then a draw of it.
  Workgroup `g` owns fixed slots: its two counts, `M` primitives' indices, then `N` vertices of one word a scalar leaf, so the draw keeps the native primitive order.
  The vertex half draws one invocation a corner of every slot, and a slot past its workgroup's count stands outside the clip volume.
  What it writes per primitive follows the vertices in the same words, and rides flat on each corner of its primitive, so the pixel stage reads it at CHK-489's locations.
  A task stage before it is a compute entry point whose first invocation writes its launch and payload into a record, and a scan that numbers what all of them launched.
  The mesh stage's compute half then runs once a launched workgroup, in that number's order, reading its workgroup id and payload from its task workgroup's record.
  A launch past `meshes = N`, or past what the draw holds slots for, is dropped.
  An indirect draw with no task stage is one record of no payload, which the same scan numbers, and the compute half it launches is a form of its own.
  The words, the reserved buffers and how sg draws them are [the polyfill protocol](../../../../shaped-graphics/docs/concepts/mesh-polyfill.md).
  A mesh entry point with a vertex, primitive or payload member that is no scalar, vector or array of them is `unsupported-yet` there, and so is one that takes a payload with no polyfilled task stage.
* **CHK-525** Where a device has no geometry stage, a geometry entry point can be polyfilled the same way: its pipeline's vertex stage and itself as one compute entry point, then a draw.
  One thread a primitive of an instance assembles it from the draw's index and vertex buffers, runs the vertex stage on each corner, and runs the geometry stage on the result.
  What it appends goes into the primitive's fixed slots, the mesh polyfill's words, so the draw keeps the native order: primitive by primitive, then as appended.
  A strip is cut into primitives as it grows, an odd triangle's first two corners swapped so every one winds alike; what is appended past `max_vertices` is dropped.
  A draw of a strip assembles its primitive `p` from positions `p` on, an odd triangle's first two corners swapped as an appended strip's are.
  An indexed strip's restart index ends one strip and begins the next: a window with a restart in it makes no primitive, and parity and `primitive_id` start again past it.
  `prelude/geometry.sgl`'s strip scan walks the draw's indices once beforehand and writes what each window makes to `sg_geometry_strip`.
  `vertex_index` counts from the draw's first vertex, or is the index an indexed draw read; `instance_index` counts from the draw's first instance, and `primitive_id` within the instance.
  A geometry stage that appends points makes a primitive of each vertex it appends.
  One that reads a stage input other than `primitive_id`, or follows a vertex stage that reads `view_index` or more than four vertex buffers, is `unsupported-yet` there.
  Where the target has mesh shaders, the same body can be a mesh entry point instead, a primitive a lane of a workgroup.
  One that appends points cannot, since a mesh stage writes lines or triangles alone.
  Each lane writes its slots of the mesh output in lane order, so the draw is one mesh draw.
  A triangle slot a lane leaves unwritten is one vertex thrice, which covers nothing.
  A line slot joins the workgroup's filler vertex to itself: one vertex past the lanes', which lane 0 writes outside the clip volume at (2, 2, 2, 1).
  Every rasterizer drops a line wholly outside a clip plane, where a zero-length line it might not.
* **CHK-527** Where a device has no tessellator, D3D's own stands in: `prelude/tessellation.sgl` cuts a patch into the domain points and primitives D3D's reference tessellator makes, in its order.
  Every location is 16.16 fixed point, as D3D computes it, so no target's float rounding moves a point.
  The factors are clamped and rounded as D3D does, and a patch with an edge factor that is zero, negative or NaN is culled; a NaN inside factor is the partitioning's least.
  Every domain and every partitioning is carried, the walk writing through a sink, so the GPU and a test run the same code.
  The control stage then becomes a compute entry point that runs its pipeline's vertex stage on each control point and itself on the patch, a thread a patch of every instance.
  The prelude's passes count each patch's points and indices, scan them in patch order, and tessellate each patch; the evaluation stage becomes a compute entry point a thread a point.
  The draw reads the points by the tessellator's indices, so it keeps patch order, then D3D's order within a patch.
  The domain location is the tessellator's 16.16 point as a float, a triangle's third weight what remains of 1 in 16.16, and `primitive_id` counts patches within the instance.
  A control stage's `.clockwise` hands its triangles to the tessellator as `triangle_ccw`, as EMIT-134 writes it for HLSL.
  A stage input other than `primitive_id`, or a vertex stage that reads `view_index` or more than four vertex buffers, is `unsupported-yet` there.

## Ray tracing

[raytracing](../raytracing.md) is the model, with the vocabulary of `prelude/raytracing.sgl`; these are its rules.

### What a trace runs against

* **CHK-320** `acceleration_structure[.geometry]` is a resource type, whose one argument is `.triangles`, `.procedural` or `.mixed` ([why](why/checking.md#chk-320)).
  Without it, or with any other, it is `wrong-kind-of-name`.
  In the program's file it needs `ray_query`, or `raytracing_pipeline` where the file or its binding grants that one, as CHK-201 needs a feature of a form.
* **CHK-325** A builtin whose record takes the acceleration index is handed, past its signature, the position of its argument among the entry point's acceleration members.
  The members are counted across the entry point's binding list in list order, and the argument is a binding member itself.
  It is the emulated trace's root: the index into the roots sg binds per dispatch (EMIT-135).

### Stages

* **CHK-326** `@raygen`, `@miss`, `@closest_hit`, `@any_hit`, `@intersection` and `@callable` each make an entry point of a **ray-tracing stage**, which needs `raytracing_pipeline`.
  Each takes what its stage is handed, and returns what it gives back, by the table below; breaking it is `invalid-entry-point`, and its detail names the stage's shape.
  A parameter of any type the table does not name is `invalid-entry-point` too.
* **CHK-327** `@launch_id` and `@launch_size` are stage inputs of every ray-tracing stage, both `int3`: the ray of the launch it runs for, and the launch's size.
* **CHK-328** A ray-tracing stage's **payload** is its one `mut` parameter, of a struct type: the caller's place, which the stage reads and writes.
  A payload of another type is `invalid-entry-point`.
  A ray set's member is the payload of its ray type, so one that is no struct is `invalid-pipeline` at its type.
* **CHK-342** An `@intersection` is handed its box alone, and no payload ([why](why/checking.md#chk-342)).
  It returns `report[A]`, whose `A` is a struct of the program; a builtin type or a struct of the prelude there is `invalid-entry-point`.
  `A` takes at most 32 bytes, a word per scalar and per enum, which is DXR's cap and all metal's ray data holds; a wider one is `invalid-entry-point`.
  The same holds of the `A` of every `procedural_hit[A]` and `procedural_candidate[A]` a stage takes, in a hit group or not.
  A procedural hit or candidate a closest hit or an any hit takes carries the attributes the target hands the stage.

| stage | takes, besides stage inputs | returns |
|---|---|---|
| `@raygen` | nothing | `void` |
| `@miss` | its payload, and at most one `ray` | `void` |
| `@closest_hit` | one `triangle_hit` or `procedural_hit[A]`, and its payload | `void` |
| `@any_hit` | one `triangle_candidate` or `procedural_candidate[A]`, and its payload | `hit_decision` |
| `@intersection` | one `procedural_box` | `report[A]` |
| `@callable` | its parameter, as a payload | `void` |

### Traces and calls

* **CHK-329** `trace(world, r, set.ray, mut p)` whose third argument names a ray type of a ray set is a **trace of a ray type**, and no call of the prelude's `trace`.
  `world` is an acceleration structure and `r` a `ray`, or `type-mismatch`; a name the set has no ray type of is `unknown-member`.
  The payload is marked `mut`, or `no-matching-overload`, and it is a place (CHK-316) of exactly the ray type's payload, or `type-mismatch`.
  `flags`, a `ray_flags`, `mask`, an `int`, and `reorder` with its bits (CHK-433) may follow by name, and any other argument is `no-matching-overload`.
  It gives `void`, and is the target's trace with the ray type's position in its set as the ray contribution and the miss index, and the set's size as the multiplier.
  Its builtin is `@stages(.raygen, .closest_hit, .miss)`, so a trace from any other stage is `stage-not-allowed` (CHK-193).
  A test that reaches one is `unsupported-yet`, since a test runs no pipeline and has no tables to trace through.
  A set a module declares is named `m.set` wherever the file uses the module: in a trace, `m.set.ray`, in a pipeline's `rays = m.set` and in `hit_group name for m.set:`.
  The host's description lists such a set under that name beside the file's own (CHK-350).
* **CHK-343** `callables name = (…)` is a **callables table**: `@callable` entry points of one parameter type, and `.host` last for the host's ([why](why/checking.md#chk-343)).
  A table lists at least one callable, a block of settings is none, and `.host` anywhere but last is `invalid-pipeline`.
  So is a callable of another parameter type, whose detail names both.
  The host's callables follow the last table of the program's callable section (CHK-562), so a table that takes `.host` is that last one, or `invalid-pipeline`.
* **CHK-344** `table[i](mut p)` calls the callable at the run-time index `i` of a callables table, an `int`.
  It takes one argument, marked `mut`, or `no-matching-overload`, which is a place of exactly the table's parameter type, or `type-mismatch`.
  It gives `void`, and is the target's call of the callable at the table's place in the program's callable section (CHK-562) plus `i`.
  Its builtin is `@stages(.raygen, .closest_hit, .miss, .callable)`, and a test that reaches one is `unsupported-yet`, as by CHK-329.
* **CHK-562** A program's **callable section** holds the callables tables of the modules it reaches, its own module's included, and those of no other module ([why](why/checking.md#chk-562)).
  A module's tables follow those of every module it uses, and of the modules that may come next, the one whose name sorts first by its bytes comes first, so the program's own module comes last.
  Within a module, its tables stand in declaration order: its library files in the library's order (CHK-346), then the program's file.
  A table's place is the number of callables the tables before it list, and the host's callables follow the last table's.
  Under a link, the group's numbering ([LINK-5](linking.md#the-numbering)) replaces the program's.
  How the program is checked, and the modules of the library it does not reach, change no place.

### Queries

* **CHK-553** `world.query(r)` of an acceleration member `world` and a `ray` `r` gives a **query**, a `trace_query[.g]` of the member's geometry `.g` ([why](why/checking.md#chk-553)).
  `flags`, a `ray_flags`, and `mask`, an `int`, follow by name; any other argument is `no-matching-overload`.
  `flags` is a constant once the entry point is inlined, or `invalid-constant-argument`; `mask` may be any `int`, of which the low 8 bits count.
  Its builtins need `ray_query`, by CHK-322, and it stands in any stage an inline trace may.
  Flags a target forbids together are left out as a trace leaves them, so a query that skips every kind its structure holds meets no candidate and commits nothing.
* **CHK-554** A query is the `let` of the `world.query` that gave it, and a **candidate** the variable of a candidate loop ([why](why/checking.md#chk-554)).
  Any other value of either is `query-escapes`.
  So is a `let mut` of one, an assignment of one, a struct or an array that holds one, an `if` or a `return` that hands one on, and a `print` of one.
  An argument is none of these: a call is inlined, and a parameter of type `trace_query[.g]` or `query_candidate[.g]` stands for the name it was handed.
  `c.triangle()` and `c.box()` are values like any other: a `triangle_candidate` and a `procedural_box`, read from the candidate where they stand.
* **CHK-555** `for c in q.candidates:` is a **candidate loop**: its body runs once per candidate the traversal of `q` meets, and `c` is a `query_candidate[.g]` ([why](why/checking.md#chk-555)).
  `q.candidates` stands behind a `for`'s `in` and nowhere else, or `query-traversal-misplaced`.
  The loop stands in the block of its query's `let`, after it and at its level, and a query has one loop at most; a loop anywhere else, or a second one, is `query-traversal-misplaced`.
  `break` ends the traversal, keeping what it committed, `continue` goes on to the next candidate, and a `return` or a `yield` ends the traversal with what it leaves.
  Each names the innermost loop around it, by CHK-119, so a `break` in a loop inside the body leaves that loop alone.
  An attribute on a candidate loop is `unsupported-yet`, by CHK-39, since how often it runs is the driver's.
  Its body is in non-uniform control flow (CHK-284), since each invocation meets its own candidates.
* **CHK-556** A candidate loop's body is a decision of CHK-404: a write through a binding that it reaches is `stage-not-allowed`, whose detail says the driver decides how often the body runs.
  It writes its own locals and the enclosing body's, and a commit writes the query, which is no binding.
  A query or a trace inside the body is one of its own, and its own loop's body a decision too.
* **CHK-557** A candidate's members are the table of [raytracing](../raytracing.md#stepping-through-a-trace) ([why](why/checking.md#chk-557)).
  On a query of `.triangles`, a member the table gives a box alone is `unknown-member`, and on `.procedural` one it gives a triangle alone, the detail naming the query's geometry.
  On `.mixed` each is a member, and one of the other kind reads an undefined value, as a mixed hit's attributes do on a triangle.
  A member reads the query's state where it stands, so an `assert`'s condition takes none (CHK-227).
* **CHK-558** `c.commit()` accepts a triangle candidate, and `c.commit(t)` with a `float` `t` reports a box's primitive hit at `t` ([why](why/checking.md#chk-558)).
  Each gives a `bool`, whether it committed.
  A `t` of another type is `type-mismatch`, and `c.commit(t)` on `.triangles` or `c.commit()` on `.procedural` is `no-matching-overload`.
  `c.commit(t)` commits only where `c.t_min <= t <= c.t_current`, and elsewhere gives `false` and changes nothing.
  On `.mixed` a commit of the other kind gives `false` and changes nothing.
  Where the query's flags hold `accept_first_hit_and_end_search`, a commit that gives `true` ends the traversal once the candidate's body is done, as a `break` at its end would.
* **CHK-559** `q.hit` is the hit a query committed: a `triangle_hit`, a `procedural_hit[void]` or a `mixed_hit[void]` for `.triangles`, `.procedural` and `.mixed` ([why](why/checking.md#chk-559)).
  It is read after the query's candidate loop alone, in that loop's block or a block within it; a read inside the loop, before it, or of a query without one is `query-hit-too-early`.
  A query a function is handed is judged where the call is inlined.
  It may be read any number of times there, and each read gives the same hit.
  It `is_hit` where the traversal committed anything, and otherwise its `t` is the ray's `t_max` and nothing else is set.
* **CHK-560** `world.trace(r, …)` with a constant `flags` gives what its decisions written as a candidate loop give ([why](why/checking.md#chk-560)).
  That is the loop of [raytracing](../raytracing.md#stepping-through-a-trace): a triangle's decision on `c.triangle()`, and a box's intersection on `c.box()`.
  A box's any hit runs only where the box is not opaque, and `accept_and_end_search` is a `break`.
  A trace's decisions are inlined into that body, so CHK-404 judges them as it judges the body.

### Declarations of a pipeline

* **CHK-433** A trace of a ray type takes `reorder` by name.
  A constant `bool` regroups the invocations by what the trace hit.
  A `uint` hint regroups them by the hit and the hint's low `reorder_bits` bits.
  `reorder_bits` is an `int` constant from 1 to 16, and stands exactly where `reorder` is a hint.
  Anything else is `invalid-constant-argument` or `no-matching-overload`, and a `reorder` of another type `type-mismatch`.
  It is a hint: a trace means what it means without it, and each invocation goes on as it was.
  A raygen of a dx12 or vulkan compile whose device has `shader_execution_reordering` traces into a hit object, regroups by it, then runs its shaders, and uses the feature.
  Every other trace is the plain one, its hint unevaluated.
* **CHK-434** `trace_hit(world, r, set.ray, mut p)` traces as `trace` does, and runs the any-hit and intersection shaders alone: it gives a `hit_object`, and `flags` and `mask` follow by name.
  `h.invoke(mut p)` then runs the closest hit or the miss the hit object holds, on a payload of the ray type it traced, which is `type-mismatch` otherwise.
  Before that, `h.is_hit`, `h.is_miss`, `h.t`, `h.instance_id`, `h.instance_index`, `h.geometry_index` and `h.primitive_index` read what was hit.
  `h.reorder()` or `h.reorder(hint, bits)` regroups the invocations by it.
  A hit object is a `let` of the `trace_hit` that gave it, which is how its invocation knows the payload's type; any other value of it is `unsupported-yet`, and so is a `reorder` on the trace itself.
  Every part of it needs `shader_execution_reordering`, so it stands under `has(.shader_execution_reordering)` with a plain `trace` beside it, and is raygen's alone.
* **CHK-516** A value of a type that holds a `hit_object`, a struct or an array of it, is `unsupported-yet` wherever an entry point reaches one.
  That is judged with every generic and call resolved, so a `box[hit_object]` counts as much as a struct written out.
  So is a hit object an `if` or a `return` hands on, and a `print` of one.
  A hit object lives in the variable its trace filled, and SPIR-V forbids moving it out (EMIT-225), so a value that has to hold it is one no vulkan compile can write.
  An argument is none of these: a call is inlined, and a parameter stands for the `let` it was handed.
* **CHK-330** A `hit_group name for set:` is one row of a ray-tracing pipeline's table, for the ray set it names.
  A name that is no ray set is `invalid-pipeline`, and one that names nothing `unknown-name`, in a hit group and in a pipeline's `rays` alike.
  Its settings are `geometry`, `intersection`, and at most one record per ray type of its set, `ray = (closest_hit = f, any_hit = g)`, either left out.
  Each setting stands once.
  `geometry` is `.triangles`, the default, or `.procedural`; a procedural group names an `@intersection`, and a group that names one is procedural.
  A record's shaders are entry points of the stage their slot names, and each takes the payload of its record's ray type.
  They take what the group's geometry hits, a triangle's or a procedural primitive's, and a procedural group's the `A` its intersection reports.
  Breaking any of these is `invalid-pipeline`, and its detail says what broke.
* **CHK-331** A `@raytracing pipeline` names its shaders in a block of settings, and its short form is `invalid-pipeline` ([why](why/checking.md#chk-331)).
  `rays` names its ray set and `raygen` its `@raygen` entry point, and it has both.
  `miss.<ray>` names the `@miss` of a ray type of the set, which takes that ray type's payload; a ray type may have none, and none has two.
  `hit_groups` is a hit group, `.host`, or a round list of them by name alone, each a group for the pipeline's ray set, with `.host` last.
  Each setting but `miss.<ray>` stands once, and each `miss.<ray>` once per ray type.
  Its raygen, its misses and the closest hits of its listed groups trace ray types of its set alone, since a trace's contribution, multiplier and miss are positions in that set.
  `max_recursion_depth` is an `int` literal from 1 to 31, which a pipeline with `.host` declares and any other does not.
  Every shader it names, and every callable of the program's callable section (CHK-562), lists the same binding at every position their lists share.
  `@inline` bindings are left out of that, and they list one `@inline` binding at most.
  Any other setting, and breaking any of these, is `invalid-pipeline`.
* **CHK-332** A pipeline's **trace graph** has an edge from each ray type to every ray type its miss, or its closest hit in a listed group, traces ([why](why/checking.md#chk-332)).
  A cycle in it is `recursive-trace`, and the pipeline fails, whether or not the raygen reaches it: a host's closest hit may trace into it.
  Its depth is the longest chain from a ray type the raygen traces, and at least 1.
  Without `.host`, the depth is the pipeline's `max_recursion_depth`; with it, a depth past the declared one is `invalid-pipeline`.

### What metal adds

* **CHK-345** Each record of a procedural hit group is also one **traversal entry point** on metal, `sgl_<group>_<ray>`: its intersection, fused with the record's any hit.
  A report before the ray's `t_min` or past its current `t` is no hit, and one within it is what the any hit decides, or accepted without one.
  The traversal takes the payload that any hit writes.
  Where a record has no closest hit, the module has one more entry point, `sgl_empty_closest_hit`, owned by a ray-tracing entry point of the program, which does nothing.

```sgl
rays path_rays:
    surface: radiance
    occlusion: shadow

hit_group textured for path_rays:
    surface = (closest_hit = shade, any_hit = cutout)
    occlusion = (any_hit = shadow_cutout)

@raytracing pipeline path:
    rays = path_rays
    raygen = primary
    miss.surface = sky
    miss.occlusion = open_sky
    hit_groups = (textured)
```

## The flat tree

* **CHK-94** The pass has two results: side tables over the untouched ASTs, and one **flat tree** per entry point.
* **CHK-95** The side tables give each expression its type and its **target**: a local, a parameter, a symbol, the chosen overload, a constructor, a field or a binding member.
* **CHK-96** An expression in a type position has the type it names.
* **CHK-97** A flat tree holds locals, structured control flow, member access, binding members, constructions, literals and calls of `@builtin` functions ([why](why/checking.md#chk-97)).
* **CHK-107** The pass writes the **structured form**, whose meaning is [evaluation.md](evaluation.md); `once` and a bare `break` are the core form's alone.
* **CHK-108** A flat call records whether its callee is `@pure`, so a reader of the tree needs no symbol to know whether a call has an effect.
* **CHK-98** Every flat expression has a type, and none has the error type.
* **CHK-99** Every flat node names the AST node it came from and the chain of call sites it was inlined through, outermost first.
  The chain is empty for a node of the entry point's own body.
* **CHK-100** An entry point whose signature or body reported an error has no flat tree, and neither has one that reaches such a function, by CHK-132.
* **CHK-101** A flat entry point records its stage, its name, its parameter's struct, its result struct, and the bindings of its binding list in the order written.
* **CHK-102** A converted literal is its call, and a construction has one value per field, in field order (EVAL-19).
* **CHK-103** A splat is spread into one member access per field.
  A splatted value that is no local is bound to a temporary local where its first member stands, so it is evaluated once and no earlier than written.
* **CHK-104** Every name an emitter writes comes from one **mint**, which hands out a desired name when it is free and `name_1`, `name_2`, … otherwise ([why](why/checking.md#chk-104)).
* **CHK-105** An entry point keeps its name, and every module-level name is taken in the mint before the first local is minted.
  A function of a type scope takes none: a method, a static or a property is reached through its type and inlined, so no text writes its name, and `let t` stays `t`.
* **CHK-213** An entry point whose flat tree the pass cannot write, though nothing it reaches reported an error, is `unsupported-yet`.
  It stands at the first expression or statement the pass could not write, in whatever function that was inlined from, and a note names the entry point.
  Where the pass knows no such place, it stands at the entry point's name.
  A gap of the pass is never a silent loss of the entry point.
* **CHK-356** An `if` or an `else if` whose condition is a constant (CHK-310), as a statement or as a value, is replaced in the flat tree by the branch it takes ([why](why/checking.md#chk-356)).
  The branch it does not take is in no target's text and in no footprint.
  No rule that judges an entry point's inlined body judges it: neither the uniformity pass (CHK-282) nor the features the entry point needs (CHK-263).
  Every body is still checked on its own (CHK-129), so an error in that branch is reported all the same.
  A `let` holds no constant, so a branch on a local that holds an option keeps both sides.
  A call inlined to a block that does nothing but leave a constant is that constant, so a branch on `is_vulkan()` is taken as one on its result.
* **CHK-425** Every condition of a `const if` chain (AST-157) is a constant (CHK-310) once the entry point or the test is inlined, so CHK-356 takes exactly one branch, or none.
  A condition that is not is `invalid-constant-argument`, judged of each inlined copy as an unrolled `for`'s bound is (CHK-389).
  Every branch is still checked on its own as an `if`'s is, but for the branches CHK-430 rules out before inlining.
* **CHK-430** A branch of a `const if` whose condition is false whatever the target, the device and the options are is never checked, nor is any branch after one whose condition is true.
  Such a condition is built by `and`, `or` and `not` from `true` and `false`, a generic's parameters in an instance, a type comparison (CHK-429), and a comparison of numbers.
  Those numbers are literals, value parameters, enum cases and consts that read no option.
  It is decided in three values: a known false decides an `and`, and a known true an `or`, whatever the other side reads.
  So an instance checks only the branches its own arguments leave, as C++'s `if constexpr` discards the rest, and the open body still judges the names of every branch (CHK-338).
  A condition that reads the target, `has` or an option decides nothing here, so every branch it guards is checked for every compile.
  What follows a chain an instance decided is never `unreachable-code`, since it serves the instances that take another branch.
* **CHK-268** A flat tree nests at most 128 levels, and an entry point whose tree nests deeper is `nesting-too-deep` and has no flat tree.
  A level is an operand, the body of a block expression, an expression a statement holds, and a statement list inside a statement; every call counts as inlined.
  A top-level `let x = a + b + …` is one level for the `let` and one per term, so 128 terms is past the limit.
  The later passes walk 132 levels, and the 4 past a program's are what a robustness profile's guard nests its operands deeper (LEGAL-65), so no site of a program is left unguarded.
  This is an implementation limit rather than a rule of the language, and it is expected to rise.

## Control flow

* **CHK-109** The body of an `if` branch, of a `while`, of a `for` and of a `loop:` is a block, and a block is a scope: a local ends where its block ends.
* **CHK-110** A local of an inner block that shadows one of an enclosing block is CHK-53's shadowing: the outer local is visible again once the block ends ([why](why/checking.md#chk-110)).
* **CHK-111** `let mut name = value` introduces a mutable local; a local without `mut`, a parameter and the variable of a `for` are immutable.
* **CHK-112** `place = value` needs `place` to be a mutable local or a member of one, at any depth, or it is the normal error `not-assignable`.
  `value` is of the type of `place`, or it is `type-mismatch`.
* **CHK-113** `place op= value` is `place = place op value`: the operator resolves by CHK-70 to CHK-73, and its result is of the type of `place`.
* **CHK-114** The condition of an `if` and of a `while` is a `bool`, or it is `type-mismatch`.
* **CHK-115** `for name in first ..< end` and `for name in first ..= last` run over `int`: both bounds are `int`, and `name` is an immutable `int` local of the body.
  A type on the variable is `int`; anything else behind `in` is `unsupported-yet`, but a walk (CHK-415) and a query's `candidates` (CHK-555) ([why](why/checking.md#chk-115)).
* **CHK-116** `and`, `or` and `not` are the language's own: their operands are `bool` and so is their value, and no function declares them ([why](why/checking.md#chk-116)).
* **CHK-117** In a comparison chain each operator resolves over its two neighbours by CHK-70 to CHK-73 and gives a `bool`, and the chain is a `bool`.
* **CHK-118** A `loop:` that is a statement is left by `break`, and one that is a value by `break value`.
  The values of one loop are of one type, which is the loop's; a `break` of the other kind is `type-mismatch`.
* **CHK-119** `break` and `continue` name the innermost loop around them.
* **CHK-120** `return`, `break` and `continue` are statements; one that stands as the result of a `case` arm leaves as it says, and that arm produces no value (CHK-165).
  One that stands as a value anywhere else is `unsupported-yet`.
* **CHK-209** `print value` takes a value of any type; a string is `unsupported-yet`.
* **CHK-389** `@unroll` on a `for` writes its body once per value of the range, in order, and within the copy limit below nothing of it runs as a loop ([why](why/checking.md#chk-389)).
  The loop means what it means without the attribute, except that a rule judging a constant judges each copy's index as the constant it is.
  So `m |= 1u << (i as uint)` over `0 ..< 40` is `shift-out-of-range` (CHK-270), where the loop without the attribute compiles.
  The flat tree holds a block per value, and no target's text holds an unroll hint.
  Where a `break` may leave the copies, the block around them may become a `once` ([LEGAL-2](legalization.md#the-core-form)).
  A target spells that as a loop that runs one time.
  In each copy the variable is that value, as a literal, so a branch on it is CHK-356's and keeps the one side that copy takes.
  `continue` leaves the copy it stands in, and `break` leaves at once, skipping the rest of its copy and every copy after it.
  What a copy never runs is never written, so no rule judges it: nothing after an exit a constant decides, and no copy after one that a constant `break` or a `return` ends.
  Both bounds are `int` constants (CHK-310) once the entry point is inlined: a literal, a `const`, an option, a literal argument, an enclosing unrolled variable, or a pure builtin of those.
  A bound that is none of those is `invalid-constant-argument`.
  A loop writes at most 256 copies, each counted once per copy of every unrolled loop around it: 8 values inside an unrolled loop of 4 values are 32 copies.
  A loop that would write more is the warning `unroll-too-long`, and stays an ordinary loop, while the unrolled loops around it still unroll.
  So in a nest, the loop that stays a loop is the first one, from the outside in, whose copies pass the limit.
  An inner bound that reads an outer index is counted copy by copy, so only the copies whose range passes the limit keep a loop.
  An outer loop that stays a loop leaves such a bound no constant, so inside it an inner `@unroll` whose bound is no constant stays a loop too.
  That is `unroll-too-long` as well, and its detail names the outer loop.
  Outside an unrolled loop that stays a loop, a bound that is no constant stays `invalid-constant-argument`.
  On any statement but a `for` the attribute is `unsupported-yet`, by CHK-39.
  Its one argument is CHK-414's `false` or CHK-578's count.
* **CHK-414** `@unroll(false)` on a `for` asks the target to keep it a loop, and changes nothing of what it means: a hint, never a promise.
  HLSL writes `[loop]` ahead of it, SGL's own DXIL and SPIR-V state it as EMIT-291 says, and MSL and WGSL have no spelling for it, so there it is nothing.
  A count is CHK-578's, and any other argument of `@unroll` is CHK-578's `invalid-constant-argument`.
* **CHK-578** `@unroll(n)` on a `for` writes a loop that runs n copies of its body per trip, then a loop that runs one copy per value left ([why](why/checking.md#chk-578)).
  The loop means what it means without the attribute: only the shape a target is given changes, and no target's text holds an unroll hint.
  Of the `count` values the loop runs, the first loop runs `count / n` trips and the second `count % n`, each copy taking the next value in order.
  The bounds need not be constants, and are evaluated once, `first` before `last`; an empty `..<` range runs neither loop, and a `..=` range holds a value (EVAL-101), which nothing tests (CHK-579).
  The count is exact for every range, a range ending at the largest `int` and the whole `int` range of EVAL-101 among them.
  A walk (CHK-415) runs its values in its order, a copy stepping by its step, and `@max_iterations(m)` (CHK-528) runs at most the first m values.
  In each copy the variable is that copy's value, which is no constant, as it is in the loop, so no rule judges it as one.
  `continue` leaves the copy it stands in and goes on to the next copy, and `break` leaves both loops.
  With `@max_iterations(m)` both are `for` loops over constant bounds whose bodies start by leaving them once their trips are run, as EVAL-147 writes a bounded loop.
  The first runs over `0 ..< m / n`, and is not written where m is below n; the second over `0 ..< min(n - 1, m)`.
  So reverse mode follows them by DIFF-21, as it follows the loop without the attribute.
  The trips are counted and each copy's value is formed with no `int` arithmetic that overflows, for every range, its last trip stepping past the largest `int` among them.
  Where both bounds are constants and the loop runs no more than n values, those its walk and `@max_iterations` leave, it is CHK-389's `@unroll`, which writes a copy per value.
  So `@unroll(8)` over `(0 ..< 40).by(8)` runs 5 copies, and `@unroll(4)` with `@max_iterations(3)` over `30 ..< 100` runs 3, each copy's index its literal.
  `n` is an int constant of at least 2, a literal, a `const` or an option, and anything else is `invalid-constant-argument`.
  The body is written n + 1 times, once where `@max_iterations(m)` states an m below n, and counts as n + 1 copies toward CHK-389's limit, once per copy of every unrolled loop around it.
  A loop that would write more is the warning `unroll-too-long`, and stays an ordinary loop, while the unrolled loops around it still unroll.
* **CHK-579** A `for` over a range `first ..= last` whose bounds are constants and whose `first` is past its `last` is the normal error `empty-inclusive-range` (EVAL-101).
  So is a walk of one, one under `@max_iterations`, and one under `@unroll` or `@unroll(n)`.
  The bounds are judged as constants are (CHK-310), on the flat tree of each entry point and each test, so a literal argument and an unrolled copy's index count.
  Bounds computed at run time are not checked, and no target tests them ([why](why/evaluation.md#eval-101)).
  A run that reaches an empty range has no behaviour, which the interpreter reports (EVAL-151) and the robustness profiles guard (LEGAL-65).

```sgl sketch
fun total_over(first: int, last: int) -> int:
    let mut total = 0
    for i in first ..= last:
        total += i
    return total

@expect(error = "empty-inclusive-range")
test total_over(4, 1) == 0
```

* **CHK-415** A `for` runs over an int range, or over a walk of one ([EVAL-102](evaluation.md#from-the-source)): `.reversed` and `.by(step)` after the range, in any number and order.
  A step is an int constant of at least 1, a literal or a `const`, and anything else is `invalid-constant-argument`.
  There is no float range: an int range and a conversion keep the number of iterations exact.
* **CHK-528** `@max_iterations(n)` on a `while` or a `for` ends the loop after n iterations at the latest ([EVAL-147](evaluation.md#from-the-source)).
  It is a bound every compile keeps, never a promise: a loop that would run on stops there, on every target and in a test alike.
  So a derivative walking the loop back sees the loop that ran, and keeps it on a tape of n slots ([autodiff](../incubator/autodiff.md)).
  `n` is an int constant of at least 1, a literal or a `const`, and anything else is `invalid-constant-argument`.
  Over constant bounds it lowers the end to `first + n` where the range holds more, `@unroll` included.
  With `@unroll` the bounds must still be constants, as CHK-389 says, and with `@unroll(n)` they need not be, its loops then over constant bounds as this one's (CHK-578).
  On any other statement the attribute is `unsupported-yet`, by CHK-39, a `loop:` among them: `@max_iterations(n) while true:` says the same.
* **CHK-375** An `if` with an `else` stands where a value is expected ([AST-154](../syntax/ast.md#if-and-else)), and runs the branch its condition takes and no other ([why](why/checking.md#chk-375)).
  Its condition is a `bool` by CHK-114, and its branches are judged as the arms of a `case` expression are, by CHK-164 to CHK-168: each produces a value of its one type or exits.
  In the flat tree it is the block of CHK-170 around an `if`, so a branch under a non-uniform condition is in non-uniform control flow (CHK-284).

```sgl
fun falloff(d: float, steps: int) -> float:
    if d <= 0.0 => return 0.0
    let mut w = 1.0
    for i in 0 ..< steps:
        w *= d
        if w < 0.125 => return 0.0
    return w
```

An `if` that is a value runs one branch, where `select` runs both.

```sgl sketch
let y = if c => 1.0 else 2.0
let w = if x > 0.0 => sqrt(x) else 0.0     // sqrt runs only where x > 0
```

## Case

* **CHK-153** `case value:` evaluates `value`, the **scrutinee**, and runs the first arm whose pattern matches it.
* **CHK-154** A pattern is an expression of the scrutinee's type, and it **matches** when `scrutinee == pattern` ([why](why/checking.md#chk-154)).
* **CHK-155** The scrutinee is of a type whose `==` resolves by CHK-70 to CHK-73, which an enum's does by CHK-149; one that does not is `no-matching-overload` at the arm.
* **CHK-156** `_` is a pattern that matches anything, and the arm that carries it is the **default**.
* **CHK-157** `a or b` in a pattern is a list of patterns, and the arm matches when any of them does; the `or` of CHK-116 is not involved and its operands are no `bool`s.
* **CHK-158** A pattern is evaluated only where it is reached, so a pattern behind the one that matched is never evaluated ([evaluation](evaluation.md#case)).
* **CHK-159** A `case` is **exhaustive** when it carries a `_`, or when its scrutinee is an enum and its patterns are constant cases that together name every case of it.
  A `@bitflags` enum (CHK-321) is the exception: a value of it may be several cases or none, so only a `_` makes a `case` over it exhaustive.
* **CHK-160** A `case` that is not exhaustive is the normal error `non-exhaustive-case`; its detail names the cases nobody matched, or says that a `_` is needed ([why](why/checking.md#chk-160)).
* **CHK-161** Two constant patterns of one `case` that name one case is the normal error `duplicate-case-pattern`, at the later arm.
  Two patterns that are equal expressions are not compared: what they hold is known at run time and not here.
* **CHK-162** An arm behind a `_` never runs: it is the warning `unreachable-code`, once per `case`.
* **CHK-163** A `case` that stands as a statement has arms that produce no value.
* **CHK-164** A `case` that stands as an expression has one type, and every arm produces a value of it or exits.
* **CHK-165** An arm **exits** when its body exits by CHK-123, which is what lets `_ => return black` stand where a value is expected.
* **CHK-166** The type of a `case` expression is the one the context expects where there is one, and the type of the first arm that produces a value otherwise.
* **CHK-167** An arm whose value is of another type is `type-mismatch`, reported at the arm.
* **CHK-168** An arm of a `case` expression that neither produces a value nor exits is the normal error `missing-value-in-arm`.
* **CHK-169** A `case` statement whose every arm exits makes its own statement list exit, by CHK-123.
* **CHK-170** An arm's body is a block named after the `case`, as CHK-133 names the block of an inlined call.
  `=> value` leaves it with that value, a `=>:` block leaves it with its `yield`, and the block is EVAL-29's construct in both.

```sgl
fun shade(kind: light_kind, base: float) -> float:
    let weight = case kind:
        .point => 1.0
        .spot or .sun => 0.5
        _ => return 0.0
    return base * weight
```

## Returning

* **CHK-121** A function without `-> T` returns `void`, exactly as one with `-> void` does: its `return` carries no value or a `void` one.
* **CHK-122** An arrow body without a written return type returns what its expression is: the function's return type is the type of that expression.
  A block body without `-> T` still returns `void`, by CHK-121.
* **CHK-123** A statement list **exits** when it holds a `return`, a `break` or a `continue`, an `if` with an `else` whose every branch exits, or a `loop:` that holds no `break` of its own.
  So does an exhaustive `case` (CHK-159) whose every arm exits.
* **CHK-124** A `while` and a `for` never make their list exit, whatever their condition is ([why](why/checking.md#chk-124)).
* **CHK-125** The body of a function that returns a value exits, or it is the normal error `missing-return`.
* **CHK-126** A statement that follows an exit in its list never runs: it is the warning `unreachable-code`, once per list.

This one is `missing-return`: where `x` is at least 0.5, its body ends without a `return`.

```sgl
fun grade(x: float) -> float:
    if x < 0.5 => return 0.0
```

## Calls of the program's functions

* **CHK-127** A call of a function that is no `@builtin` is defined by **substitution**: it means the callee's body, with each parameter standing for its argument ([evaluation](evaluation.md#calls)).
* **CHK-128** Every call is inlined, so no function of the program reaches a target.
* **CHK-129** Each function body is checked once, on its own, whether or not anything calls it ([why](why/checking.md#chk-129)).
* **CHK-130** A function that calls itself, directly or through others, is the normal error `recursive-call`.
  It is reported once per loop, at the call that closes it, and its detail names the loop: `a -> b -> a`.
* **CHK-131** Bindings are an effect: a call needs every binding of the callee's list in the caller's list, or it is `binding-not-listed` at the call.
  So what a function reads is listed by whoever calls it, up to the entry point ([why](why/checking.md#chk-131)).
* **CHK-132** An entry point has a flat tree when its own body and the body of every function it reaches checked without an error, recursion included.
* **CHK-133** An inlined call is a block named after its callee, and two inlines of one function share no local: each gets its names from the mint.
* **CHK-134** `mut self`, a nested function, an anonymous `fun`, an arrow lambda with a block body, and a function name outside an argument, `let f = halve`, are `unsupported-yet`.
  A mut parameter is CHK-315, and a function handed to a parameter of function type CHK-318.

## Generics

A generic body is checked again for each list of arguments a call binds, and its names mean what they mean where it is written.
A call deduces what each parameter stands for, and inlining writes that in its place, so no emitter meets one.

* **CHK-338** `fun f[A, B](…)` declares type parameters, which its signature and its body may name ([why](why/checking.md#chk-338)).
  The body is checked once with them open, and there only its names are judged: `unknown-name` and `wrong-kind-of-name` are reported, and nothing else.
  A call that binds every one of them to a closed type checks the body again with what they stand for, which is an **instance**; one list of arguments is one instance.
  A name in an instance means what it meant where the body is written; only its types and the overloads it calls follow the arguments.
  An error an instance finds is reported at its line in the body, with a note for each instantiation that reached it, `in f[int], instantiated here`.
  The same error found by another instance is reported once.
  An inferred result (CHK-122) is each instance's own.
  A generic function of the program that nothing instantiates is the warning `generic-not-instantiated`, since only its names were checked.
  A bare `T`, and `T: type`, is a type parameter; `n: int` is a **value parameter**, of `int`, `uint`, `bool`, `float` or an enum.
  A value parameter is a value of its type in the body, and in an instance the constant it stands for; its name in a type position is `wrong-kind-of-name`.
  Nothing deduces a value parameter yet, so a call states it (CHK-340).
  A parameter may have a default of its kind, `[T = float]` or `[n: int = 4]`, which may name a parameter before it, `[T, U = T]`.
  A type parameter in scope hides every type of its name, and one with an attribute is `unsupported-yet`.
  It hides every other symbol of its name too, so its name as a value or before a dot is `wrong-kind-of-name`, but as an operand of a type comparison (CHK-429).
  A call of it, `T(x)`, is a call of what it stands for in each instance: `float(x)` where `T` is `float`.
  An entry point with type parameters is `wrong-kind-of-name`, since the GPU hands it values of known types.
* **CHK-339** `struct name[A, n: int]:` declares a **generic struct**, over parameters its members may name, declared as a function's are (CHK-338) ([why](why/checking.md#chk-339)).
  `name[T, 4]` in a type position is an **instance**, and two mentions of one instance are one type.
  It takes one argument per parameter: a type for a type parameter, and for a value parameter one in scope or a constant.
  That constant is a literal or a const of the parameter's type, `-1.5` and `2u` among them, and for an enum one a case, `.add` too.
  Trailing parameters with a default may be left out, `box[int]` for `box[int, 2]`.
  Another count is `wrong-kind-of-name`, and an argument of the other kind `wrong-kind-of-name` or `invalid-constant-argument`.
  `T[n]` over an `int` value parameter is an array whose length each instance says; elsewhere a length is a constant (CHK-285).
  An instance's members are the template's with each argument for its parameter, and a function of the template's type scope serves every instance.
  Such a function is generic over the template's parameters, which its signature and its body may name as their own: `fun ring.capacity(self) -> int => n`.
  The bare name in a type position is the template itself, open in its parameters, which a call deduces as it deduces a type parameter.
  So the constructor mirrors the parameters: `pair(1, 2.5)` is a `pair[int, float]`, and an array's length binds the value parameter its type names.
  `name[T, 4](…)` constructs that instance, whose parameters the call then needs no argument to say.
* **CHK-530** A struct of a module named as an instance of a generic struct of that module the host sees is named is `duplicate-declaration` ([why](why/checking.md#chk-530)).
  That is `struct pair_float` beside a binding that holds a `pair[float]`.
  The program's and a module's struct clash whether or not the host sees it, and a prelude struct only where it does, as a binding holding `triangle_hit` does.
  Two or more such instances of one module named alike, `pair[a_b]` and `pair_a[b]`, are one `duplicate-declaration`, and a struct of that name is one more.
  The name is EMIT-179's, and the detail names every instance as the program does, its arguments' modules too: `pair[b]` and `pair[view.b]`.
  A report stands on the program's side, never in the prelude.
  A struct the program or a module declares is reported at its name.
  Anything else is reported at the last instance's template where the program or a module declares one, and otherwise at the declaration that shows that instance to the host.
  The host sees an instance where a binding's member, constant or buffer element, an `@vertex struct`, a payload or attributes holds it, or a struct one of them holds does.
  A payload is an entry point's (EMIT-269), a ray set's ray type's or a callables table's parameter, and attributes are EMIT-270's `A`.
  Every such instance is closed; an open one, `pair[T]` in a generic function, one only the prelude makes, and one a body only holds in a local are not counted.
  The program's own module and the prelude are one module here, and a struct of another module than the template's is named apart (EMIT-268), so it stays allowed.
* **CHK-340** A call of a generic function binds each type parameter from its arguments, then from where the call stands.
  A call may state generic arguments first, by position or by name as call arguments are: `f[float](x)`, `f[.B = int](x)`, `blur[3](c)`.
  Each is a type, or a constant `int`, `uint`, `bool` or `float` for a value parameter; two constants are one argument when their bits are, with every NaN one.
  An enum argument is a case that names its enum, `mode.add`, or a const holding one, since a leading dot's enum is said by a parameter not chosen yet.
  A candidate they do not fit is pruned before anything is deduced: one with fewer type parameters than positional arguments, or none of a name given.
  So is one where an argument meets a parameter of the other kind, or a value parameter of another type.
  An argument whose parameter's type names a type parameter binds it to the argument's type exactly.
  Two arguments that bind one parameter to two types leave the candidate unmatched, and the call is `no-matching-overload`.
  A function and a literal are bound last, since what they meet depends on the rest: a lambda takes the parameter types the call bound, and its result binds what they left.
  A number fits a set of types, so it binds nothing another argument bound, and must fit what that argument bound.
  A type parameter only numbers meet is bound to a type all of them fit: the one expected where the call stands, else `float` where one of them is written as a float, else the first one's type.
  What is still unbound is bound from the type expected where the call stands (CHK-82), then from its default in declaration order.
  A type parameter nothing binds is `no-matching-overload`, whose detail names it.
  A parameter only numbers meet takes its default before a number's own type, where every number there fits it: `f[T = float](x: T)` makes `f(1)` a float.
  Every instance an inlined body names exists before the first entry point is flattened.
* **CHK-429** `A == B` and `A != B` compare two types where either operand names one: a type parameter, a struct, an enum, a builtin type, an instance, `scalar_of[T]`.
  The other operand names a type too, or it is `type-mismatch`, and the comparison is a `bool`.
  In an instance it is the constant its arguments make it, which a `const if` decides on (CHK-430): `const if T == float:`.
  Two mentions of one type are equal, and so are two instances of one generic struct whose arguments are (CHK-339).
* **CHK-341** `undefined()` in the prelude is a value of the type of the parameter it meets, and binds no type parameter ([why](why/checking.md#chk-341)).
  It is also the value of a `let mut` with a written type, which then is that local.
  It is a local declared and never assigned, which nobody may read: the interpreter reads it as zeroes, and a target reads what its local holds.
  `report.none()` is the use it exists for: a report with no hit has attributes of the report's type and no value.

```sgl
fun apply[A](x: A, f: (A) -> A) -> A => f(x)

fun twice[A](x: A, f: (A) -> A) -> A => apply(apply(x, f), f)

fun bumped(n: int) -> int => twice(n, x => x + 1)
```

No float shifts, so the instance for `float` must never check the `else`, and by CHK-430 it never does.

```sgl
fun halved[T](x: T) -> T:
    const if T == float:
        return x * 0.5
    else:
        return x >> 1

fun both(a: float, b: int) -> float => halved(a) + (halved(b) as float)
```

## Inferred results and dropped values

* **CHK-135** A function whose return type is inferred by CHK-122 has its body checked as part of compiling it: for such a function the body belongs to the signature ([why](why/checking.md#chk-135)).
* **CHK-136** So needing such a function from inside its own body, directly or through other inferred functions, is `dependency-cycle` by CHK-18.
  One written return type on the loop makes it the `recursive-call` of CHK-130.
  A call does not need an overload whose parameter types cannot take it, since parameters are known before a result is: an overload set stays usable from inside one of its inferred members.
* **CHK-139** An arrow body whose expression is `void`, such as a call of a function that returns `void`, makes its function return `void` by CHK-122.
* **CHK-137** A call that stands as a statement is evaluated and its value dropped, whatever it calls; any other expression as a statement is `unsupported-yet` ([why](why/checking.md#chk-137)).
  In the flat tree it is an `eval` of the call, and a call of a function that returns `void` is the block of CHK-133 as a statement.

```sgl
fun make_mvp(model: mat4){frame} => frame.proj * frame.view * model
```

## The files of the prelude

* **CHK-138** The prelude has four files, in this order: `builtins.sgl`, `core.sgl`, `raytracing.sgl` and `tessellation.sgl` ([why](why/checking.md#chk-138)).
  The builtin registry generates the first, and the other three are written by hand.
* **CHK-140** The text of `builtins.sgl` that is checked is generated in memory, and the committed file is byte for byte the same, so a diagnostic's line and column are right in it.
* **CHK-141** Every record of the registry carries its declaration as SGL source, and that text goes through the same parser as any other: the registry has no second signature language.

## Diagnostic kinds

Every kind below is a normal error by [DIAG-4](../syntax/diagnostics.md#rules), except some warnings.
They are `unreachable-code`, `no-effect`, `unused-require`, `pixel-stage-ignores-view`, `needless-nonuniform` and `unroll-too-long`.
`generic-not-instantiated`, `nan-test-at-fast`, `workgroup-wastes-lanes` and `early-depth-keeps-discarded` are warnings too.
A diagnostic of this pass has a kind, a file, a byte span in that file, and a detail.

| kind | reported by |
|---|---|
| `unsupported-yet` | CHK-540, CHK-541, CHK-543, CHK-549, CHK-8, CHK-61, CHK-134, CHK-213, CHK-237, CHK-291, CHK-299, CHK-307, CHK-314, CHK-321, CHK-329, CHK-333, CHK-338, CHK-339, CHK-344, CHK-346, CHK-347, CHK-350, CHK-352, CHK-353, CHK-357, CHK-366, CHK-374, CHK-381, CHK-383, CHK-387, CHK-389, CHK-397, CHK-431, CHK-432, CHK-434, CHK-516, CHK-522, CHK-523, CHK-526, CHK-524, CHK-525, CHK-450, CHK-453, CHK-454, CHK-538, CHK-555, CHK-571, CHK-574 |
| `member-not-allowed-here` | CHK-490 |
| `duplicate-declaration` | CHK-552, CHK-540, CHK-543, CHK-12, CHK-28, CHK-241, CHK-347, CHK-351, CHK-530 |
| `dependency-cycle` | CHK-18, CHK-136 |
| `unknown-module`, `use-of-own-module` | CHK-347 |
| `module-cycle` | CHK-349 |
| `unknown-name` | CHK-24, CHK-62, CHK-245, CHK-330 |
| `wrong-kind-of-name` | CHK-546, CHK-547, CHK-24, CHK-54, CHK-79, CHK-237, CHK-247, CHK-199, CHK-200, CHK-202, CHK-203, CHK-205, CHK-279, CHK-285, CHK-286, CHK-292, CHK-296, CHK-297, CHK-299, CHK-300, CHK-315, CHK-317, CHK-320, CHK-338, CHK-339, CHK-347, CHK-368, CHK-372, CHK-373, CHK-374, CHK-390, CHK-536, CHK-538, CHK-539 |
| `padding-not-stated` | CHK-532 |
| `indexing-not-stated` | CHK-538 |
| `unexpected-keyword` | CHK-315 |
| `default-not-allowed-here` | CHK-316 |
| `missing-type` | CHK-26 |
| `unknown-builtin` | CHK-31 |
| `expected-body` | CHK-32, CHK-236 |
| `opaque-struct-needs-builtin` | CHK-34 |
| `invalid-attribute-arguments` | CHK-546, CHK-547, CHK-548, CHK-36, CHK-39, CHK-204, CHK-208, CHK-211, CHK-212, CHK-220, CHK-231, CHK-267, CHK-403, CHK-292, CHK-293, CHK-301, CHK-304, CHK-384, CHK-369, CHK-370, CHK-371, CHK-431, CHK-435, CHK-480, CHK-522, CHK-526, CHK-538, CHK-564, CHK-571, CHK-576, CHK-581 |
| `binding-not-listed` | CHK-45, CHK-131, CHK-228 |
| `as-precedence` | CHK-411 |
| `type-mismatch` | CHK-552, CHK-541, CHK-542, CHK-52, CHK-56, CHK-77, CHK-112 to CHK-118, CHK-121, CHK-167, CHK-210, CHK-214, CHK-219, CHK-236, CHK-243, CHK-275, CHK-276, CHK-279, CHK-281, CHK-287, CHK-329, CHK-344, CHK-362, CHK-375, CHK-392, CHK-429, CHK-433, CHK-434, CHK-558 |
| `not-assignable` | CHK-546, CHK-112, CHK-236, CHK-316, CHK-352, CHK-367, CHK-514, CHK-536, CHK-539 |
| `read-before-assignment` | CHK-55 |
| `missing-return` | CHK-125, CHK-236 |
| `unreachable-code` | CHK-126, CHK-162, CHK-430, CHK-551 |
| `no-effect` | CHK-225 |
| `nan-test-at-fast` | CHK-436 |
| `non-finite-at-fast` | CHK-563 |
| `early-depth-keeps-discarded` | CHK-566 |
| `workgroup-wastes-lanes` | CHK-521 |
| `recursive-call` | CHK-130 |
| `recursive-trace` | CHK-332 |
| `unknown-member` | CHK-64, CHK-147, CHK-152, CHK-279, CHK-329, CHK-385, CHK-488, CHK-542, CHK-543, CHK-557 |
| `no-matching-overload` | CHK-71, CHK-155, CHK-316, CHK-340, CHK-329, CHK-344, CHK-365, CHK-366, CHK-367, CHK-392, CHK-396, CHK-433, CHK-434, CHK-458, CHK-550, CHK-553, CHK-558 |
| `non-exhaustive-case` | CHK-160, CHK-551 |
| `overlapping-cases` | CHK-546 |
| `query-escapes` | CHK-554 |
| `query-traversal-misplaced` | CHK-555 |
| `query-hit-too-early` | CHK-559 |
| `duplicate-case-pattern` | CHK-161 |
| `missing-value-in-arm` | CHK-168 |
| `needs-feature` | CHK-201, CHK-320, CHK-382, CHK-368, CHK-372, CHK-451, CHK-510, CHK-511 |
| `unknown-feature` | CHK-258 |
| `feature-not-declared` | CHK-264, CHK-322, CHK-382, CHK-531 |
| `unused-require` | CHK-265 |
| `pixel-stage-ignores-view` | CHK-515 |
| `generic-not-instantiated` | CHK-338 |
| `stage-not-allowed` | CHK-193, CHK-277, CHK-329, CHK-344, CHK-512, CHK-556 |
| `ambiguous-overload` | CHK-72 |
| `missing-field`, `unknown-field`, `duplicate-field` | CHK-178 |
| `invalid-entry-point` | CHK-87, CHK-88, CHK-89, CHK-93, CHK-581, CHK-271, CHK-273, CHK-276, CHK-294, CHK-301 to CHK-306, CHK-326 to CHK-328, CHK-342, CHK-380, CHK-481, CHK-484, CHK-485, CHK-520, CHK-565, CHK-571 |
| `nesting-too-deep` | CHK-268 |
| `invalid-pipeline` | CHK-175 to CHK-185, CHK-187, CHK-276, CHK-307, CHK-308, CHK-328, CHK-330, CHK-331, CHK-332, CHK-343, CHK-403, CHK-573 |
| `shadows-unshadowable` | CHK-220, CHK-266 |
| `test-captures-runtime-value` | CHK-228 |
| `test-must-end-in-check` | CHK-226 |
| `unmet-expectation` | CHK-232, CHK-267, CHK-403, CHK-577 |
| `member-name-clash` | CHK-238, CHK-386 |
| `literal-not-representable` | CHK-60, CHK-61, CHK-253, CHK-357, CHK-549 |
| `call-spelling` | CHK-256 |
| `literal-conversion-result` | CHK-85 |
| `literal-needs-type` | CHK-257, CHK-313 |
| `shift-out-of-range` | CHK-270, CHK-452 |
| `constant-without-value` | CHK-311 |
| `empty-inclusive-range` | CHK-579 |
| `constant-not-representable` | CHK-312, CHK-396 |
| `missing-sampler` | CHK-279 |
| `invalid-constant-argument` | CHK-280, CHK-285, CHK-299, CHK-309, CHK-378, CHK-389, CHK-425, CHK-426, CHK-433, CHK-553, CHK-578 |
| `non-uniform-control-flow` | CHK-282, CHK-298, CHK-374, CHK-377, CHK-379, CHK-431 |
| `non-uniform-index` | CHK-300, CHK-401 |
| `needless-nonuniform` | CHK-300, CHK-401 |
| `unproven-index` | CHK-300 |
| `mixed-index` | CHK-401 |
| `uniform-index-varies` | CHK-400, CHK-401 |
| `non-uniform-per-draw` | CHK-393 |
| `invalid-option` | CHK-354 |
| `unroll-too-long` | CHK-389, CHK-578 |
| `invalid-target-text` | CHK-427, CHK-428, CHK-432, CHK-522, CHK-529 |

## Open

* Whether `@builtin` is allowed outside the prelude; today it is.
* Whether a builtin's declaration is checked against its record beyond the key; today its result type and its attributes are not.
* Whether a pattern may bind a name, which is the pattern language of [patterns](../incubator/patterns.md) and the thing that would make exhaustiveness a real analysis.
* Whether an enum reaches `int` through a cast, and what an `int` that names no case then is ([enum futures](../incubator/enum-futures.md)).
* Where a leading dot is resolved beyond a `case` scrutinee: a parameter, a field and a return type each expect a type too.
* Whether the bindings of a flat entry point are the ones its list names or the ones its body reads.
* How a splatted value reads in the emitted text once a target can take the vector whole.
* Whether a `case` over a constant scrutinee drops the arms it does not take, as CHK-356 drops a branch.
* Whether a resource parameter takes a member of a narrower access, as a builtin's pattern does (CHK-207), rather than of exactly its type.
* Whether `workgroup_uniform_load` takes an element of a workgroup array at a uniform index.
* Whether `@subgroup_size` is uniform.
* Whether a value loaded through an element a `nonuniform` index picked is non-uniform — it counts as uniform today, which is a soundness hole of the same kind.
* Whether a function no entry point reaches is judged on its own, its parameters unproven, once a module has an interface its callers are checked against (CHK-402).
* Whether a ray query's committed hit may assume that traversal finds one ray's hits the same way in every lane.
