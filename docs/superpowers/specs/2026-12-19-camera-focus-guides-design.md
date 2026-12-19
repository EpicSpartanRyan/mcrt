# Camera focus, lens and composition guides (design)

Date: 2026-12-19. Status: approved approach (A); this document is the design.

## Intent

Ryan wants Blender-style depth of field in mcrt (see the Blender "Focus on
Object" workflow: focus target, f-stop, blades, rotation, ratio, clip
start/end) that both a person and an AI agent over MCP can drive well. The
agent's problem is knowing *what* is at a given place in the image and
focusing exactly there; for that it gets the capture with photographic
guides drawn on it and a text table with the real distance and block at
each grid cell. The person gets a lens panel like Blender's and a
composition overlay button.

The use case is showcase renders of builds: cinematic or miniature
(tilt-shift) depth of field, composed by hand or by an agent on its own.

## Goals

1. **Focus on a point, locked to the world.** Focusing (left click, or an
   agent naming a cell) casts a ray from the camera through that point of
   the image; the first hit (alpha-cutout and glass respected, as the
   current pick) becomes the focus point in world space. While the camera
   moves, the focus distance follows that point (like Blender's Focus on
   Object). Each camera shot keeps its own focus point.
2. **Lens like Blender's:** focal length in mm (36 mm sensor, FOV shown
   next to it), depth of field on/off, f-stop, blades, rotation, ratio,
   clip start and clip end.
3. **Agent guides:** `capture_view` with `guides: true` returns 4 images of
   the same frame plus a text table:
   1. coordinate grid: 16 x 9 cells, columns A–P along the bottom, rows 1–9
      along the left, a dot at each cell centre;
   2. golden spiral + rule of thirds;
   3. sharpness zone + focus peaking;
   4. golden (phi) grid + golden triangles + 1:1 crop + safe areas;
   5. table (text): focus state and, per cell, the real distance and the
      block at the cell centre.
4. **Agent focus by cell:** `set_focus {cell: "F4"}` focuses the centre of
   F4; `set_focus {cell: "F4", x: -0.5, y: 0.2}` an offset inside the cell.
5. **User composition button:** a new icon button in the top-left row (next
   to AI, fast mode, Minecraft, shots) toggling the golden (phi) grid
   (orange lines) and a 1:1 crop frame over the viewport.

## Non-goals

- Depth map or ambient occlusion images for the agent (considered and
  dropped by Ryan).
- Guides in exported PNGs, quick screenshots or the headless renderer.
  Guides are framing aids, never part of the picture.
- Guides other than the two above in the user's viewport (the full set is
  for the agent only).
- Autofocus, focus pulling animation, bokeh textures, chromatic
  aberration.
- A headless CLI for guides or cell focus.

## Anti-goals (failure even if it "works")

- A guide image whose labels or lines don't match the real cell geometry,
  so "F4" focuses something other than what the agent sees in F4.
- A sharpness zone that is estimated from the image instead of the real
  per-pixel distance.
- Silent fallbacks: if the focus ray hits sky, if DLSS-RR mangles depth of
  field, or if a guide can't be produced, the reply and the panel say so
  with the reason.
- Sliders whose range does nothing visible (AGENTS.md: calibrate against
  real scenes, defaults included).
- The default view changing: with depth of field off, the image must stay
  identical to today's for the same camera.

## Constraints

- C++20, Vulkan 1.3 ray query, ImGui 1.91.9, Windows, RTX 3060 12 GB.
- 1 block = 1 m for the lens math.
- Existing pieces: thin-lens DOF in `cameraRay` (shaders/pathtrace.glsl,
  disk aperture `fu.camPos.w`, planar focus distance `fu.params.x`);
  `settings.aperture` / `settings.focusDistance` / `settings.fov`; the
  pick (`PathTracer::recordPick`, one pixel of the depth image) used by
  left click; MCP `set_camera.focus_on_target`; camera shots store
  camera + a partial settings JSON override (src/ui/Shots.h); curved
  world bends primary rays.
- Old presets, shots and MCP clients use `camera.fov`, `camera.aperture`,
  `camera.focusDistance`: they must keep loading with the same result.
- capture_view already waits for a current view (DLSS-RR frames counted).

## Approaches considered

