# Nave — Native 3D Game Engine & Visual Editor Specification

**Nave** is the official 3D game engine and scene editor for **Nife**, built natively in Nife (`Linux ELF64` / `Windows PE32+`) on top of `Vulkan`, `Window`, `Audio`, `Neat`, and `nifec --shared`.

---

## 1. Repository & Directory Structure

Whether incubated inside `DauphinDM/nife` (`nave/`) or hosted in `DauphinDM/nave`:

```text
nave/
├── cli/
│   └── main.nife              # `nave` CLI entrypoint (init, run, build, editor)
├── runtime/
│   ├── ecs.nife               # Entity IDs, component dense arrays, Arena scratch frames
│   ├── transform.nife         # Hierarchy propagation (local -> world Mat4)
│   ├── scene.nife             # .nave JSON scene loader, saver, and prefab instancing
│   ├── camera.nife            # Perspective/orthographic cameras, frustum, ray unprojection
│   ├── input.nife             # Action/axis mapping over Window key & relative mouse state
│   ├── audio_engine.nife      # Real-time SDL2 audio mixer & 3D spatial attenuation
│   ├── assets.nife            # Handle-based asset cache (meshes, textures, audio clips)
│   └── hot_reload.nife        # Dynamic library loader (dlopen/LoadLibrary) & state migration
├── editor/
│   ├── editor.nife            # Editor main loop, undo/redo command stack, selection state
│   ├── gizmos.nife            # 3D translate/rotate/scale handles & ray-plane picking
│   ├── codegen.py             # Scans @inspect structs to generate C-ABI & Neat bindings
│   └── ui/
│       ├── editor.ui.xml      # Neat native layout (Hierarchy, Inspector, Asset Browser)
│       └── editor.ui.css      # Dark-mode native stylesheet
├── template/                  # Scaffold created by `nave init`
│   ├── project.json           # Entry scene, window settings, target flags
│   ├── gameplay.nife          # User gameplay script compiled via `nifec --shared`
│   └── scenes/main.nave       # Default starter 3D scene
└── README.md
```

---

## 2. Prerequisites (Tracked in `DauphinDM/nife#70`)

### 2.1 Renderer (`lib/Vulkan.nife`)
- [ ] **Mesh Handles:** `Vulkan.UploadMesh(ref state, in vertices, in indices) -> u64` and `Vulkan.DestroyMesh(ref state, u64 mesh)`.
- [ ] **Indexed Drawing:** `u32` index buffer support (`vkCmdDrawIndexed`) to share vertices across triangles.
- [ ] **Multi-Draw Frame Loop:** Split single-mesh `Vulkan.Frame` into `BeginFrame(ref state)`, `DrawMesh(ref state, u64 mesh, u64 tex, in mvp, in model)`, and `EndFrame(ref state)`.
- [ ] **Textures & UVs:** Extend vertex layout to 44 bytes (`pos: f32x3`, `normal: f32x3`, `uv: f32x2`, `color: f32x3`) and add `Vulkan.LoadTexture(ref state, in canvas) -> u64` + `DestroyTexture`.
- [ ] **Unlit / Wireframe Pipeline Mode:** Secondary pipeline (or push-constant flag) for editor gizmos, bounding boxes, and selection outlines.

### 2.2 Math & Geometry (`lib/Vector.nife`, `lib/Matrix.nife`)
- [ ] **Value Structs:** `Copy` nominal structs `Vec2`, `Vec3`, `Vec4`, `Quat`, and `Mat4` (`[f32; 16]`).
- [ ] **Operator Overloading:** `+`, `-`, `*`, `/` on vectors and `Mat4 * Mat4`, `Mat4 * Vec4` so transform math eliminates temporary 64-byte `buffer` allocations.
- [ ] **Raycasting:** `Camera.ScreenPointToRay(in cam, f32 mouseX, f32 mouseY, f32 width, f32 height)` + `Collision.RayTriangle` / `RayPlane` for editor picking.

