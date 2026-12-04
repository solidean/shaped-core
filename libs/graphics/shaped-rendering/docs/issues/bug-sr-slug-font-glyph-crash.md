---
created: 2026-12-04
refs:
  - file: libs/graphics/shaped-rendering/src/shaped-rendering/slug_font.cc:75
---

# shaped-rendering-test crashes now and then in slug_font::glyph

A full test run crashed once with an access violation (seed 2974805113434027025).
Its sites were slug_font::glyph (slug_font.cc:75, returning the glyph's stored failure) and flatten (slug_shape.cc:92, a composite glyph matching a point it lacks).
The binary passed three repeats right after, so it does not reproduce on demand; concurrent glyph lookups on one font are the first suspect.
