---
created: 2026-12-14
refs:
  - file: extern/libwebp
---

# The first full MSVC RelWithDebInfo build failed once in libwebp, its objects racing for one PDB

What is wrong or wanted, and what is already known.

Seen once, on 2026-12-14, in the first `uv run dev.py test --preset relwithdebinfo-msvc` of a checkout, MSVC 14.51:

```
extern/libwebp/src/utils/thread_utils.c: error C2471: cannot update program database ''
extern/libwebp/src/utils/thread_utils.c: fatal error C1051: program database file, '', has an obsolete format, delete it and recompile
extern/libwebp/src/utils/rescaler_utils.c(163): fatal error C1090: PDB API call failed, error code '23': (0x00000006)
```

- **Not tried**: building again, or `/FS` and `/Z7` for the vendored C targets.
- **Hypothesis**: cl.exe processes of one target write one PDB, and the machine was loaded by other builds.