### 2.3 Asset Loaders & `std` Built-ins
- [ ] **Mesh Importer (`lib/Mesh.nife`):** Parse Wavefront `.obj` (positions, normals, UVs, triangulated faces) and binary glTF `.glb` into Vulkan vertex/index buffers.
- [ ] **File I/O (`std`):** `File.ReadAll(str path) -> buffer` (queries exact file size; returns empty buffer on failure) and `File.ModifiedTime(str path) -> i64` (for hot-reload polling).
- [ ] **Float Formatting (`std` / `Numbers`):** `Console.WriteF64` and `Numbers.FormatF64` for inspector readouts and scene serialization.

### 2.4 Window, Input & Real-Time Audio (`lib/Window.nife`, `lib/Audio.nife`)
- [ ] **Input State:** `Window.SetRelativeMouseMode(bool enabled)`, `Window.MouseDelta(ref i32 dx, ref i32 dy)`, `Window.MousePosition(ref i32 x, ref i32 y)`, `Window.IsKeyDown(i32 scancode) -> bool`, `Window.IsMouseDown(i32 button) -> bool`.
- [ ] **Frame Timer:** `Window.TicksNanos() -> u64` for monotonic `deltaTime` calculation.
- [ ] **Audio Device Output:** `Audio.OpenDevice(i32 sampleRate) -> u64`, `Audio.Queue(u64 dev, in buffer pcm)`, `Audio.ClearQueue(u64 dev)`, `Audio.CloseDevice(u64 dev)`.

---

## 3. Core Engine Subsystems

### 3.1 Data-Oriented ECS (`runtime/ecs.nife`)
Designed specifically around Nife's ownership model (no GC, no classes, `Copy` payloads in `Stack<T>`):
- **Entities:** Packed `u32` generational handles (`index: 20 bits`, `generation: 12 bits`) stored in `IntList` free-lists to prevent stale-reference bugs when entities are destroyed.
- **Components:** Dense `Stack<T>` arrays paired with sparse `IntMap` entity-to-slot lookup tables. Built-in `Copy` component structs:
  - `Transform` (`Vec3 pos`, `Vec3 rotEuler`, `Vec3 scale`, `i32 parentEntity`)
  - `MeshRenderer` (`u64 meshHandle`, `u64 textureHandle`, `Vec3 tint`, `bool visible`)
  - `CameraComponent` (`f32 fov`, `f32 near`, `f32 far`, `bool primary`)
  - `BoxCollider` (`Vec3 center`, `Vec3 halfExtents`, `bool isTrigger`)
  - `AudioSource` (`u64 clipHandle`, `f32 volume`, `bool loop`, `bool playOnStart`)
- **Frame Arena:** One `Arena` slab reset at the start of every frame (`Arena.Reset`) for temporary transform matrices, visible draw lists, and UI JSON messages.

### 3.2 C-ABI Gameplay Plugin Contract (`--shared`)
Because `str`, `buffer`, enums, and non-numeric structs cannot cross Nife's C ABI, user gameplay libraries (`gameplay.nife`) export purely numeric functions and structs:

```nife
// Exported by user gameplay.nife compiled with `nifec --shared`
export void NaveInit();
export void NaveUpdate(f32 dt);
export void NaveFixedUpdate(f32 fixedDt);
export void NaveShutdown();

// Imported by gameplay.nife from the Nave host (passed via function pointer table at init)
// All entity mutations use generational u32 entity IDs and numeric Vec3 structs:
// - HostGetTransform(u32 entity, ref Transform out) -> bool
// - HostSetTransform(u32 entity, in Transform value) -> bool
// - HostSpawnEntity() -> u32
// - HostDestroyEntity(u32 entity) -> bool
// - HostIsKeyDown(i32 key) -> bool
// - HostMouseDelta(ref i32 dx, ref i32 dy)
// - HostPlaySound(u32 audioEntity) -> bool
```

