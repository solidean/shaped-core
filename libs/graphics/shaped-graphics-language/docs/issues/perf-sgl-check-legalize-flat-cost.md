---
created: 2026-11-17
priority: next
tags: [sgl, perf, ci]
refs:
  - test: "sgl checked modules - behind a layer of the whole library*"
  - file: libs/graphics/shaped-graphics-language/tests/check/checked-prelude-test.cc:861
---

# Checking and legalizing a shaped-viewer program costs ~0.5 s optimized and ~20x that in Debug, spread across every pass

**The test above outgrows nexus's 30 s no-progress watchdog on slow builds**: Linux Clang Debug exits 4 in it, and the WASM threads job's 60 s budget for the binary runs out.
It narrows itself on those builds until the checker is faster (`TEMPORARY(perf-sgl-check-legalize-flat-cost)` in the test).

## Measured, 2026-11-17, Windows, one test alone

- relwithdebinfo-clang: 2.2 s for the default four programs plus one whole-library check, 495 MiB peak.
- debug-clang: 41.6 s with the watchdog off (`-- --watchdog 0`), 542 MiB peak.
- Sampled (`dev.py test "<name>" --sample`), of the test thread's time:
  the test's `observed_as` 36% (legalize and emit for the comparison), `sgl::check::check` 22%,
  and within them `legalize` 30%, flattening 19%, emit 15%, `simplify_lets` 11%, `judge_uniformity` 11%.
- **No hotspot**: the top self-time functions are 1–3% each.
  They span `expr_lowering`, `let_simplifier` (`find_written`, `count_reads_of`, `writes_local`), `checker::match`, `constant_folder`, `void_eraser`, the text writer, and allocation.
- `cc::map<cc::string, cc::unit>::copy_from` shows at ~2%: string sets copied per call somewhere in the checker.

## Done when

The test runs its default four programs inside the watchdog on Linux Clang Debug and in the WASM threads job, and the narrowing marked with this issue is gone.

## 2026-12-09: three passes were quadratic, and uniformity's legalize is the largest left

Measured on slib's "the viewer's tracer and the traced drawings lower on both writers", `relwithdebinfo-clang`, sampled.
The machine was loaded, so the shares hold and the seconds are rough.

- A compile of one entry point built every entry point of its source; it now builds only those asked for (298f23e55).
  `sgl.check` fell from 29.1 s to 5.8 s over the same 325 compiles.
- `ir::blocks_in_order` insertion-sorted, 5.2% of a compile; now 0.8% (2f16f1329).
- `hoist_round` scanned every group per instruction, 45% of the native writers; now 1.9% of a compile (f8ad55c59).

A compile is now about 41% front end and 59% emit.
`judge_uniformity` is about 20% of it, most of that the `legalize` it runs to have a tree to judge.
`construct_ssa` is about 10%, with no hotspot left: its probe loop is cache misses in a large table.
Its `drop_trivial_phis` iterates to a fixed point, and a worklist rewrite would reorder the undefined constants it makes.

### Judging uniformity without the full legalize

The walker reads core form alone: `flat_once` and `flat_break` are exits, and a `flat_block` or a leave falls through its catch-all unjudged.
Its legalized tree is also kept as `flat_entry_point::legalized`, which `describe` and `link` reuse instead of legalizing again.
What it produces is diagnostics alone: violations, `@per_draw` findings, and the index findings CHK-401 judges.

- **A: skip `simplify_lets` for the judgment**, keeping `lower_expressions` and `lower_exits`.
  About 6% of a compile.
  `simplify_lets` holds the constant folder, so a branch on a literal stays (F2), and a let nothing reads stays (L2).
  A derivative or a barrier in a let nothing reads, under divergent control flow, would newly be reported.
  `legalized` would no longer be kept from the judgment, and `describe` and `link` legalize themselves.
- **B: teach the walker the flat tree's own forms**, blocks, leaves and block expressions, and judge before any legalize.
  About 15% of a compile, and the most work.
  It changes what A changes, plus whatever E1–E4 and X1–X5 settle today: a leave crossing a loop is a flag and a break the walker already reads.
- **C: start emit's legalize from the judged tree**, which is core already, rather than from the flat tree.
  About half of emit's legalize, about 6% of a compile.
  No diagnostic changes, but emitted text may change: names are minted twice, and lets are simplified after the options' own lowering.
- **D: judge nothing new, cache nothing new**: leave it as is.

A changes the language's diagnostics least for its saving, and needs CHK rules on dead lets decided first.
