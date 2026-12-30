# Evaluation

*Tracer: deliberately thin.*

What a flat tree means: the abstract machine that runs the **structured form** of a [flat tree](checking.md#the-flat-tree).
The rules are about the tree, and [Calls](#calls) and [From the source](#from-the-source) say which tree a program is.
`sgl::check::interpret` is this machine, and the tests run every rule below through it.
Back to the [semantics](_index.md); the reasons are in [why/evaluation.md](why/evaluation.md).

A listing here is the dump of a flat tree, shortened: a label is `$name`, and a type follows ` : `.

## The machine

* **EVAL-1** The machine runs one entry point on one value of its parameter and one value per listed binding.
* **EVAL-2** A run has a **result**, which is the value the entry point returns, and a **trace**, which is every printed value in the order the prints ran.
* **EVAL-3** The result and the trace are the whole **behaviour** of a run; nothing else about a run can be observed.
* **EVAL-4** Two trees **behave the same** when every input gives them the same result and the same trace.
* **EVAL-5** An implementation may produce anything that behaves the same as the structured form: this is the **as-if rule** ([why](why/evaluation.md#eval-5)).
* **EVAL-6** A `float` is a 32-bit IEEE number, an `int` is 32 bits, signed, and a `bool` is true or false.
  An `int`'s sum, difference, product, negation, `abs` and left shift overflow as EVAL-150 says, and a `uint`, 32 bits unsigned, wraps.
  That is a float's exact meaning, which the interpreter computes; on a GPU an entry point's `@float` level licenses a target to depart from it (CHK-435).
  At `.fast` a target may assume no NaN or infinity arises, ignore the sign of zero, reassociate, contract into a fused multiply-add, divide through a reciprocal and flush denormals.
  Wherever it may contract, it may also keep a half's result at a float's precision rather than round it to a half (EVAL-96), as a fused multiply-add keeps its product unrounded.
  `.specials` keeps NaNs, infinities and signed zeros, `.precise` keeps the order of evaluation as well, and `.ieee` keeps denormals too.
  At every level a builtin is as precise as its target states, and a float `%` departs from its meaning as EVAL-83 says, whatever the target's own remainder.
  Folding constants is EVAL-153's.
* **EVAL-153** A fold of a float operation whose operands are constants gives a value its float level lets a target give ([why](why/evaluation.md#eval-153)).
  A form is a lower bound on precision: a fold may be more precise than a target, never less.
  At `.ieee` a fold is each operation as one IEEE operation of its own type, a `half`'s, a `float`'s or a `double`'s, in the program's order.
  Each is rounded to nearest, ties to even, its denormals kept, and fused into a multiply-add only where the program calls `fma`.
  So the folded value is the one an IEEE execution computes, and `.ieee`'s bits are a reference.
  At `.precise` a fold may compute so, or more precisely, the exact value included, and round once to nearest; `.specials` and `.fast` are as free, and may do what EVAL-6 licenses them besides.
  So `.precise`'s bits are no reference: they may differ between a loop kept and the same loop unrolled (CHK-414), and between versions of SGL as folding improves.
  An operation IEEE 754 fixes the result of folds alike at every level: `+`, `-`, `*`, `/`, a negation, `sqrt`, `fma`, `abs`, `floor`, `ceil`, `trunc`, `round`, `min`, `max`, `sign` and a conversion.
  The zero `min` and `max` give of two zeros of different sign, and `sign` of `-0.0`, SGL does not state, and targets differ there: such a call runs on the target.
  One IEEE 754 has no operation for has no IEEE value: a target computes it only as precisely as it states, at every level.
  That is `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sinh`, `cosh`, `tanh`, `exp`, `exp2`, `log`, `log2`, `inverse_sqrt` and `pow` of its exponential form.
  A fold of one of a `float` or a `half` may give any value within that precision, rounded to its type right after the call, at every level, `.ieee` included.
  What uses its value folds as above, so at `.ieee` `exp2(24.0) + 1.0 + 1.0` is 2^24 as a float, each sum rounded.
  SGL folds them through its soft maths: f64 within 2^-44 of the exact value, relative, rounded once, so within 0.5 + 2^-20 of the float's or the half's last place.
  That is inside what each target states, D3D's 2^-21 relative and Vulkan's 3 ULP or more of `exp` and `log`, and 2^-11 absolute or more of `sin` and `cos`.
  The soft maths is f64 arithmetic alone, so every host folds the same bits; no route promises a transcendental's last bit equal to another's, at any level.
  The soft maths does not keep a zero's sign, so a call whose result's sign follows a `-0.0` runs on the target.
  That is `sin`, `tan`, `asin`, `atan`, `sinh` and `tanh` of `-0.0`, `atan2` of a `y` of `-0.0` and `pow` of a base of `-0.0`; `cos(-0.0)` is 1 and folds.
  A fold computes in IEEE 754's default environment, whatever rounding or flushing of denormals the host's thread set.
  A fold makes and reads no NaN and no infinity: a named one stays the constant it is (CHK-563), and arithmetic that gives one from constants is CHK-312's error.
  The check pass's literals (CHK-394) and F1 (LEGAL-58) fold the one tree every route is written from, so a constant they fold is one value on every route, the interpreter's included.
* **EVAL-96** A `half` is a 16-bit IEEE number, and a `short` and a `ushort` are 16 bits, signed and not (CHK-381).
  An operation of them computes as its 32-bit family does and rounds its result once: a half to nearest, ties to even, and a `ushort` to its low 16 bits, so it wraps.
  A `short` sum, difference, product, negation, `abs` or left shift outside the shorts overflows as EVAL-150 says, and every other result of a `short` is a short.
  Its `/` and `%` have no value where EVAL-84 says so: a zero divisor, and the most negative short divided by -1.
  So `+`, `-`, `*`, `/` and `sqrt` of halves are exactly binary16's own, and a builtin of several steps, such as `mix` or `dot`, rounds once where a GPU may round each step.
  At `.fast` and `.specials`, the levels that may contract, a GPU may skip a half's rounding and carry a float's precision instead, an operation's and a conversion's alike.
  Apple's compiler does under Metal's fast math, and Mesa and NVIDIA's vulkan driver take `(x as half) as float` for `x`.
  A float converted to a half, `x as half`, rounds once either to nearest, ties to even, or toward zero: whichever its target does.
  D3D converts to another float format toward zero, and Vulkan leaves a conversion's rounding to the device, so no target promises nearest; the interpreter rounds to nearest.
  `pack_half2x16` converts each lane the same way, and a target rounds every lane of every pack one way: NVIDIA's dx12 truncates there though its `x as half` does not.
  At `.precise` and `.ieee` it is a half either way, and a result no half holds is no conversion.
* **EVAL-108** A double's rounding functions are exact, and a zero they give keeps the sign of the argument: `trunc(-0.5)` is -0.0 (CHK-458).
  `round` takes a tie to the even neighbour, and `fract(x)` is `x - floor(x)`.
  `sqrt` is the double nearest the root on the interpreter, and within one ULP of it on dx12; `inverse_sqrt` is `1 / sqrt(x)` there, and within two ULP on dx12.
  On vulkan both are GLSL.std.450's, which Vulkan bounds only as a float's: `inverse_sqrt` within two ULP of a float, and `sqrt` as `1 / inverse_sqrt(x)` (EMIT-256).
  The roundings are exact on the interpreter and on dx12, and Vulkan states its as correctly rounded.
  Each other function is its formula, every step rounded to a double: `mix` is `a * (1 - t) + b * t`, `dot` sums from the first component on, and `normalize(v)` is `v * inverse_sqrt(dot(v, v))`.
  `smoothstep` whose low edge is not below its high one has no value, as of a float.
  An entry point's float level (CHK-435) licenses for a double what it licenses for a float: at `fast` a GPU may read a subnormal as a zero, and `fract` of a NaN or an infinity has no value it keeps.
  `sqrt`, `inverse_sqrt`, `is_nan` and `is_inf` read a NaN and an infinity from the bits at every level.
* **EVAL-146** `fma(a, b, c)` of halves, floats or doubles, and of their vectors per component, is `a * b + c` rounded once to its type, to nearest, ties to even.
  The interpreter computes it from the exact value, so a half's rounds straight to a half and never to a float on the way.
  A NaN and an infinity are IEEE's: an infinity times a zero is a NaN, and a finite product plus an infinity is that infinity, however large the product.
  On a GPU it is as precise as its target states (EVAL-6), and EMIT-254 says which round once: a target may round the product first.
* **EVAL-104** A `long` and a `ulong` are 64 bits, and a `double` is a 64-bit IEEE number, each operation rounded once to nearest, ties to even (CHK-450).
  A `ulong`'s arithmetic wraps, and a `long`'s overflows as EVAL-150 says.
  Their bits work as EVAL-86 says of 32, a shift using the low six bits of its count.
  An integer `/` and `%` of them have no value where EVAL-84 says so of an `int`: a zero divisor, and the most negative long divided by -1.
  A conversion that has a 64-bit side converts the value exactly where the other side holds it: an `int` sign-extends, a `uint` zero-extends, and a `long` to an `int` keeps its low 32 bits.
  A double to a float rounds once; a float to a double is exact.
* **EVAL-83** An integer `/` truncates toward zero, and `%` is what it leaves, with the sign of its left operand: `-7 / 2` is `-3` and `-7 % 3` is `-1`.
  A float `%` is the remainder `a - b * trunc(a / b)` leaves in exact arithmetic, which a float always holds, with the sign of `a` the same way, a zero's included: `-7.0 % 7.0` is -0.0.
  It is a NaN where `b` is zero, `a` is infinite or either is a NaN, and `a` itself where only `b` is infinite.
  On a GPU it is EMIT-309's form at its level, which licenses that form's departures.
  At `.fast` and `.specials` those are the formula's own steps, each rounded: a division the target may round by 2.5 ULP truncates to a quotient at most one away while `|a / b|` is below 2^22.
  So there the remainder is up to a whole `b` away, `b` itself among them, and a rounding of `a` more.
  At `.precise` it is exact while `|a / b|` is below 2^22 and `|b|` is at least 2^-102, where no step is a denormal the level may flush.
  Past 2^22 neither keeps a value, and at `.ieee` it is exact.
* **EVAL-86** `&`, `|`, `^` and `~` work on the 32 bits of an `int` or a `uint`, componentwise over their vectors.
  A shift uses the low five bits of its count, `x << 33` of a count computed as 33 is `x << 1`, and `>>` is arithmetic for an `int` and logical for a `uint`.
  `<<` of a `uint` keeps the low 32 bits of the shifted value, and `<<` of an `int` is `x` times 2 to the count, which has no value where an `int` does not hold it (EVAL-150).
  So `-1 << 1` is `-2`, and `1 << 31` of an `int` computed at run time has no value: bits are moved into the sign bit on a `uint`, converted where an `int` is wanted (CHK-197).
* **EVAL-87** A maths builtin has no value where a target leaves its result indeterminate, and a run that reaches one is EVAL-85's `program-error`.
  That is `pow` of a negative base or of zero to a power that is not positive, `asin` and `acos` outside -1 to 1, and `smoothstep` whose low edge is not below its high one.
  It is also `atan2` of a zero `y` and a zero `x`, which HLSL gives as pi / 2 and SPIR-V leaves undefined.
  And it is `clamp` whose `low` is above its `high`, of floats and of integers alike, which MSL leaves undefined and WGSL may answer for floats with the median of the three.
* **EVAL-88** A transcendental builtin is computed to within a few units in the last place of a `float`, and no closer ([why](why/evaluation.md#eval-88)).
  `round` is ties to even, `floor`, `ceil`, `trunc` and `fract` are exact, and a derivative in a run of one lane is 0 (EVAL-144).
  `pow` of an exponent that is an integer from 0 to 256 is EMIT-294's chain of multiplications, each rounded as a target's is.
  `pow` of `-n`, `n + 0.5` or `-(n + 0.5)` is EMIT-300's form at `.ieee`, its chain, root and division each rounded so.
  A rounding that lands on zero keeps the sign of its argument, so `round(-0.4)` is `-0.0`, as a GPU gives it.
  `step(edge, x)` is 1 where `x >= edge` and 0 elsewhere, as HLSL and WGSL define it, so a NaN on either side gives 0.
  A byte of `pack_unorm4x8` and `pack_snorm4x8` is `floor(v + 0.5)` of the scaled value, WGSL's formula, which HLSL's text writes too.
  The scaled value, the clamped lane times 255 or 127, and its sum with 0.5 are float arithmetic like any other.
  The interpreter rounds each to a float, and at `.fast` a target may fuse them into one multiply-add instead (EVAL-6).
  The byte is the same either way, so the interpreter's byte holds on fused and unfused targets alike ([why](why/evaluation.md#eval-88)).
  Metal does not promise that rounding of a value exactly midway between two bytes, so MSL may take it to the even one.
  A lane that is a NaN has no byte the targets agree on, so its byte is the target's own, and the interpreter's is 0.
* **EVAL-110** `a == b` of two arrays evaluates `a`, then `b`, once each, and is true where every pair of elements compares equal.
  It compares in order and stops at the first that does not, and `a != b` is its negation.
  So an array holding a NaN differs from itself.
* **EVAL-99** `mat4(c0, c1, c2, c3)` is the matrix whose column `i` is `ci`, so its leaves are the four columns one behind the other, as a binding's bytes are.
* **EVAL-109** `a + b` and `a - b` of two matrices of one type, `-m`, and `m * s` or `s * m` of a matrix and a float act on each element on its own, as float arithmetic does.
  A matrix over a float has no `/`, since WGSL has none.
* **EVAL-98** `determinant(m)` is the determinant of the 4x4 matrix `m`, which its transpose shares, so it does not depend on the layout being column-major.
  It is defined for every argument: a matrix two of whose columns are equal gives 0, and an element that is a NaN or an infinity gives what float arithmetic makes of it.
  A target rounds each of its products and sums, and the interpreter computes in f64 and rounds to float at the end, so the two agree exactly where every step is exact, as with small integers.
* **EVAL-89** A `discard` ends the run with no result, as the status `discarded`: nothing after it runs, and nothing it would have printed or stored after it happens.
* **EVAL-84** An integer `/` or `%` by zero, and the most negative `int`, `short` or `long` divided by `-1`, have no value ([why](why/evaluation.md#eval-84)).
  A run that reaches one has no behaviour past it.
* **EVAL-150** A signed integer overflow has no value, as EVAL-84's operations have none ([why](why/evaluation.md#eval-150)).
  That is a sum, a difference, a product, a negation, an `abs` or a left shift of an `int`, a `short` or a `long` whose exact value its type does not hold, componentwise over their vectors.
  A left shift's exact value is `x` times 2 to the count, the count being the low bits EVAL-86 and EVAL-104 use.
  So `-x` and `abs(x)` of the most negative value have none, and neither has `x << 31` of an `int` `x` other than 0 and -1.
  So a target may compile it on the assumption that none arises, as C and HLSL do: `x + 1 > x` may be true for every `x`.
  A `uint`, a `ushort` and a `ulong` wrap, and code that means to wrap computes in one and converts, whose bits stay (CHK-197): `((a as uint) + (b as uint)) as int`.
  An atomic's add and subtract wrap for every integer type (EVAL-93).
  No check finds one yet ([feat-sgl-signed-overflow-checks](../../issues/feat-sgl-signed-overflow-checks.md)).
  The interpreter runs it as the wrapped value rather than as EVAL-85's `program-error`, and no robustness profile guards it.
* **EVAL-7** A struct value is one value per field, in field order.
* **EVAL-64** An enum value is the `int` value of one of its type's cases, and `==` and `!=` over two of them compare those `int`s.
  `bool` is the exception: it is a `@builtin` enum (CHK-218), and its value is `false` or `true`, compared by the prelude's `==`.
* **EVAL-74** A `void` value is the one value of its type: a struct value of no fields, and a field of type `void` adds nothing to a struct value.

## Locals and places

* **EVAL-8** A local holds one value, and every local of an entry point is a different local, whatever list declares it.
* **EVAL-9** `let` declares an immutable local and gives it its value; nothing assigns it afterwards.
* **EVAL-10** `var` declares a mutable local; without a value it holds nothing, and reading it before an assignment is an error of the program.
* **EVAL-11** A declaration that runs again, in a later iteration of a loop, starts the local afresh.
* **EVAL-12** A **place** is a mutable local, a member of a `@workgroup` binding, a member or an array element of a place, or an element of a `mut` buffer.
* **EVAL-13** `place = value` evaluates `value` and then stores it; the members of the place it does not name keep their values.
* **EVAL-14** The expressions a place holds are its indices: each is evaluated once, before the value, the one nearest the local first, and the store goes to the element they named.

## Expressions

* **EVAL-15** Operands and arguments are evaluated **left to right, each exactly once** ([why](why/evaluation.md#eval-15)).
* **EVAL-16** Evaluation is as if every expression were sequenced into single steps: no two operands overlap, and nothing is evaluated twice or skipped, except by EVAL-18.
* **EVAL-17** `not x` evaluates `x`, and a member access evaluates its object.
* **EVAL-18** `a and b` evaluates `b` only when `a` is true, and `a or b` evaluates `b` only when `a` is false.
* **EVAL-19** A construction evaluates its arguments as any call does, by EVAL-80, and so does a literal converted to a struct, which is a call by CHK-81.
  Its value holds one per field, in field order (CHK-102).
* **EVAL-20** A read of a local gives the value it holds at that step, so a read to the left of a write sees the old value.

```raw
(var x : float = (lit 1.0))
(print (call add (local x) (block $v
    (assign (local x) = (lit 10.0))
    (leave $v (local x)) : float)))
```

This prints 11: the left operand is read while `x` is 1, and the block to its right runs after it.

## Effects

* **EVAL-21** An expression **has an effect** when it holds a call of a function that is not `@pure`, or a block that holds a write or a `print`.
* **EVAL-22** The only statement with an effect on the behaviour of a run is `print`, which appends its value to the trace; an `eval` has the effects of its expression and none of its own (EVAL-61).
* **EVAL-23** A call of a function that is not `@pure` appends its result to the trace at the step it runs, which makes its place among the prints observable.
* **EVAL-24** "Has no effect" licenses nothing but skipping work nobody could observe; it never changes what a program means ([why](why/evaluation.md#eval-24)).

## Blocks and exits

* **EVAL-25** `block $b { … }` runs its statements in order, and it is a statement or an expression.
* **EVAL-26** `leave $b` ends the block `$b` from any depth inside it: through `if`s, loops and other blocks, and out of the middle of an expression.
* **EVAL-27** `leave $b value` evaluates `value` first, and a block expression then IS that value.
* **EVAL-28** A block expression whose statements end without a leave has no value, which is an error of the program.
  A `void` block is the exception: it is `void`'s one value however it ends (EVAL-74).
* **EVAL-29** An inlined call, a value block of a `case` arm or a lambda, and a `loop:` with a value are all this one construct ([why](why/evaluation.md#eval-29)).
* **EVAL-30** The body of the entry point is the **root block**, and `leave $root value` returns `value` from the function.
* **EVAL-31** A root block whose statements end without a leave returns nothing, which is an error of the program.
* **EVAL-32** `if c { … } else { … }` evaluates `c` once and runs one of its two lists.

```raw
(let shade : float = (block $search
    (for $rows i in (lit 0) ..< (lit 8)
      (if (call less (local weight) (lit 0.125))
        (then
          (leave $search (local weight)))))
    (leave $search (lit 0.0)) : float))
```

## Loops

* **EVAL-33** `loop $l { … }` runs its statements again and again until something leaves it.
* **EVAL-34** `while $l c { … }` evaluates `c` before every iteration and ends when it is false.
* **EVAL-35** `for $l i in first ..< end { … }` evaluates `first` and then `end`, **once**, before the first iteration ([why](why/evaluation.md#eval-35)).
* **EVAL-36** It runs once per `int` from `first` up to and excluding `end`, and `i` is an immutable local that holds that `int`.
  Bounds that are `uint`s, as a walk's count is (EVAL-102), run it once per `uint` the same way.
* **EVAL-37** `leave $l` ends the loop `$l`, from any depth inside it.
* **EVAL-38** `continue $l` ends the current iteration of `$l` from any depth inside it, and the loop goes on as after any other iteration.
* **EVAL-39** So after a `continue`, a `while` evaluates its condition again, and a `for` takes its next `int`.
* **EVAL-40** A `leave` or a `continue` names a block or a loop that encloses it; a tree where it does not is malformed.

## Case

* **EVAL-65** `case v { … default { … } }` evaluates `v` once and holds it, then tries its arms in order.
* **EVAL-66** An arm is tried by evaluating its patterns in order and comparing each with the held value; the arm is selected at the first that is equal.
* **EVAL-67** A pattern behind the one that selected an arm is not evaluated, and neither is any pattern of an arm behind that one.
* **EVAL-68** So the patterns that run are exactly those up to and including the one that matched, in the order written.
  A pattern with an effect has it where it is reached ([why](why/evaluation.md#eval-68)).
* **EVAL-69** The `default` arm is selected when no other was, and every `case` of the machine has one.
* **EVAL-70** The statements of the selected arm run, and those of every other arm do not.
* **EVAL-71** A `case` is a statement, and a `case` of the source that is a value is the block of EVAL-73.

```raw
(let weight : float = (block $case
    (case (local kind)
      (arm ((lit 0))
        (leave $case (lit 1.0)))
      (default
        (leave $case (lit 0.0)))) : float))
```

## Calls

* **EVAL-45** A call of a function of the program IS the callee's body as `block $callee { … }`, where the call stood.
  It is an expression of the callee's return type, and a statement for a callee that returns `void`.
* **EVAL-46** The arguments are evaluated left to right, each exactly once, before any statement of the body.
* **EVAL-47** A parameter is a value: the callee cannot change it, and the caller's later writes do not reach it.
* **EVAL-48** An argument that is a literal or an immutable local stands wherever its parameter is read.
  Every other argument is bound by a `let` named after its parameter, at the top of the block, in the order EVAL-80 evaluates them.
* **EVAL-49** `return value` of the callee is `leave $callee value`, and its bare `return` is `leave $callee`.
* **EVAL-50** The entry point's own `return value` is `leave $root value`, which a tree of the check pass spells `return`.
* **EVAL-51** Inlining moves nothing: the block stands where the call stood, so EVAL-15 alone says when its statements run ([why](why/evaluation.md#eval-51)).
* **EVAL-52** Every local of an inlined body is a local of its own by EVAL-8, so two calls of one function share none.
* **EVAL-53** A callee that returns a value leaves its block with one on every path ([CHK-125](checking.md#returning)), so a call never meets EVAL-28.
* **EVAL-80** A call evaluates its written arguments left to right, in the order they are written ([why](why/evaluation.md#eval-80)).
  Then it evaluates the default of each parameter left unfilled, in parameter order.
  Its parameters are bound from those values, so it is as if every argument were a `let` in that order and the call read locals alone.
* **EVAL-81** A default is evaluated where its call stands, once per call that leaves its parameter unfilled, and it reads the values bound to the parameters before it.
* **EVAL-82** A call of a builtin evaluates its arguments by EVAL-80 as a call of the program does, and nothing about a target's own order of arguments reaches the program.

```sgl
fun grade(x: float, limit: float) -> float:
    if x < limit => return 0.0
    return x * 4.0

fun graded(a: float) -> float:
    let limit = 0.5
    return grade(a * 2.0, limit)
```

`a * 2.0` is bound, and `limit` stands for itself:

```raw
(let limit : float = (lit 0.5))
(return (block $grade
    (let x : float = (call multiply (local a) (lit 2.0)))
    (if (call less (local x) (local limit))
      (then
        (leave $grade (lit 0.0))))
    (leave $grade (call multiply (local x) (lit 4.0))) : float))
```

## From the source

* **EVAL-54** `let` is `let`, `let mut` is `var`, and `place op= value` is `place = place op value`.
  Its second read of the place goes through the index EVAL-14 evaluated, and evaluates nothing again.
* **EVAL-55** An `if` / `else if` / `else` chain is an `if` whose `else` holds the rest of the chain.
* **EVAL-56** `while`, `for … in first ..< end` and `loop:` are the loops of the same names; `break` is `leave $loop` and `continue` is `continue $loop`, of the innermost loop.
* **EVAL-101** A range `first ..= last` that a `for` runs over holds each `int` from `first` to `last` in increasing order, both included ([why](why/evaluation.md#eval-101)).
  Its `first` must not be past its `last`.
  That is `for … in first ..= last` in every form: a walk of it (EVAL-102), a loop with `@max_iterations` (EVAL-147) and the loops of `@unroll(n)` (CHK-578).
  A range that no `for` runs over, such as a field's `sides: int in 1 ..= 2` (CHK-549), is not this rule's.
  A range whose `first` is past its `last` has no value, as EVAL-84's operations have none: a run that reaches one has no behaviour past it.
  With constant bounds it is the error `empty-inclusive-range` (CHK-579).
  With bounds computed at run time no target tests it: the interpreter reports it (EVAL-151), and the robustness profiles guard it (LEGAL-65, LEGAL-68).
  In `for x in first ..= last`, `x` is each value of the range, one iteration per value.
  Each bound is evaluated once, `first` before `last`.
  It takes no `int` past `last`, so a range ending at the largest `int` runs whole, where `first ..< last + 1` would overflow (EVAL-150).
  So `int.min ..= int.max` runs once for each of the 2^32 `int`s, and `last ..= last` once.
  A `..<` range is unchanged: `first ..< end` with `first` not below `end` runs no iteration (EVAL-56).
* **EVAL-102** A range followed by `.reversed` or `.by(step)` is a walk: its values are the range's in reverse, or every `step`-th from the first, and the two compose in the order written.
  So `(0 ..< 8).reversed` is 7 down to 0, `(0 ..< 8).by(3)` is 0, 3 and 6, and `(0 ..< 8).by(3).reversed` is 6, 3 and 0.
  A walk of `first ..= last` is over a range of EVAL-101, so `(a ..= b).reversed` has no behaviour where `a` is past `b`.
  A walk takes those values however far apart its bounds are ([why](why/evaluation.md#eval-102)).
  So `(-2000000000 ..< 2000000000).by(2)` runs 2,000,000,000 times, and `(2000000000 ..< -2000000000).reversed` none.
  A walk of `first ..= last` is a `for` of a fresh `k` over `0 ..= span`, as EVAL-101 runs it, whose variable is the walk's `k`-th value.
  Its `span`, the index of its last value, is `uint(last) - uint(first)` divided by `step`, `step` being every `by` multiplied, and nothing tests the range.
  A walk of `first ..< end` and step 1 is its range's `for`, in reverse the variable `first + end - 1 - k` of a `k` that runs over the range.
  Any other is tested on its bounds first, and is a `for` of a fresh `k` over `0 ..< count`, whose variable is the walk's `k`-th value.
  Its `count` is `span / step + 1`, where `span` is `uint(end) - uint(first) - 1`.
  `k`, `span` and `count` are `uint`s, since a walk may take more values than an int holds; `k` is an int where its last value is a constant one holds.
  The first value of a walk in reverse and the variable are computed in `uint` and converted, wherever an `int` step on the way could overflow.
* **EVAL-147** A loop with `@max_iterations(n)` (CHK-528) is `for $l k in 0 ..< n` whose body starts by leaving `$l` once the loop is done.
  For a `while` that is `if not c { leave $l }`, so its condition is evaluated before every iteration and never an n+1-th time.
  For a `for` over bounds that are no constants, both are evaluated once into locals, and the variable is `first + k`.
  Its body leaves once `first + k` reaches `end`, or for `..=` once the last value was `last`, so no value past it is computed.
  Over `..=` the range is one of EVAL-101, so its `first` is not past its `last`.
  A `continue` reaches the next `k`, and with it the test.
  With `@unroll(n)` it is CHK-578's two loops, each a `for` over constant bounds whose body starts by leaving it once its trips are run.
  It is a `for` of a fresh `k` over `0 ..< count`, whose variable is `start + k * step`; the bounds are evaluated once, `first` before `last`.
  `count` is EVAL-102's, held to n, so it is an `int`.
* **EVAL-57** A `loop:` that is a value is `block $loop_value { loop $loop { … } }`, and its `break value` is `leave $loop_value value`.
* **EVAL-58** `a < b <= c` is `a < b and b <= c` with `b` evaluated once: each inner operand is bound to a local where it first stands, and read from it after that.
* **EVAL-59** So a chain stops at its first comparison that is false, and evaluates no operand behind it.
* **EVAL-72** A `.name` pattern is the `int` value of its case, an arm with several patterns holds them in the order written, and the `_` arm is the `default`.
* **EVAL-73** A `case` of the source that is a value is `block $case { case … }`, whose arms leave it with their values, as EVAL-57 does for a `loop:`.
  An arm that exits instead leaves nothing, and the block is EVAL-29's construct either way.
* **EVAL-60** `print value` is `print`.
* **EVAL-61** `eval value` evaluates `value` and drops it: what the evaluation prints and records happens, in its place, and the value goes nowhere.
* **EVAL-62** A call that stands as a statement is `eval` of the call ([CHK-137](checking.md#inferred-results-and-dropped-values)).
  A call of a function that returns `void` is its block as a statement.
* **EVAL-63** What a builtin function computes is the evaluator of its registry record ([why](why/evaluation.md#eval-63)).
  An evaluator is given the scalars of its arguments and gives the scalars of its result.
  The machine checks the number and the kind of both against the record's parameter and result types, so an ill-typed call is a type error by EVAL-43 and never reaches an evaluator.

## Checks

* **EVAL-75** `check` runs its body, then reads its condition: a false one is recorded with the value of every node that ran, and the run goes on.
  A node that did not run, the right side of an `and` whose left side was false, is recorded as not evaluated.
* **EVAL-76** An `assert` is a `check` that stops the run where it is false.
* **EVAL-103** A message's interpolations are evaluated where it stands, left to right, an `assert`'s beside its condition whether or not it fails.
  Its text is its pieces with each value written between them as a failed check writes it, `float3(1.0, 2.5, -3.0)`, its escapes resolved and `$$` a dollar.
  A `print` records its values and its text; a failed `assert` reports its text with the check.
* **EVAL-77** A run that reaches the end of a function returning `void` ends with `void`'s value, which is how a test and a compute entry point end.
* **EVAL-78** A test passes when its run ends normally, having run at least one check and found none false.
  A false check or `assert`, a run out of fuel, a read of a `var` nothing assigned, and a run that ran no check each fail it.
  A failure is reported as `test-failed`.
* **EVAL-79** A false check is reported narrowed: through `and`, `or`, `not` and a chain to the parts that were false, a comparison with the values of its operands.
  A `not` of a comparison that held reports that comparison's values.

## Errors of the program

* **EVAL-41** A run that reads a `var` holding nothing, or ends a block expression or the root block without a value, has no behaviour.
* **EVAL-42** The as-if rule promises nothing about such a run ([why](why/evaluation.md#eval-42)).
* **EVAL-43** The machine reports each as a status of its own, and a tree that is ill typed or malformed as a type error; it never asserts.
* **EVAL-85** An operation that has no value for its operands, by EVAL-84 and its like, is the status `program-error`, which names the operation ([why](why/evaluation.md#eval-84)).
* **EVAL-90** An index outside `0 ..< length` of an array, or past the end of a buffer, is the status `program-error` as well.
  No target agrees on what one does, and a correct program has none, so no target pays to define it ([why](why/evaluation.md#eval-84)).
* **EVAL-151** A `for` that reaches `first ..= last` with `first` past `last` is the status `program-error` as well (EVAL-101).
* **EVAL-91** A square literal evaluates its elements in the order written, and so does a construction.
* **EVAL-97** A load or store of `bytes` at an offset that is no multiple of 4, or reaching a word past the end of the memory, is the status `program-error`.
  No target agrees on a word that straddles two, and EVAL-90 already says why none defines one past the end.
* **EVAL-92** A run holds the memory of each `@workgroup` binding it reaches, from its start, and a read of any part of it nothing was stored to is a `program-error`.
  Each lane holds its own, so a barrier waits for nobody and what a lane stored is all its memory holds (EVAL-142).
* **EVAL-93** An atomic's update names its place first, then evaluates its other arguments, then reads, updates and writes the atomic in one step, giving the value it read.
  The lanes of a run run one after another, so no other update ever falls between (EVAL-142).
  A strong compare-exchange stores `desired` exactly where the value it read is `expected`.
  An atomic's add and subtract of an `int`, a `short` or a `long` wrap, as a `uint`'s do and as every target's atomics do, an exception to EVAL-150 ([why](why/evaluation.md#eval-93)).
* **EVAL-100** A weak compare-exchange that reads `expected` fails spuriously every other time, the first time first: it stores nothing, and gives `exchanged` false.
  Each call of the source counts on its own, wherever it was inlined, and one that reads anything else fails as a strong one does ([why](why/evaluation.md#eval-100)).
  `run_limits::fails_weak_exchanges` false makes every one strong, for a driver that wants none.
  A texel's atomic updates the texel as a buffer's updates its element, and one of an image the run holds no texels of is a `program-error` (EVAL-121).
* **EVAL-94** The bindings of a run are what its driver binds by name, a binding by its name and a member by its own.
  A value is its scalars in field order, 4 bytes each and never padded, and a buffer its elements one after another, each laid out so.
  A member the driver leaves out is zero, a buffer it leaves out is empty, and an acceleration member it leaves out is the empty TLAS.
  A run may leave out a `mut` buffer, which a GPU host never does outside a binding array ([bindings](../bindings.md#access)).
  A store to a `mut buffer` the driver bound as mutable bytes is written back into them when the run ends.
  `bytes` is its words, 4 bytes each, and must be a whole number of them.
  A member name its binding lacks, or bytes that are no whole value or no whole number of elements, fail the test as `invalid-bindings`, and it never runs.
  A texture, an image or a binding array of them is bound as EVAL-120's texels, with its extent, layers, levels and samples; texels that are no whole set of them fail as `invalid-bindings` too.
  A dynamic sampler is bound as the state `sg::sampler` holds.
* **EVAL-95** A trace and a query run their emulated form, over the acceleration pool the driver binds, laid out as sg's webgpu backend lays it out (EMIT-277).
  `acceleration_root(world)` is the root unit the driver gives that member, and `acceleration_pool_load(u)` is unit `u` of the pool.
  A run without a pool reads zero at every unit, so every trace misses and every query meets nothing; a unit past the end of a pool it has is a `program-error`.
* **EVAL-130** A moving instance stands at the ray's `time`: its object-to-world map is its two transforms mixed element by element, `M0 + (M1 - M0) * s`.
  `s` is the time held to 0 to 1, and a NaN time is 0; the ray reaches the instance through that map's inverse.
  A static instance stands still at every time.
* **EVAL-131** A hit or a candidate of a moving instance carries the maps at the ray's time, so `to_world` and `to_object` place a point where the ray met it.
  A native motion trace mixes a matrix as EVAL-130 does, as vulkan's matrix motion and Metal's do; a GPU rounds the mix and the inverse in its own order.
* **EVAL-132** A moving triangle stands at the ray's `time`: each vertex is its two poses mixed, `v0 + (v1 - v0) * s`, with `s` as EVAL-130 has it, and the ray meets the triangle those three make.
  Barycentrics are of that triangle, so a shader that needs an attribute of a moving vertex mixes it by the ray's `time` itself.
  In a moving instance both take the same time.

## Textures

* **EVAL-120** A texture or an image the driver binds is its texels as the shader reads them: a `float4` texel is four floats, and a depth texel one.
  They stand level after level, each layer after layer, slice after slice, row after row, texel after texel, and each texel's samples after one another.
  A cube's layers are its six faces, +x, -x, +y, -y, +z, -z, cube after cube.
  Level `l` is level 0's extent halved `l` times along each axis, and never below 1.
  An image holds the value a store gave it, never its format's encoding: a GPU rounds what it stores to an `rgba8_unorm` texel, and the run does not.
* **EVAL-121** A texture the driver binds nothing to is empty: its size, its levels and its samples are 0, and a read of it is a `program-error`.
  A load's coordinate, level, layer or sample outside the texture is a `program-error` too, as is the size of a level past the last.
  A store to an image writes the texel, which a later load of the run reads, and is written back to the driver's mutable texels when the run ends.
  A run may leave out a `mut` or `out` image, which a GPU host never does outside a binding array, as a buffer under EVAL-94.
* **EVAL-122** A sample's coordinate `u` along an axis of `n` texels is `u * n` in texel space, so texel `i` is centred at `(i + 0.5) / n`.
  A `nearest` filter reads texel `floor(u * n)`, plus an offset.
  A `linear` filter reads `i0 = floor(u * n - 0.5)` plus an offset and `i0 + 1`, weighted by `w = (u * n - 0.5) - floor(u * n - 0.5)`, as `a * (1 - w) + b * w`.
  The axes interpolate in order, x first, then y, then z, each in f32.
  A GPU computes `w` to 8 bits of fraction or a few more, so a test compares a value between texel centres to that precision rather than exactly.
* **EVAL-123** An index outside `0 ..< n` takes the sampler's address mode along its axis: `repeat` is `i mod n`, `mirror_repeat` mirrors every other tile, and `clamp_edge` clamps.
  A static sampler and a file-scope sampler filter as the source sets them; a dynamic one as the driver sets it, and as `sg::sampler`'s default where it sets nothing.
  A sample clamps its layer to the array, as D3D and Vulkan both define it.
* **EVAL-124** A sample's level is its `level`, or from its gradients `log2` of the longer one in texels, plus the sampler's `mip_lod_bias` and a `bias` argument, clamped to `min_lod` and `max_lod`.
  A sample that takes its level from derivatives takes those of its coordinate across the quad (EVAL-144); in a run of one lane they are 0, so it reads the lowest level the clamps allow.
  A level of 0 or below magnifies, and filters by `mag_filter`; above 0 by `min_filter`.
  A `nearest` mip filter reads level `floor(level + 0.5)`, clamped to the levels the texture has; GPUs round a level of exactly a half differently.
  A `linear` one mixes the two levels around it, as EVAL-122 mixes texels.
* **EVAL-149** `t.lod_unclamped(coord, smp)` is EVAL-124's level from the quad's gradients, before the sampler's bias and clamps (CHK-535).
  `t.lod(coord, smp)` is that level clamped to `0` and the texture's last level.
  In a run of one lane there are no gradients, so `lod_unclamped` is the lowest `float` and `lod` is 0.
* **EVAL-125** A comparison sampler reads each texel as 1 where `reference op texel` holds and 0 where it does not, then filters those as EVAL-122 does.
  A gather reads one channel of the four texels a `linear` sample of level 0 weighs, as `(i0, j1)`, `(i1, j1)`, `(i1, j0)` and `(i0, j0)`, the order every target gives.
* **EVAL-126** A cube's direction picks the face of its largest component, z before y before x where two are equal, and the coordinate on that face as Vulkan's table gives it.
  The face is filtered as `clamp_edge`, whatever the sampler's address modes say.
  A GPU filters across a face's edge into the next face, so a sample within half a texel of an edge differs there.
  A multisampled texture is loaded by sample and never sampled.
* **EVAL-127** `t.test_texel(xy, value)` in a test states the texel at `xy` of a texture or an image, at its `level`, `.layer`, `.face` or `.sample`, each 0 where it is left out.
  Of one its driver binds nothing to, the texture grows to the smallest that holds every texel stated so far, and every texel no statement names is zero.
  That is level 0's extent at least `(x + 1) << level` along each axis, and as many levels, layers and samples as the statements name; a cube grows by whole cubes.
  Of one its driver binds, the texel lies inside it or is a `program-error`, and an image's comes back to the driver as a store's does.
  A read sees the texture as stated so far, so a test states before it reads.
* **EVAL-128** `s.test_state(from)` gives the dynamic sampler `s` the state `from` has, a static member, a file-scope sampler or a dynamic one, from there on.
  A static `s` is a `program-error`, since its state is the source's.
* **EVAL-44** A run is bounded by a fuel count, one unit per statement, per expression node and per iteration, and running out is a status as well.

## Lanes

A subgroup operation and a derivative exchange values between invocations, so a test that reaches one runs as several.

* **EVAL-140** A run is one or more **lanes**, each one invocation of one subgroup of that many, and a test runs once per size it needs (CHK-298, CHK-379).
  A test that reaches a subgroup operation outside a quad, `test_lane` or `test_lane_count` runs at every size a target has a subgroup of: 4, 8, 16, 32, 64 and 128.
  One that reaches only derivatives and quad operations runs as one quad of 4 lanes, and every other test as one lane.
  It passes where every size passes, and the first size that does not is the one it reports, with each failure's lane.
* **EVAL-141** `test_lane()` is the lane's index, from 0, and `test_lane_count()` how many lanes the run has, as `@subgroup_invocation_id` and `@subgroup_size` are in an entry point.
  Lanes `4k` to `4k + 3` are a quad, laid out as a pixel quad is: lane `4k + x + 2y` stands at `(x, y)`.
* **EVAL-142** The lanes run one after another, lane 0 first, each from its start to its end.
  They share the buffers, images and samplers the run binds, so a lane sees what the lanes before it stored and nothing of what those after it store.
  A program that races on memory cannot tell that order from any other, and one that does not race has no order to tell.
  Workgroup memory is each lane's own (EVAL-92).
* **EVAL-143** A subgroup operation is given what every lane gave the same call the same number of times before, since every lane reaches it together (CHK-377).
  A reduction combines the lanes in lane order, each step rounded as an operation of its type is, and a scan the lanes below this one, from its operation's identity.
  A broadcast, a shuffle and a quad operation give the value of the lane they name, and zero where it names no lane of the subgroup (CHK-376).
  A lane that reaches a call another does not is a `program-error`, which only a call no uniformity is judged of can do, such as one in a check's condition.
* **EVAL-144** `ddx(v)` is `v` at the quad's `(1, 0)` minus `v` at its `(0, 0)`, and `ddy(v)` at `(0, 1)` minus `(0, 0)`, in every lane of the quad: the coarse derivative, on every target.
  A port from HLSL or GLSL may assume fine derivatives, which these are not: `ddx_coarse` and `ddy_coarse` spell the same, and `ddx_fine` and `ddy_fine` are the per-pixel difference.
  `ddx_fine(v)` is the difference along the lane's own row of the quad, and `ddy_fine(v)` down its own column.
  `fwidth(v)` is `abs(ddx(v)) + abs(ddy(v))`, and a sample that takes its level from derivatives takes `ddx` and `ddy` of its coordinate as its gradients (EVAL-124).
  A run of fewer than four lanes has no quad, and its derivatives are 0.
* **EVAL-145** A run ends as its first lane that does not end normally, in lane order, and normally where every lane does.
  A `discard` ends its own lane, so the run is `discarded` (EVAL-89); a lane after it runs to its end, and reads zero where it exchanges a value with the discarded one.
* **EVAL-148** A driver may give each lane a stage struct of its own, as a pixel quad's four pixels each have their position and varyings, and a lane it gives none takes the run's.
  Each lane's result is kept, in lane order, so a driver running a quad reads all four pixels from one run and their derivatives are those of the quad.
## Open

* Definite assignment: a `let` without a value is what would let a program read a `var` that holds nothing, and the check pass carries none yet.
* Whether `float` arithmetic is exact across targets; the machine computes in `f32`, and a target may fuse or reorder.
* Whether a pattern that has an effect is worth the ordering EVAL-68 has to promise, which a pattern language would make sharper ([patterns](../incubator/patterns.md)).
* Whether a barrier waits for the lanes, which would make workgroup memory one the lanes share ([testing](../incubator/testing.md)).