- **A. CPU overlay on the capture + a dedicated distance probe (chosen).**
  When the agent asks for guides, a small probe pass casts pinhole rays
  through each pixel of a reduced grid and through each cell centre and
  reads back distance and hit material/UV; the guides are rasterised on
  the CPU over the captured LDR image. The viewport overlay uses the ImGui
  foreground draw list. Independent of ReSTIR/DLSS state, deterministic,
  costs nothing unless requested. Cost: line drawing exists twice
  (CPU raster for the agent, ImGui for the viewport), but it is small.
- B. Guides in the post shader using ReSTIR's G-buffer depth: one code
  path, but text in a shader is awkward and the depth doesn't exist with
  ReSTIR off (special case or silent gap). Rejected.
- C. ImGui rendered into an offscreen image for the agent too: one drawing
  code path, but needs a second ImGui render target in Vulkan for what is
  a few lines of CPU code. Rejected.

## Design

### Focus

- New settings (camera group): `focusMode` = `distance` | `point`,
  `focusPoint` (vec3, world). `focusDistance` stays.
- `point` mode: every frame the effective focus distance is the depth of
  `focusPoint` measured the way the shader's thin lens measures it
  (planar, along the view axis; with the curved world, in the same space
  the primary ray is traced in). If the point ends up behind the camera,
  use the last valid distance and say so in the status line.
- Left click: ray through the clicked pixel (pinhole, no lens offset, no
  jitter), first hit -> `focusMode = point`, `focusPoint = hit`. Message as
  today ("Enfoque a 12.3 bloques", plus the block name).
- Moving the "Distancia de enfoque" slider switches to `distance` mode.
- Because focus lives in settings, the active shot stores it as a normal
  override (existing shot override mechanism, no new shot fields).
- MCP `set_focus`:
  - `{cell: "F4", x?: number, y?: number}`: x, y in [-1, 1] inside the
    cell, 0,0 = centre, ±1 = cell edges, +x right, +y down (rows grow
    downward). Cells are the 16 x 9 grid of the *output* image.
  - `{point: [x, y, z]}`: focus a world point directly.
  - `{distance: d}`: distance mode.
  - Reply: mode, focus point, distance, cell, block name, and the sharp
    range (near/far limits, see below). Sky hit: error "el rayo por F4 no
    toca nada (cielo)", focus unchanged.
  - `set_camera.focus_on_target` keeps working (distance mode at the
    pivot distance).

### Lens

