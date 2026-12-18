# Shaders

The Vulkan example uses two GLSL 450 shaders:

- `vulkan.vert` transforms a vertex with the `mvp` push-constant matrix. It reads `position`, `normal`, and `color` attributes from the 36-byte vertex layout and passes `color` and the model-rotated `normal` to the fragment stage.
- `vulkan.frag` applies a simple key light and fill light, then writes the lit color.

Both shaders read the same 128-byte push-constant block: `mat4 mvp` followed by `mat4 model`. Their compiled SPIR-V words are stored in `lib/Vulkan.nife` so compiled Nife programs do not need to load shader files at runtime.

To regenerate the SPIR-V when changing the shaders:

```sh
glslc --target-env=vulkan1.0 -O -o vulkan.vert.spv shaders/vulkan.vert
glslc --target-env=vulkan1.0 -O -o vulkan.frag.spv shaders/vulkan.frag
spirv-val --target-env vulkan1.0 vulkan.vert.spv
spirv-val --target-env vulkan1.0 vulkan.frag.spv
```

The two `.spv` files are arrays of little-endian 32-bit words. Update `VertexShaderData` and `FragmentShaderData` at the bottom of `lib/Vulkan.nife` with `Buffer.Write32` calls for each word.
