// Custom WPEPlatform display backend for plain X11 (Xlib), used by the Unix-like port.
// It replaces WPEPlatformGTK and GTK entirely: no GTK, no Qt. The display exposes the DRM device behind
// the EGL display so WPE WebKit renders with the GPU and hands over DMA-BUF buffers; without a DRM device
// WebKit falls back to WPEBufferSHM frames. Input is delivered as WPEEvent objects built from X11 events
// by engine/unix/engine_wpe.cpp.
#pragma once

#include <wpe/wpe-platform.h>
#include <X11/Xlib.h>

#ifdef __cplusplus
extern "C" {
#endif

// A WPEDisplay that uses an existing Xlib Display* for EGL initialization. The caller owns the
// Display* and keeps it open for the lifetime of the display.
WPEDisplay* wpe_x11_display_new(Display* xdisplay);
Display* wpe_x11_display_get_xdisplay(WPEDisplay* display);

// A WPEToplevel that tracks the view size and window state for one browser tab view.
WPEToplevel* wpe_x11_toplevel_new(WPEDisplay* display);

// Called by the WPEView subclass for every new frame. The callback must present the buffer and
// report it back with wpe_view_buffer_rendered()/wpe_view_buffer_released().
typedef gboolean (*WpeX11RenderBufferFunc)(WPEView* view, WPEBuffer* buffer,
    const WPERectangle* damage_rects, guint n_damage_rects, GError** error, gpointer user_data);

// Returns TRUE when view is a WPE X11 view and the callback was stored.
gboolean wpe_x11_view_set_render_func(WPEView* view, WpeX11RenderBufferFunc func, gpointer user_data);

#ifdef __cplusplus
}
#endif