- Panel "Cámara" becomes a Blender-like lens section:
  - Distancia focal (mm) with the FOV in degrees shown and editable next to
    it; sensor 36 mm (builder's call: full-frame 24 mm on the vertical axis,
    so focal = 12 / tan(fov/2) does not change with the window aspect). Store one source of truth (builder's call) and keep
    `camera.fov` readable/writable in presets and MCP.
  - Profundidad de campo (checkbox). Off = pinhole, image identical to
    today.
  - Enfoque: point (with the block name and coordinates shown, and a button
    to clear it) or distance slider.
  - f-stop: aperture radius = focal / (2 x f-stop), in blocks (m).
    `camera.aperture` (radius) stays accepted in old presets/MCP and is
    converted.
  - Aspas (0 = round, 3–16 polygon), Rotación (deg), Ratio (anamorphic,
    Blender semantics).
  - Clip start / clip end: primary rays start at clip start and stop at
    clip end (beyond = what the miss path shows). Secondary rays are not
    clipped.
- Calibrate ranges and defaults on demo_house, demo_world and the
  showcase schematic (scratchpad) on the RTX 3060: the f-stop slider must
  span "barely visible" to strong miniature; the default must produce a
  visible but tasteful effect when DOF is switched on. Record measured
  values in the commit message.
- DLSS-RR with depth of field: measure. If it degrades the blur (smears
  bokeh, flickers), the panel and get_state say so with the reason; no
  silent switch.

### Distance probe (shared by guides and focus)

- A compute pass (or an entry in the path tracer) that traces pinhole
  primary rays exactly as the camera does (same matrices, curved world,
  alpha cutout, glass), without lens offset or jitter, for a list of
  output-image points. Writes per point: planar distance (or "miss") and
  something that identifies the block.
- Block identity: the texture tile at the hit UV, named via the atlas index
  that `ResourcePack.cpp` already builds (vanilla texture name, e.g.
  `stone_bricks`); fall back to the material name when the tile is unknown,
  and say which in the table.
- Points: the 16 x 9 cell centres (table), the requested focus point, and a
  reduced per-pixel grid (e.g. 1/4 of the capture size) for the sharpness
  zone and peaking.

### Agent guide images (`capture_view`)

- New argument `guides` (bool, default false). Default behaviour unchanged
  (one image).
- With guides: capture the current frame once, probe once, then produce the
  4 images (same size rules as today's `max_size`) and one text block.
- Sharpness zone (image 3): from the probe distances and the thin-lens
  circle of confusion at the output resolution: in focus where the blur
  radius < 1 output pixel (tunable constant, calibrated), tinted green;
  nearer than the sharp range tinted blue, farther tinted orange. DOF off:
  everything in focus, and the text says DOF is off.
- Focus peaking (image 3): strong luminance edges of the captured image
  inside the in-focus zone, in red.
- Golden spiral (image 2): Fibonacci squares stretched to the frame (as
  Blender), corner chosen automatically or bottom-right by default
  (builder's call; state it in the tool description). Thirds dashed white.
- Image 4: phi lines at 38.2 / 61.8 %, golden triangles (diagonal + the two
  perpendiculars), 1:1 crop with the outside dimmed, action safe 93 % and
  title safe 80 %.
- Labels: column letters at the bottom, row numbers at the left, on every
  image that has the grid (image 1 at least; builder may add the small
  labels to all 4 so the agent can cross-reference).
- Text table: focus mode, point, distance, f-stop, focal, DOF on/off, sharp
  range near/far; then a 9 x 16 distance matrix (rows 1–9, columns A–P,
  "—" for sky) and a 9 x 16 block matrix (short names). The reference
  mockup is `scratchpad/guides/guias.html` (not part of the repo).

### User composition button

- New icon in the top-left button row, tooltip "Guías de composición".
  On: golden (phi) grid lines in orange and a 1:1 crop frame (outside
  dimmed) drawn over the viewport image area with the ImGui foreground
  draw list. Not drawn in exports or screenshots. State persists like the
  other toggles (builder's call where).

### get_state / settings schema

- get_state camera: focal length, fov, DOF on/off, f-stop, blades,
  rotation, ratio, clip start/end, focus mode/point/distance, and the
  current sharp range.
- settingsSchema documents the new keys with their calibrated UI ranges.

## Verification

- Build; headless convert smoke on samples; CI after push (Ryan pushes).
- DOF off: headless render identical (or within noise of the same seed)
  to the current binary for demo_house.
- MCP end to end on one window: `set_focus {cell}` on demo_house, then
  `capture_view {guides:true}`: the table's cell distance matches the
  reply of set_focus, and the zone image shows that cell green.
- Shots: two shots with different focus points keep their focus when
  switching and when exporting PNGs.
- Measure the cost of a guides capture (ms) and the per-sample cost of DOF
  with blades.
- State plainly what was not verified on real input (mouse, button).

## Left to the builder

- Exact storage (focal vs fov as source of truth), file layout of the CPU
  raster and font (ImGui's font atlas is available on the CPU).
- Probe implementation details and readback sync.
- Spiral corner default and label placement.
- Persistence of the composition-button state.

## Builder's calls and measurements (2026-12-19)

- Source of truth stays `camera.fov`; focal length is derived (24 mm
  vertical sensor). `camera.focusMode` is "point" or "distance".
- Probe: `shaders/probe.comp` on the trace descriptor set, synchronous,
  using the uniforms of the last frame of the view (so set_focus waits for
  a current view). Warm cost 3 ms for ~22k points; the first call compiles
  the pipeline (~1.9 s).
- CPU raster with an embedded 5x7 bitmap font (`src/app/CaptureGuides.*`),
  not ImGui's atlas. Spiral eye bottom-right. Labels on all 4 images.
  Guide images ~170-210 ms at 800x450. Sharpness is measured in pixels of
  the viewer output (stated in the table).
- Composition-button state is not persisted.
- DOF off: headless render bit-identical to the previous binary
  (demo_house 640x360 64 spp, curved world on).
- f-stop: on demo_house / demo_world framed, f/0.02 strong miniature,
  f/0.05 (default) soft, f/0.2 and above invisible at that distance (only
  close-ups). UI range 0.01-4, log.
- DOF cost: within noise (1922-1932 ms/frame both ways at 1600x900,
  10 spp). DLSS-RR keeps the blur in a still view (gradient energy +3 %
  in the out-of-focus foreground vs 512 accumulated samples); motion not
  measured, so the panel shows no warning.
