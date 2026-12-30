# Third-Party Notices

This repository is licensed under the [MIT License](LICENSE). No NVIDIA runtime binaries (such as `nvngx_latewarp.dll`) or proprietary NGX SDK headers are included.

Portions of the following files are adapted from an earlier MIT-licensed project:

## JeanueOW/reflex2warp (MIT)
- Source: <https://github.com/JeanueOW/reflex2warp>
- Adapted files:
  - `include/reflex2/draw_ahead.h` (velocity and braking Draw Ahead predictor)
  - `shaders/character_mask_cs.hlsl` (third-person foreground character protection mask)
  - `shaders/edge_blur_cs.hlsl` (narrow-strip post-warp edge reflection)
