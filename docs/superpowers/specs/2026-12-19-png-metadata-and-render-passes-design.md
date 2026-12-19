# PNG metadata and layered render passes (design)

## Intent

Ryan wants two things from an export, like Blender's File Output node:

1. The exported PNG carries every setting needed to reproduce it, and
   dropping that PNG onto mcrt restores it (scene, camera, focus, all
   render settings).
2. Next to the PNG, a Photoshop file whose layers are the render passes
   that rebuild the image, so it can be composited and retouched (more
   emission, less indirect, a different water colour) without
   re-rendering.

## Goals

- PNG export (panel, MCP `export_png`, shot batch export) writes an
  `iTXt` chunk `mcrt` with JSON: mcrt version, source file + zone, camera,
  full settings (same JSON as presets), active shot name.
- Dropping a PNG with that chunk onto the window (or MCP `open_file`):
  if the stored source file exists and is not the open scene, open it
  first; then apply camera and settings. With an active shot, the
  settings land on that shot (normal shot override path). A PNG without
  the chunk: message "Este PNG no tiene ajustes de mcrt", nothing changes.
- A 32-bit linear PSD next to the PNG (`<name>_pases.psd`) whose visible
  light layers, in "Linear Dodge (Add)", sum exactly to the image before
  exposure/bloom/tonemapping:
  - Diffuse direct, Diffuse indirect, Glossy direct, Glossy indirect,
    Transmission (water/glass) direct and indirect, Volume (fog), Clouds,
    Emission, Environment (sky/HDRI seen directly or through specular).
  - Top layer "Final mcrt" (the tonemapped PNG image, stored linearised so
    it looks the same), visible by default, for reference.
  - Hidden utility layers: Albedo (diffuse colour), Glossy colour, Normal,
    Depth (normalised, near = white), Bloom.
- Export option "Exportar también PSD con pases", **on by default**
  (Ryan's call); MCP `export_png {passes: bool}` default true.
- OptiX, when active for the export, denoises the passes too (AOV mode),
  so the layers are as clean as the PNG. Without OptiX the passes are the
  raw accumulation, and the report says so.
- Memory: per-pass accumulation at export resolution goes through the
  existing export VRAM plan; if the passes do not fit, the PNG still
  exports and the message says the PSD was skipped and why.

## Non-goals

- Viewer passes / pass preview in the UI (export only).
- EXR, multilayer EXR, TIFF, PSB (> 30 000 px or > 2 GB files).
- Recreating mcrt's tonemapper/grading inside Photoshop.
- A user-facing headless option (a `--passes` flag exists only to verify the pass sum and the PSD; builder's call).

## Anti-goals

- Passes that do not add up to the beauty: the sum of light layers must
  match the pre-tonemap accumulation (measured, see Verification).
- Silent fallback: a skipped PSD or un-denoised passes must be reported.
- Any change to the image when passes are off (bit-identical PNG).

## Constraints

- One accumulation today (`accumImg`, `L +=` in ~15 places in
  `tracePath`): passes need a classification of each contribution by the
  first surface event (diffuse / glossy / transmission / none) and by
  direct (light reaching the first event) vs indirect.
- Materials: Lambertian, plus water/glass, plus LabPBR specular from
  texture packs. A mixed vertex is classified by the lobe its
  continuation sample picks (builder's call: exact NEE split per lobe is
  optional if cheap).
- VRAM at 4K: ~130 MB per RGBA32F pass; 12 light + utility passes ≈ 1.6
  GB. RTX 3060 12 GB shared with large scenes.
- No new dependency: PSD writer is hand-written; ZIP compression via the
  miniz already in the tree.
- Photoshop is not installed on the dev machine; Krita is (can open PSD).

## Approaches

- **A. 32-bit linear PSD with additive light passes (chosen).** Exact
  rebuild in Photoshop's 32-bit mode; tonemapping stays mcrt's (final
  layer on top) or the user's own.
- B. 16-bit display-referred PSD: final image + utility layers. Easy to
  retouch but layers do not sum to the image. Rejected: Ryan asked for
  passes that rebuild the image.
- C. Multilayer EXR (Blender's way). Photoshop opens EXR flattened
  without a plugin. Rejected for now.

## Decided

- Light passes include their colour (Blender "Combined" per type, i.e.
  (Dir+Ind)·Col already multiplied) so the PSD is a plain sum; colours
  are separate hidden utility layers. (Builder's call, agreed in spirit:
  "pases que reconstruyen la imagen".)
- PSD: RGB, 32 bits/channel, one layer per pass, blend mode `lddg`
  (Linear Dodge) for light passes, `norm` for the final and utility
  layers; merged image = beauty. ZIP compression (2) per channel.
- PNG metadata on by default ("Guardar ajustes en el PNG").

## Left to the builder

- Exact pass list wiring in the shader, buffer layout (one RGBA32F per
  pass or packed), OptiX AOV integration details, PSD details (layer
  names in Spanish, channel compression), metadata JSON schema version.

## Verification

- Passes off: PNG bit-identical to before (headless, demo_house).
- Sum of light passes vs beauty accumulation: max abs error per pixel
  (float) reported on demo_house and demo_world (emissives, water, fog).
- PSD opens in Krita (CLI export of the merged image and layer count);
  Photoshop check by Ryan.
- Drag-and-drop of an exported PNG restores the same render (re-export,
  pixel diff) in the GUI; MCP `open_file` on the PNG.
- VRAM and time cost of passes at 1080p and 4K on the RTX 3060.
