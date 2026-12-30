---
created: 2026-12-13
tags: [dev.py]
refs:
  - file: tools/dev/cmd/test.py
---

# `dev.py test` builds only what the selected tests depend on

`dev.py test "<pattern>"` builds every target before it runs, so one target that fails to build blocks every test, and with them `ship`.
In symbolic-compile-engine another session's broken corpus file did exactly that, for tests that never link it.
Wanted: build the selected test binaries and their dependencies, and report the unrelated failure without refusing to test.
