---
created: 2026-11-29
refs:
  - file: libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_view_desc.cc
---

# A bytes binding given a buffer handle binds a view of no bytes, and dx12 removes the device

An SGL `bytes` member of a binding struct accepts a `raw_buffer_handle`, and it compiles.
The view it binds then has a `size_in_bytes` of 0, so dx12's `CreateShaderResourceView` gets a raw view of `NumElements = 0`.
Without the debug layer nothing says so: the device is removed (`DXGI_ERROR_INVALID_CALL`), and the next call, often a buffer's creation, throws "graphics device lost".
With the debug layer, `CreateShaderResourceView` names the zero-element view.

Binding `sg::as_readonly_buffer<byte>(buffer.raw()->as_raw_readonly())` instead works.

Wanted: either the handle binds its whole buffer, or the conversion does not exist, so the mistake fails to compile.
