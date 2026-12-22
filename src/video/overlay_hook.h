#pragma once
#include <d3d11.h>

namespace mar::video {

// Something drawn on top of the video in the same swap chain (the settings panel / HUD, and the
// idle screen while there is no video). All calls come from the video render thread, with the
// D3D11 context lock held, right after the video blit (or the idle clear) and before Present, so
// the overlay never needs a second swap chain or a copy of the decoded frame (the zero-copy Video
// Processor path is unchanged).
class IOverlayRenderer {
 public:
  virtual ~IOverlayRenderer() = default;
  // True while the panel or HUD is shown. The render loop then also redraws while no video arrives.
  virtual bool OverlayVisible() const = 0;
  // True while the overlay needs frequent redraws (interactive panel open).
  virtual bool OverlayInteractive() const = 0;
  // True if the overlay draws an idle (home) screen whenever no decoded picture is on screen.
  // Never consulted for video frames.
  virtual bool OverlayIdleScreen() const = 0;
  // idle: no decoded picture is on screen (background only), so the idle screen may be drawn.
  virtual void OverlayRender(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv,
                             int width, int height, bool idle) = 0;
  // A decoded picture replaced the idle screen (called once, on the first video frame after an
  // idle frame was drawn, instead of an OverlayRender call when nothing else is shown).
  virtual void OverlayIdleHidden() = 0;
  // Releases GPU resources; called on the render thread before the device goes away.
  virtual void OverlayShutdown() = 0;
};

}  // namespace mar::video
