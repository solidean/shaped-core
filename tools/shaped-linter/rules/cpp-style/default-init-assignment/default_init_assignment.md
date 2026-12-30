# default-init-assignment

Every variable initializer uses assignment form `T v = value;`, never brace form `T v{value};`.
Data members, function locals and namespace-scope variables alike.

The rewrite moves the `=` in and leaves the braces alone: `T v{x}` becomes `T v = {x}`, never `T v = x`.
[default_init_assignment.hh](default_init_assignment.hh) states the boundary.
The block comment in [default_init_assignment.cc](default_init_assignment.cc) says which hazard rules out which rewrite.

The nicer forms — a member's plain `= value` and a local's `auto v = T(value)` — ride along as a **hint**, which `--fix` never applies.

The block annotations below are specified in [docs/coding-guidelines.md](../../../docs/coding-guidelines.md#the-corpus-format).

## The fix shapes

The initializer is carried over verbatim, whatever is in it.

```cpp [default-init-assignment] fix=" = {0}" hint=" = 0"
struct S { cc::atomic<u32> x{0}; };
```

```cpp [default-init-assignment] fix=" = {nullptr}" hint=" = nullptr"
struct S { cc::atomic<ring*> _ring{nullptr}; };
```

```cpp [default-init-assignment] fix=" = {false}" hint=" = false"
struct S { cc::atomic<bool> _scan_pending{false}; };
```

Empty braces stay empty braces — `= {}` is the value-initializing form, `= ` alone is not valid.

```cpp [default-init-assignment] fix=" = {}"
struct S { int value{}; };
```

A list stays a list.

```cpp [default-init-assignment] fix=" = {a, b}"
struct S { P p{a, b}; };
```

A designated initializer likewise.

```cpp [default-init-assignment] fix=" = {.a = 1}"
struct S { P p{.a = 1}; };
```

A comma inside a call is just part of the initializer text.

```cpp [default-init-assignment] fix=" = {f(a, b)}" hint=" = f(a, b)"
struct S { int n{f(a, b)}; };
```

Whitespace before the brace is absorbed by the rewrite rather than left dangling.

```cpp [default-init-assignment] fix=" = {0}" hint=" = 0"
struct S { int x {0}; };
```

An array bound belongs to the declarator, so the rewrite starts after it and `[N]` survives.
The replacement text alone cannot show that — [engine-test.cc](../../../tests/rules/engine-test.cc) pins the applied result.

```cpp [default-init-assignment] fix=" = {1, 2}"
struct S { T a[N]{1, 2}; };
```

## Every scope, not just record bodies

A function local.

```cpp [default-init-assignment] fix=" = {0}"
void f() { int y{0}; }
```

A static local inside a member function.

```cpp [default-init-assignment] fix=" = {1}"
struct S { void f() { static cc::atomic<int> s{1}; } };
```

A namespace-scope variable.

```cpp [default-init-assignment] fix=" = {0}"
namespace n { cc::atomic<int> g{0}; }
```

A file-scope variable, with no namespace around it.

```cpp [default-init-assignment] fix=" = {7}"
cc::atomic<int> g{7};
```

An out-of-line static member definition.
Its declarator-id carries a `::`, but the leading `int` is the type, so this stays a declaration — the mirror image of the qualified temporaries further down.

```cpp [default-init-assignment] fix=" = {8}"
int S::x{8};
```

A local nested inside an `if` body — the parser descends into blocks, not just function bodies.

```cpp [default-init-assignment] fix=" = {2}"
void f() { if (c) { int y{2}; } }
```

A local inside a loop body.

```cpp [default-init-assignment] fix=" = {3}"
void f() { for (auto const& x : v) { int y{3}; } }
```

A declaration in a `for` header.
The header is a scope of its own, so the declaration starts at `int` rather than at the keyword, and the second and third clauses stay expressions.

```cpp [default-init-assignment] fix=" = {0}"
void f() { for (int i{0}; i < n; ++i) { g(i); } }
```

Only a range-for's `:` splits a header, so a conditional in a middle clause keeps the init-statement.

```cpp [default-init-assignment] fix=" = {0}"
void f() { for (int i{0}; c ? a : b; ++i) { g(i); } }
```

An `if` init-statement, alongside a declaration in the body it guards.

```cpp [default-init-assignment] [default-init-assignment] fix=" = {7}" fix=" = {8}"
void f() { if (auto x{7}; x > 0) { int y{8}; } }
```

A `switch` init-statement.

```cpp [default-init-assignment] fix=" = {g()}"
void f() { switch (auto v{g()}; v) { default: break; } }
```

A braceless body is one statement, and a declaration is a statement.

```cpp [default-init-assignment] fix=" = {9}"
void f() { if (c) int y{9}; }
```

The same after an `else`, which carries a body without a header of its own.

```cpp [default-init-assignment] fix=" = {10}"
void f() { if (c) g(); else int y{10}; }
```

A local inside a lambda that is being assigned to a variable.

```cpp [default-init-assignment] fix=" = {4}"
void f() { auto g = [] { int y{4}; }; }
```

A lambda with a parameter list and a `mutable` specifier between it and the body.

```cpp [default-init-assignment] fix=" = {5}"
void f() { auto g = [](int a) mutable { int y{5}; }; }
```

A lambda passed straight as a call argument.

```cpp [default-init-assignment] fix=" = {6}"
void f() { run([] { int y{6}; }); }
```

## Several findings in one block

Each expected finding gets its own annotation, so the count is explicit.

```cpp [default-init-assignment] [default-init-assignment]
struct S { cc::atomic<int> a{0}; cc::atomic<int> b{1}; };
```

A member and a local in the same snippet.

```cpp [default-init-assignment] [default-init-assignment]
struct S { int a{1}; void f() { int b{2}; } };
```

## Look-alikes that must stay quiet

Already in assignment form.

```cpp ~[default-init-assignment]
struct S { int x = 0; };
```

An `operator<` defined in place is a function body, whatever precedes it.
Its `<` is the operator's name, not the start of template arguments, which once swallowed the parameter list.

```cpp ~[default-init-assignment]
struct S { CC_FORCE_INLINE friend mask_t operator<(S a, S b) { return a.lt(b); } };
```

A constructor's mem-initializer list is not a declaration.

```cpp ~[default-init-assignment]
struct S { S() : _x{0} {} int _x; };
```

Nor is it when it initializes several members — only the trailing brace group is the body.

```cpp ~[default-init-assignment]
struct S { S() : _a{0}, _b{1} {} int _a; int _b; };
```

An aggregate at a call site is an argument, not a variable.

```cpp ~[default-init-assignment]
void f() { g({1, 2}); }
```

A braced return value is an expression.

```cpp ~[default-init-assignment]
P f() { return P{1, 2}; }
```

So is a braced-init-list returned, and a temporary inside it.
Behind `return` the list was once parsed as a block, so `b, S{1}` read as a declaration of `S` and `--fix` wrote `S = {1}`.

```cpp ~[default-init-assignment]
V f(int b) { return {b, S{1}}; }
```

```cpp ~[default-init-assignment]
V f(int b) { return {b, S{.a = 1}}; }
```

A declaration behind such a statement is still found.

```cpp [default-init-assignment] fix=" = {4}"
V f(int b) { if (b) return {b, S{1}}; int y{4}; return {y, S{2}}; }
```

Both arms of a conditional are too.
The first brace group once ended the statement as if it were a block, so the second arm, behind the `:`, read as a declaration of `P<int, int>` and `--fix` wrote `P<int, int> = {y, x}`.

```cpp ~[default-init-assignment]
P<int, int> f(int x, int y) { return x < y ? P<int, int>{x, y} : P<int, int>{y, x}; }
```

```cpp ~[default-init-assignment]
P f(bool c) { return c ? P{1} : P{2}; }
```

A temporary in the middle of a statement, behind an operator, leaves the rest of the statement an expression.

```cpp ~[default-init-assignment]
void f() { out << T{1} << T{2}; }
```

A declaration behind such a statement is still found.

```cpp [default-init-assignment] fix=" = {3}"
void f(bool c) { return c ? P{1} : P{2}; int y{3}; }
```

So is a braced temporary in statement position.

```cpp ~[default-init-assignment]
void f() { T{1}; }
```

A *qualified* temporary just as much.
`cc::T` is one name, not a type plus a declarator, so there is no variable here to rewrite — counting the tokens before the brace would have found three and been wrong.

```cpp ~[default-init-assignment]
void f() { cc::T{1}; }
```

And a temporary that is immediately called — the shape that made `cc::void_function{}()` come out as the
uncompilable `cc::void_function = {}()`.

```cpp ~[default-init-assignment]
void f() { cc::void_function{}(); }
```

Assigning through such a call does not make it a declaration either.

```cpp ~[default-init-assignment]
void f() { cc::identify_function{}(x) = 20; }
```

A temporary whose type carries template arguments, qualified or not.

```cpp ~[default-init-assignment]
void f() { cc::vector<int>{1, 2}; }
```

```cpp ~[default-init-assignment]
void f() { vector<int>{1, 2}; }
```

A leading `::` roots the name at global scope and still leaves no type ahead of it.

```cpp ~[default-init-assignment]
void f() { ::cc::T{1}; }
```

A temporary as the right-hand side of a compound assignment.
Here there *are* tokens ahead of the qualified name — `s +=` — so a type-is-in-front test passes and only the operator gives it away.
Without that second half, `s += cc::string_view{" world"}` rewrites to the uncompilable `s += cc::string_view = {" world"}`.

```cpp ~[default-init-assignment]
void f() { s += cc::string_view{" world"}; }
```

Any other operator likewise.

```cpp ~[default-init-assignment]
void f() { total = total + P{1, 2}; }
```

```cpp ~[default-init-assignment]
void f() { obj.field->reset(T{1}); }
```

A ternary whose branches are both temporaries.

```cpp ~[default-init-assignment]
void f() { g(c ? P{1} : P{2}); }
```

A comparison.
A real declaration reaches its `>` only inside a template-argument skip, so a `>` left at top level means the segment started mid-expression.

```cpp ~[default-init-assignment]
void f() { a > T{1}; }
```

An enum body is not a record body, and its enumerators are not variables.

```cpp ~[default-init-assignment]
enum class E { A = 1, B = 2 };
```

A subscript carries a `]` that must not read as a lambda introducer.

```cpp ~[default-init-assignment]
void f() { auto v = a[i]; }
```

An array initializer is already assignment form and keeps its own shape.

```cpp ~[default-init-assignment]
int a[] = {1, 2};
```

A condition that is a braced temporary.
Nothing is left over ahead of it to be a type, exactly as in statement position.

```cpp ~[default-init-assignment]
void f() { if (T{1}) { g(); } }
```

A condition comparing against one.
The `<` opens a template-argument skip that lands on the brace, so the declarator-id is still `x`, whose run starts the header.

```cpp ~[default-init-assignment]
void f() { while (x < T{1}) { g(); } }
```

A condition in assignment form.
It declares a local, but not one this rule reports.

```cpp ~[default-init-assignment]
void f() { while (auto e = next()) { g(e); } }
```

A range-for header carries no initializer at all — the `:` is declarator punctuation, not an `=`.

```cpp ~[default-init-assignment]
void f() { for (auto const& x : v) { g(x); } }
```

And behind that `:` is the range, whose braced-init-list belongs to no declarator.
A range-declaration cannot carry an initializer, so the brace group here is never one.

```cpp ~[default-init-assignment]
void f() { for (auto const p : {"a", "b"}) { g(p); } }
```

Past a braceless body the statement is over, so an argument there is an expression again.

```cpp ~[default-init-assignment]
void f() { if (c) g(a, T{1}); }
```

A `do`'s trailing parens hold an expression by the grammar, never a declaration.

```cpp ~[default-init-assignment]
void f() { do { g(); } while (T{1}); }
```

## Corner-cuts, pinned as they behave

Recorded so the boundary cannot move silently — not because the behavior is right.

`&&` is legal declarator punctuation (an rvalue reference), so it does not break the run that decides
whether a type is left over, and `T` reads as a declarator-id with `ok && n <` in front of it.
Separating a binary `&&` from a declarator one needs a notion of declarator position, which the parser does not have yet.
A condition is only the likeliest place to meet this; statement position does the same.

```cpp [default-init-assignment] fix=" = {1}"
void f() { if (ok && n < T{1}) { g(); } }
```

A structured binding is skipped as a balanced group, so a range-for over one declares nothing the parser
can see — invisible rather than misread, which is the safe direction.

```cpp ~[default-init-assignment]
void f() { for (auto [a, b] : m) { g(a); } }
```

## Several declarators in one statement

Every brace-initialized declarator is its own finding with its own rewrite.

```cpp [default-init-assignment] [default-init-assignment] fix=" = {1}" fix=" = {2}" hint=" = 1" hint=" = 2"
struct S { int a{1}, b{2}; };
```

Each keeps whatever suffix it carries.

```cpp [default-init-assignment] [default-init-assignment] fix=" = {1}" fix=" = {3}" hint=" = 1" hint=" = 3"
struct S { int a{1}, b[2]{3}; };
```

Only the brace-initialized ones are reported: `b` is already assignment form and `c` has no initializer.

```cpp [default-init-assignment] fix=" = {1}" hint=" = 1"
struct S { int a{1}, b = 2, c; };
```

A comma inside an initializer does not start a declarator.

```cpp [default-init-assignment] [default-init-assignment] fix=" = {f(1, 2)}" fix=" = {3}" hint=" = f(1, 2)" hint=" = 3"
struct S { P a{f(1, 2)}, b{3}; };
```
