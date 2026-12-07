# Cheat sheets

A cheat sheet is a fast-recall map of a library's public API.
Every important symbol gets a one-line trailing comment giving its return type and intuition, and a closing section lists the gotchas people and agents actually trip on.
It answers "what's the call, and what do I pass it?" in a single scan.
It is **not** a tutorial or a design doc — the header `///` comments and [coding-guidelines](../coding-guidelines.md) are where the *why* lives.
Back to [guides](_index.md).

## Where they live

Each library has exactly one cheat sheet, at a fixed path:

```
libs/<category>/<lib>/cheat-sheet.md
```

The two that matter on almost every task:

- [clean-core](../../libs/base/clean-core/cheat-sheet.md) — replaces most `std::` usage: `cc::vector`, `cc::string`, `cc::optional`, `cc::result`, ….
- [nexus](../../libs/base/nexus/cheat-sheet.md) — how we write tests: `TEST`, `CHECK`, `SECTION`.
  nexus has no `readme.md`, so its sheet is the library's front door too.

Before doing code work, skim the cheat sheet for the library you're touching and its most important dependencies.
[CLAUDE.md](../../CLAUDE.md) makes that a standing habit.

## Format

- **Header block** — title, a one-line purpose, then namespace, dependencies and include convention.
- **Concepts** — a `##` heading groups a few topics, with one line under it saying what they share: `## Data Structures`, then `Owning containers, the views over them, and text.`
  A sheet has a handful of them, ordered as a reader meets the library: vocabulary first, the specialized last.
  A sheet of four or five topics with no natural seam stays flat, its topics `##`.
- **Topic sections** — a `###` heading under its concept, with one fenced `cpp` block.
  A `##` heading with no `###` under it is a topic of its own, which is what Gotchas and Umbrellas are; a heading inside a topic is `####`.
  Tools that map the API read this structure, so a concept is a heading, never bold text or a comment.
  Lead with the `#include`, then list symbols **one per line**, each with a trailing `// …` comment giving the return type and/or a one-line intuition.
  Show the real names, the key constructors and factories, and the most-used members — not the whole header.
- **Gotchas section** at the end — the sharp edges: ownership, move-only types, zero and empty handling, signed vs unsigned, when something is gated off, what is still a stub.

A topic block looks like this:

```cpp
#include <clean-core/error/optional.hh>   // cc::optional<T> — value | cc::nullopt (no operator* / ->)
cc::optional<int> o = 42;
o.has_value();  o.value();                // value() ASSERTS when empty (no exception)
o.value_or(fallback);                     // value or fallback
```

## Rules that keep them trustworthy

- **Code-faithful.** Every symbol must exist in the headers with that exact name and signature.
  Verify against the source while writing: a cheat sheet that lies is worse than none.
- **Real API only.** Don't document stubs or not-yet-implemented types as if they work.
  Omit them, or note them in one line under Gotchas.
- **Keep it current.** A cheat sheet *is* public API surface, so the repo's docs rule applies — when a change touches the public API, update the sheet in the same change.
- **Then check the lint rules that point past it.**
  A capability that replaces something — a `std::` header, a platform call, an older helper — usually has a shaped-linter entry saying there is no replacement yet.
  Search the `.shaped-lint.yml` files for the header or call it replaces, and update the entry's `reason`, or move it to the deny block once the call sites have moved.
  A stale allow reason is worse than none: it tells the next author, human or agent, to keep using what you just replaced.

## Migration guides

A migration guide maps what a reader already knows onto the library: `libs/<category>/<lib>/docs/migrate-from-<source>.md`.
It exists for the grep an agent runs with the name it knows, `erase` or `vkCmdPipelineBarrier`: that grep must land on a line naming ours.
An API that looks missing is often there under another name, or absent on purpose, and the guide says which.

- **One mapping per line**, in a fenced block: `<familiar spelling>  -> <ours>  // note`, the familiar name spelled exactly as its users write it.
- **No equivalent** is written as plain words on the right, `-> none: …`, naming what to do instead.
- **A closing `Deliberately absent` list** gives the few omissions that need a sentence.
- **The `migration-guides` gate** in `dev.py check` looks up every qualified name, `.member(` call and macro on the right in the library's sources, so a rename that strands a guide fails the check.
- **The cheat sheet's header names its guides**, so a reader who starts there finds them too.

The guides so far:

- [clean-core from the standard library](../../libs/base/clean-core/docs/migrate-from-stdlib.md)
- [shaped-graphics from Vulkan](../../libs/graphics/shaped-graphics/docs/migrate-from-vulkan.md)
- [shaped-graphics from Direct3D 12](../../libs/graphics/shaped-graphics/docs/migrate-from-d3d12.md)
- [SGL from HLSL](../../libs/graphics/shaped-graphics-language/docs/migrate-from-hlsl.md)
- [SGL from GLSL](../../libs/graphics/shaped-graphics-language/docs/migrate-from-glsl.md)
- [nexus from Catch2 and GoogleTest](../../libs/base/nexus/docs/migrate-from-catch2-and-googletest.md)
- [typed-geometry from GLM](../../libs/base/typed-geometry/docs/migrate-from-glm.md)

## Related

- [_index.md](_index.md) — the other guides.
- [coding-guidelines.md](../coding-guidelines.md) — where a symbol's *why* lives.
