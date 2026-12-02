# Why: evaluation

*Tracer: deliberately thin.*

The reasons behind the rules of [evaluation.md](../evaluation.md).
Nothing here is normative.

## EVAL-5

SGL compiles to text that another compiler optimizes ([compilation model](../../incubator/compilation-model.md)), so it cannot promise an instruction sequence, and should not try.
What it can promise is what a run shows: the result and the prints.
Stating the meaning on the structured form, and everything after it as "behaves the same", keeps the rule in one place.
The legalizer, a future constant folder and the target's own optimizer all answer to that one sentence.
It is also what makes the meaning testable: two runs are compared by two values, and no tree is compared with a tree.

## EVAL-153

A fold is the as-if rule applied before the target sees the code, so it answers to what the target may do at that level and to nothing else (Julius, 2026-12-02).
`.ieee` promises what an IEEE execution computes, so its fold must compute that and no better.
`16777216.0 + 1.0 + 1.0` is 2^24 as a float, each sum rounding to even, though the exact sum 2^24 + 2 is a float too.
Folding in a double and rounding at the end gives the exact sum there, a value no `.ieee` target gives, and twice rounded it can miss the correctly rounded one as well.
`.precise` promises the order of the operations, which a fold keeps by computing them, and precision at least a target's; a value nearer the exact one is no departure from that.
The price is that `.precise`'s bits are no reference: an unrolled loop's quotient of constants folds, the kept loop's divides at run time, and either is a value the level allows.

`sin` has no IEEE value to simulate: no two libraries agree on its last bit (EVAL-88), and no target promises one at any level, `.ieee`'s included.
A target's `sin` is only as precise as its API states, so a folded value within that is one the target itself could give (Julius, 2026-12-02).
`.ieee`'s promise is about the IEEE operations around the call, which is why the value is rounded to its type right after it and what follows folds step by step.
DXC folds `cos(0.0092502)` and `exp2(0.3)` on the HLSL routes at every level, `-Gis` and `-denorm preserve` included (DXC 1.9.2602), which this makes right.
The price is that a transcendental's bits are no reference across routes: DXC folds from its host's maths, and SGL's own fold may differ from it in the last place.

SGL folds through its own soft maths rather than a host's libm, whose last bits differ between MSVC, glibc and libc++: one source would compile to two programs on two hosts.
The soft maths is f64 arithmetic compiled without contraction, the same bits everywhere, at the cost of being slower than a libm, which a fold does not notice.
Measured against 200-bit references, over every half and thousands of floats of every binade, each function's f64 came within 2^-44 of the exact value, relative.
Once rounded, that is within 0.5 + 2^-20 of a float's last place, and every value measured was the correctly rounded one.
D3D11.3 states 2^-21 relative for `exp`, `log` and `rsq` and 0.0008 absolute for `sincos` in -100 pi to 100 pi (22.10); a fold is inside each.
Vulkan states 3 + 2|x| ULP for `exp` and `exp2`, 3 ULP for `log` and `log2` outside 0.5 to 2 and 2^-21 absolute inside, 2 ULP for `inversesqrt`, and 2^-11 absolute for `sin` and `cos` in -pi to pi.
Its `tan`, `asin`, `acos`, `sinh`, `cosh`, `tanh` and `pow` inherit their formulas' errors, and `atan` is 4096 ULP: a fold is inside every one, and its half's inside the half's looser column.
A large argument is reduced exactly, by the bits of 2 / pi past its units, so `sin(1.0e10)` folds as closely as `sin(0.5)`; where an API states no precision at all a fold is no worse for that.
SGL's soft maths does not keep the sign of a zero, which IEEE 754's `sin(-0.0)` and a GPU's give as `-0.0`, so such a call is left to the target rather than folded to `0.0`.
Only a result whose sign follows the zero is: an odd function's, `atan2`'s of its `y` and `pow`'s of its base; `cos(-0.0)` is 1 whatever the zero's sign, and folds.

## EVAL-15

