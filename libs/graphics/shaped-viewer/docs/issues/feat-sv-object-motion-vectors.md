---
created: 2026-10-17
parent: epic-sv-denoising-integration
blocked-by: [feat-sv-mesh-placement-identity]
refs:
  - file: libs/graphics/shaped-viewer/tests/motion-vector-test.cc
---

# Object motion vectors for the temporal denoiser

A placement that moves needs scene items with an identity that survives a frame, which they do not have.
Camera motion covers a static scene.

A deforming frame mesh has its motion since 2026-12-08: the caller hands in its previous positions, which needs no identity (`triangle_geometry::with_previous_positions`).
Left there:
- the megakernel reads none, since its raygen knows a hit by its distance alone and the previous point would grow `tracer.surface_payload` on every ray (perf-sv-denoise-payload-growth);
- both position sets upload every frame, where last frame's buffer could be kept and bound instead.
  It is transient today, and a caller whose vertices change order or count, as a cut mesh's do, would still upload.
