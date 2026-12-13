---
created: 2026-12-13
tags: [cmake]
refs:
  - file: CMakeLists.txt
---

# A target can link Release without identical code folding, for profiling

Release on Windows links `/OPT:ICF` through `sc_build_options`, whose interface every library carries, so it lands after a target's own link options.
A target's `/OPT:NOICF` therefore loses, in `LINK_OPTIONS` and `LINK_FLAGS_RELEASE` alike, and there is no way to opt one target out.
symbolic-compile-engine's `sce-pp --sample-batch` profiles Release, where folding gives every byte-identical function one name: all string-keyed `cc::map::find_node`s showed as one.
It profiles at relwithdebinfo for now, which `/debug` leaves unfolded but which inlines less than Release.
Wanted: a per-target switch, or a preset or cache variable, that links Release with `/OPT:NOICF`.
