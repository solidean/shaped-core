---
created: 2026-12-13
tags: [dev.py]
refs:
  - file: tools/dev/cmd/test.py
---

# `dev.py test --no-build` ran a fraction of the suite, and the test cache reports stale counts

Reported from symbolic-compile-engine: `dev.py test --no-build` ran 1,013 tests and 4,019 checks, where the full run has more than 60,900 checks.
Nothing said that tests were left out.
Separately, the cached counts were sometimes stale, a binary of many tests showing "1 test", so the suite was rerun to be sure.
Both may be one cause: which binaries and counts the test cache believes in.
Not reproduced yet.
