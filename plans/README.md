# Design notes

These are the working plans and milestone notes kept alongside the code. They describe what was built and how it was checked at the time, not a final language specification.

- [v0.2 core compiler](v0.2-core-compiler.md) covers the first vertical slice: scalar types and expressions, functions, control flow, ELF64 and PE32+ output, and the original test harness.
- [v0.3 applications](v0.3-applications.md) covers multi-file builds, console and file I/O, owned buffers, floating point, native library calls, the graphics libraries, and the example applications.
- [v0.4 Vulkan](v0.4-vulkan.md) covers the Vulkan 1.0 3D renderer, SPIR-V shaders, swapchain window path, offscreen pixel verification, and the compiler built-ins added for native interop.

For current usage, see the [root README](../README.md), [examples guide](../examples/README.md), [library reference](../lib/README.md), [source map](../src/README.md), and [test notes](../tests/README.md).
