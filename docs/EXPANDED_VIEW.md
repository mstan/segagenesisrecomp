# Expanded raster capture for board consumers

The shared VDP can render horizontal slices beyond the hardware viewport.
Consumers provide projection data through `GVDPExpandedView`; they do not
carry a second renderer or change guest VRAM to render the extra picture.

`gvdp_capture_scanline_slice(vdp, line, row, x, width, view)` captures one
slice. `x` is relative to the hardware picture, so a negative value includes
the left margin. Each slice fits `GVDP_MAX_WIDTH`; adjacent slices can form a
wider canvas. Width zero, excessive width, invalid coordinates and invalid
raster inputs return zero. The caller supplies the row storage.

- `tiles` supplies a name-table entry for a scrolling-plane margin. It gets
  the screen position and unwrapped plane coordinates; returning false makes
  the span transparent. Pattern pixels and palette entries still come from
  the live VDP. The hardware viewport keeps its normal name table and window.
- `sprite_anchor` identifies presentation sprites that need `anchor_shift`.
  Expanded slices use signed sprite coordinates without hardware masking or
  sprite limits, so offscreen objects can appear in the added picture.
- The caller evaluates the hardware row once for guest-visible status. Slice
  capture preserves sprite overflow and collision flags. It does not accept
  presentation providers whose callback state cannot be captured safely.

`gvdp_capture_wide_scanline` supplies margin tiles for the normal configured
canvas. Existing capture and rendering functions use no expansion callbacks
and retain their hardware sprite rules. Expanded capture introduces no
serialized device state.

## Remembered controller assignments

The shared `PlayerInput` carries a controller model GUID and its one-based
order among devices of that model. `app_config_load/save` persist those two
fields. A live SDL instance plus one is transient and is never saved.

Call `gamepad_init_assigned_players(count)` at startup to reserve remembered
devices before filling automatic seats. Keyboard-only seats take no pad.
`gamepad_instance_for_order` and `gamepad_order_for_instance` translate between
the saved choice and the current device list. Hotplug uses the same assignment
logic. The existing `gamepad_init_players` plug-order API remains available.

These interfaces reconcile reusable device behavior from the retired 32X
snapshot into the shared components. There is no title-specific policy here;
board runners and title hooks supply the projection and seat choices.
