---
created: 2026-12-14
refs:
  - file: extern/sdl3
---

# Configure intermittently fails in extern/sdl3/.install/CMakeLists.txt: configure_file finds no such file

Seen twice on 2026-12-14 in symbolic-compile-engine, which builds shaped-core as a submodule, each time during `dev.py ship` on `relwithdebinfo-clang`:
```
CMake Error at extern/shaped-core/extern/sdl3/.install/CMakeLists.txt:3677 (configure_file):
  No such file or directory
```
Rerunning the same command configured cleanly both times.
Several agents build in that checkout at once, so a concurrent configure or fetch rewriting `extern/sdl3/.install` is the hypothesis, not yet confirmed.

