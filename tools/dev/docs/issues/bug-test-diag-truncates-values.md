---
created: 2026-12-13
tags: [dev.py, repo_tools]
---

# test_diag cuts a long CHECK message in the middle, values included

`test_diag` shortens a long failed CHECK as `… [... 111 chars] …`, which can swallow the start of a printed value.
In symbolic-compile-engine that cost a long hunt for nondeterminism between two parses that was not there.
Wanted: shorten the expression's text if anything, never the values it printed.