### 3.3 Hot-Reload Pipeline (`runtime/hot_reload.nife`)
1. Every 250 ms in Editor/Dev mode, `Nave` checks `File.ModifiedTime("gameplay.nife")`.
2. On change, `Nave` invokes `nifec --shared --target <host> -o build/gameplay_tmp.so gameplay.nife`.
3. If `nifec` exits `0`:
   - Calls `NaveShutdown()` on the old library and unloads it (`dlclose` / `FreeLibrary`).
   - Loads `gameplay_tmp.so` (`dlopen` / `LoadLibrary`), binds exported symbols, and calls `NaveInit()`.
   - Because all ECS component arrays and scene entities live in the host `Nave` process, **world state survives code reloads intact**.
4. If `nifec` exits `1`, `Nave` keeps the previous valid `.so` running and displays the compiler diagnostic (`path:line:col`) in the Neat status bar.

---

## 4. Scene File Format (`.nave`)

Human-readable UTF-8 JSON parsed via `lib/Json.nife`:

```json
{
  "version": 1,
  "name": "Main World",
  "ambientColor": [0.12, 0.14, 0.18],
  "entities": [
    {
      "id": 1,
      "name": "SunLightCamera",
      "transform": { "pos": [0.0, 3.0, 6.0], "rot": [-20.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0], "parent": 0 },
      "camera": { "fov": 60.0, "near": 0.1, "far": 200.0, "primary": true }
    },
    {
      "id": 2,
      "name": "Terrain",
      "transform": { "pos": [0.0, 0.0, 0.0], "rot": [0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0], "parent": 0 },
      "meshRenderer": { "mesh": "assets/terrain.obj", "texture": "assets/grass.bmp", "tint": [1.0, 1.0, 1.0] }
    }
  ]
}
```

---

## 5. Visual Editor Architecture (`editor/`)

### 5.1 Dual-Window Docked Layout
To maintain unthrottled 60+ FPS Vulkan swapchain rendering alongside native OS widgets:
- **Vulkan Viewport Window (`Window.OpenVulkan`):** Renders the live 3D scene, editor grid, wireframe selection bounds, and XYZ translation/rotation gizmos. Supports right-click + WASD fly-camera navigation.
- **Neat Control Window (`Neat.Open`):** Native GTK 3 (Linux) / Win32 (Windows) window containing:
  - **Top Toolbar:** `Play` / `Pause` / `Step` / `Hot-Reload` / `Save Scene` / `Build Release`.
  - **Left Panel (Scene Hierarchy):** Entity list with parent/child indentation, search filter, `+ Entity`, and `Delete`.
  - **Right Panel (Inspector):** `Vec3` sliders/inputs for Position, Rotation, Scale; mesh/texture selectors; camera & audio properties; plus custom script fields generated by `editor/codegen.py`.
  - **Bottom Panel (Asset Browser & Console):** Lists files in `assets/` and displays `nifec` compiler diagnostics or runtime logs.

### 5.2 Undo / Redo Command Stack
- Implemented using `Stack<EditCommand>` where `EditCommand` is a `Copy` payload enum:
  ```nife
  public enum EditCommand {
      MoveEntity(u32 entity, Vec3 oldPos, Vec3 newPos),
      RotateEntity(u32 entity, Vec3 oldRot, Vec3 newRot),
      ScaleEntity(u32 entity, Vec3 oldScale, Vec3 newScale),
      SetVisibility(u32 entity, bool oldVis, bool newVis),
  }
  ```
- `Ctrl+Z` pops from `undoStack`, applies the `old*` value, and pushes onto `redoStack`.

---

## 6. CLI & Standalone Packaging (`cli/main.nife`)

- `nave init <name>` — Copies `template/` into `<name>/` with starter `.nave` scene and `gameplay.nife`.
- `nave editor [project.json]` — Launches the dual-window Neat + Vulkan editor with live hot-reloading.
- `nave run [project.json]` — Runs the standalone game player without editor overhead.