HLSL, WGSL and MSL do not agree on the order of operands, and HLSL leaves the order of function arguments to the compiler.
A shader with two calls that have effects in one expression would then mean something else on every target, and the difference would be found late.
Left to right is the order the text is read in, so it is the one a reader assumes before looking it up.
Once matters as much as the order: an inlined function names its parameter several times, and an argument with an effect must still run once.
The price is a pin now and then ([LEGAL-16](../legalization.md#expressions)), and only where an effect makes the order observable.

## EVAL-80

A reader of a call sees its arguments in the order they are written, so their effects happen in that order.
The defaults come after, as if they were added at the end of the call in their own order, which is the mental model the syntax suggests.
A default reads only the parameters before it, and every written argument is evaluated before any default, so the defaults never see a parameter without its value.

## EVAL-24

An effect analysis that changed meaning would make a program's behaviour depend on how clever the compiler is this month.
So purity is only ever used in one direction: to leave out a pin, a `var` or an `if` that nobody could have noticed.
A function the prelude forgot to mark `@pure` costs a pin, and never a wrong picture.
That is also why everything unmarked is assumed to have an effect.

## EVAL-29

A `return` inside an inlined function, a `yield` in a `case` arm and a `break value` in a `loop:` all say the same thing: stop here, this is the value.
They differ in which construct they stop, and a label says that better than three kinds of jump.
One construct means one set of rules to legalize and one thing to get wrong.
It is also why the structured form has no `return`: the body of a function is a block like any other, and inlining a call is wrapping that block.

## EVAL-35

Every C-like target evaluates the end of a `for` before every iteration.
That is invisible while the end is a constant, and it is a different loop when the body assigns what the end reads.
A range is a value in SGL ([ranges](../../incubator/ranges-and-iteration.md)), and a value is evaluated once, so the language takes that side.
The legalizer pays with one `let` in front of the loop, and only when the end could change.

## EVAL-51

An inliner that hoisted an argument or a body in front of the statement would have to know what else that statement evaluates, and in which order.
That knowledge is the legalizer's: pinning, the `var` of a block's value and the `if` of a short circuit all exist to keep EVAL-15 true when statements move.
So the inliner writes the one construct that needs no such knowledge, a block expression where the call stood, and there is one place where order can go wrong.
A literal and an immutable local are the exception that costs nothing: neither can change, so reading one late is reading it on time.

## EVAL-42

A target gives a `var` without a value whatever it likes: WGSL zeroes it, and HLSL leaves it undefined.
Promising either would mean initializing every such `var`, which the legalizer writes by the dozen and always assigns before it reads.
So such a run has no behaviour, and the check pass is what will keep a program from having one.
The machine still says which of the errors it met, since a legalizer that reads its own result `var` too early is a bug a status finds at once.

## EVAL-63

A value is its scalars in field order, so an evaluator sees one run of scalars per call and needs no type.
That is what lets one evaluator serve a family: a componentwise sum reads its width off the number of scalars it was given, and is the same function for `float`, `float3`, `float4` and `vec3`.
The check that the scalars fit stands in front of every evaluator, in the machine, so no evaluator repeats it and none can forget it.

## EVAL-68

A pattern is an expression, so it can hold a call, and a call can have an effect.
That makes "which patterns ran" observable, and a rule that left it open would let the two legalized forms disagree.
A chain of `if` evaluates patterns as it reaches them, and a `switch` evaluates none at all.
The two only agree where a pattern has no effect, which is every pattern a `switch` is allowed to hold — an `int` literal by LEGAL-45.
So the order the machine promises is the chain's, and the `switch` form is licensed by having nothing to observe rather than by a second rule.

## EVAL-84

WGSL defines an integer division by zero, and HLSL, SPIR-V and MSL leave it to the hardware.
Defining it everywhere would cost a compare and a select on every division those three write, for a value no correct shader produces.
A shader is not where performance is given up for nothing, so the value is left undefined, and the machine reports the run instead of inventing one.
A test that reaches it fails loudly, which is the check a correct program needs; a debug build checking live shaders is the [shader-logging](../../incubator/shader-logging.md) incubator's to add.

## EVAL-150

SGL defined `int` arithmetic to wrap, and its HLSL text never kept that promise: DXC compiles HLSL as C compiles C, marks a signed add `nsw`, and folds on it.
With `x` the largest int, `for k in x ..= x + 18` ran 19 values on dx12 through DXC, which folds `x <= x + 18` to true, and none on every other route, which wrapped `x + 18` below `x`.
Keeping the promise would have meant writing every signed sum on that route as a `uint` one and converting, and giving up what DXC gains from the assumption, for a result no correct shader asks for.
So an overflow has no value, as in HLSL and C and as SPIR-V's `NoSignedWrap` states it, and every backend is free to optimise on it.
WGSL defines the wrap, which is one of the behaviours an undefined result allows.
Unsigned arithmetic still wraps on every target, which is how code that means to wrap says so, through two conversions that keep the bits.
The checks that would find an overflow, in the interpreter, in constant folding and in a checked build, may be expensive and want design.
So they wait ([feat-sgl-signed-overflow-checks](../../../issues/feat-sgl-signed-overflow-checks.md)).
Until then a test that overflows sees the wrapped value, and the hole is accepted.

A negation, an `abs` and a left shift are covered alike (Julius, 2026-12-01), since a target's compiler treats them as it treats a sum.
`-x` is `0 - x`, a signed subtraction to DXC and SPIR-V's `OpSNegate`, and `abs` is built from one; `x << n` is a multiplication by 2^n, which LLVM marks `nsw` as it marks a product.
Leaving them defined would have kept a wrap on these three that no target's text promises, and a rule that differs between `x * 2` and `x << 1`.
Bit manipulation moves bits on a `uint`, whose shifts keep the low bits, and converts where it wants an `int`.
The rule covers every signed family, `short` and `long` as `int`, so that a program means the same at every width.

## EVAL-93

A signed atomic's add and subtract wrap (Julius, 2026-12-01), though a signed sum otherwise has no value past its type (EVAL-150).
Every target's atomic wraps: HLSL's `InterlockedAdd`, SPIR-V's `OpAtomicIAdd`, Metal's and WGSL's atomics alike, and no backend can mark one as never overflowing.
A counter that runs past the largest int is a common and harmless pattern, and a rule nothing enforces would only make it undefined on paper.
The prelude's stand-ins for an atomic on a nonuniform element (EMIT-266) compute the sum in `uint`, so they wrap as the atomic they stand in for.

## EVAL-88

No two libraries agree on the last bit of `sin`, and no GPU promises to match any of them, so exactness here would be a promise nothing keeps.
The machine computes each in plain f64 arithmetic of its own rather than with the host's library, so that every host meets the same bits.
A test's verdict and an editor's marks are compared across machines.
A test compares a transcendental within a tolerance, which `nearly_equal` in the prelude spells.

A pack's byte needs no such latitude, although a target may fuse its multiply and add.
It was measured with exact fractions over every float within 200 ulps either side of each byte boundary, for 255 and for 127.
On every one of them, `floor` of the sum rounded once gives the byte of the product and the sum each rounded.
So a fused target and an unfused one pack alike, and the interpreter rounds as the unfused one does.

## EVAL-100

A run is one invocation, so nothing ever races its compare-exchange, and a weak one would never fail.
A shader that forgot the retry loop would then pass every test and fail on a GPU, where WGSL and MSL may fail it spuriously.
So the interpreter fails it on purpose, deterministically: a test that passes holds a loop that retries, and a test that fails names the call.
Failing every other attempt rather than only the first exercises the retry each time a probing loop meets an empty slot, not only at the first.
A source call rather than an expression of the flat tree is what counts, so a helper inlined in two places shares one count.
Its missing retry still fails, wherever it first meets `expected`, and how often a helper is inlined never changes a test's verdict.
Random failures would find more orderings, at the price of a test that passes on one run and fails on the next.

## EVAL-101

An empty inclusive range is incorrect, but it is not checked in a normal build: only the robustness profiles check it (Julius, 2026-12-01).
That saves the entry check of every `..=` loop.
A range that may be empty must be tested before its first iteration as well as after each, since its last value is no `int` the loop can step past and then compare.
A loop that tests once per iteration needs the bound it compares to: `first ..< last + 1` has none where `last` is the largest `int`, and a second test costs every iteration of every loop.
Requiring `first` not past `last` lets each target write the range as one loop with one test, on its back edge, after the body: `x = first; loop { body(x); if x == last: break; x += 1 }`.
The step runs only where `x` is below `last`, so no value past `last` is formed, and the whole `int` range is no case of its own: its test is reached for the first time after 2^32 iterations.
Constant bounds cost nothing to judge, so an empty range of them is an error, as a constant shift count out of range is (CHK-270, CHK-579).
Bounds computed at run time are what the robustness profiles are for: `abort` and `report` catch an empty range as they catch a division by zero (LEGAL-65).
`define` gives it the one value a loop can have without a test of its own, no iteration (LEGAL-68).
The test after the body has a price: NVIDIA does not unroll such a loop in a pixel shader, and Quest3D's depth of field dilate pass ran 38% slower than with a loop tested ahead of its body.
That is accepted, since a loop that should unroll says so with `@unroll(n)` (CHK-578).
`..<` keeps its test ahead of the body, which runs an empty range no iteration for free.
A program whose range can be empty says so where it means it, with an `if` around the loop or with `..<`.

## EVAL-102

A walk was a `for` of `k` over `0 ..< count` with `count = last - first` in `int`, and `(count + step - 1) / step` after a `by`.
Bounds more than the largest int apart overflowed both, so `(-2000000000 ..< 2000000000).by(1)` ran no value, and `(2000000000 ..< -2000000000).by(3)` ran 98,322,432 values where its range holds none.
The difference of two ints is exact in `uint` once the range is known to hold a value.
A `..=` range holds one (EVAL-101), so its walk counts by the index of its last value untested, as the range's own do-while.
It needs no `span + 1`, which for the whole int range does not fit a `uint`.
A `..<` range is tested on its signed bounds first and counted from there, `span / step + 1` being the count.
A `..<` walk of step 1 needs no count at all: its range's own `for` runs `k`, and in reverse its variable is `first + end - 1 - k`.
`k` counts in `uint` where its last value may pass the largest int, since stepping an `int` past it overflows (EVAL-150).
The loop costs what it did: a `..<` walk's test of the bounds is one compare at the loop's entry.
Each iteration runs the same operations, in `uint` where it ran in `int`, SPIR-V's bitcast between the two beside them.
