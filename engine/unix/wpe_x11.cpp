// Custom WPEPlatform implementation for plain X11 (Xlib) + EGL on X11.
// Three small GObject classes implement the WPEPlatform X11 backend (no GTK):
//   WpeX11Display  (WPEDisplay)  - X11 connection and EGLDisplay, creates views and toplevels
//   WpeX11Toplevel (WPEToplevel) - size/state tracking; the browser window belongs to the frontend
//   WpeX11View     (WPEView)     - forwards rendered WPEBuffer frames to the engine's callback
// WebKit renders in its own web process. When a DRM device is found (the GPU behind the EGL
// display) the display exposes it through WPEDisplayClass::get_drm_device, so WebKit allocates
// GPU buffers and hands over DMA-BUF frames. Without a DRM device WebKit uses shared-memory
// buffers. Input events are built and sent by engine/unix/engine_wpe.cpp.
#ifndef _WIN32
#ifndef __APPLE__

#include "wpe_x11.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

GType wpe_x11_view_get_type(void);
GType wpe_x11_toplevel_get_type(void);

// ---------------------------------------------------------------------------------------------
// WpeX11Display
// ---------------------------------------------------------------------------------------------

typedef struct _WpeX11Display WpeX11Display;
struct _WpeX11Display {
    WPEDisplay parent;
    Display* xdisplay;
    EGLDisplay egl_display;
    WPEDRMDevice* drm_device;
    gboolean drm_checked;
};
typedef struct _WpeX11DisplayClass WpeX11DisplayClass;
struct _WpeX11DisplayClass {
    WPEDisplayClass parent_class;
};

#define WPE_X11_TYPE_DISPLAY (wpe_x11_display_get_type())
#define WPE_X11_DISPLAY(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), WPE_X11_TYPE_DISPLAY, WpeX11Display))
#define WPE_X11_IS_DISPLAY(obj) (G_TYPE_CHECK_INSTANCE_TYPE((obj), WPE_X11_TYPE_DISPLAY))

GType wpe_x11_display_get_type(void);
G_DEFINE_TYPE(WpeX11Display, wpe_x11_display, WPE_TYPE_DISPLAY)

enum {
    DISPLAY_PROP_0,
    DISPLAY_PROP_XDISPLAY
};

static void wpe_x11_display_set_property(GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec)
{
    switch (prop_id) {
    case DISPLAY_PROP_XDISPLAY:
        WPE_X11_DISPLAY(object)->xdisplay = static_cast<Display*>(g_value_get_pointer(value));
        break;
    default:
        if (G_OBJECT_CLASS(wpe_x11_display_parent_class)->set_property)
            G_OBJECT_CLASS(wpe_x11_display_parent_class)->set_property(object, prop_id, value, pspec);
        else
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
        break;
    }
}

// Finds the DRM device that backs the EGL display. Prefer the device reported by EGL
// (EGL_EXT_device_query); if the EGL implementation cannot report it, fall back to the first
// usable DRM render node.
static WPEDRMDevice* wpe_x11_find_drm_device(EGLDisplay egl_display)
{
    const char* extensions = eglQueryString(egl_display, EGL_EXTENSIONS);
    if (extensions && std::strstr(extensions, "EGL_EXT_device_query") && std::strstr(extensions, "EGL_EXT_device_enumeration")) {
        auto queryDisplayAttrib = reinterpret_cast<PFNEGLQUERYDISPLAYATTRIBEXTPROC>(eglGetProcAddress("eglQueryDisplayAttribEXT"));
        auto queryDeviceString = reinterpret_cast<PFNEGLQUERYDEVICESTRINGEXTPROC>(eglGetProcAddress("eglQueryDeviceStringEXT"));
        if (queryDisplayAttrib && queryDeviceString) {
            EGLAttrib device_value = 0;
            if (queryDisplayAttrib(egl_display, EGL_DEVICE_EXT, &device_value) && device_value) {
                auto device = reinterpret_cast<EGLDeviceEXT>(device_value);
                const char* primary = queryDeviceString(device, EGL_DRM_DEVICE_FILE_EXT);
                const char* render = queryDeviceString(device, EGL_DRM_RENDER_NODE_FILE_EXT);
                if (primary || render) {
                    if (WPEDRMDevice* drm = wpe_drm_device_new(primary, render))
                        return drm;
                }
            }
        }
    }
    for (int index = 128; index < 136; ++index) {
        char path[64];
        std::snprintf(path, sizeof(path), "/dev/dri/renderD%d", index);
        if (access(path, R_OK | W_OK) != 0)
            continue;
        if (WPEDRMDevice* drm = wpe_drm_device_new(nullptr, path))
            return drm;
    }
    return nullptr;
}

static void wpe_x11_display_ensure_drm_device(WpeX11Display* self)
{
    if (self->drm_checked)
        return;
    self->drm_checked = TRUE;
    if (self->egl_display == EGL_NO_DISPLAY)
        return;
    self->drm_device = wpe_x11_find_drm_device(self->egl_display);
    if (self->drm_device) {
        const char* primary = wpe_drm_device_get_primary_node(self->drm_device);
        const char* render = wpe_drm_device_get_render_node(self->drm_device);
        std::fprintf(stderr, "gwb: WebKit GPU buffer sharing enabled (%s%s%s)\n", primary ? primary : "", primary && render ? ", " : "", render ? render : "DRM device");
    } else {
        std::fprintf(stderr, "gwb: no DRM device found; WebKit uses shared-memory frames (no GPU buffer sharing)\n");
    }
}

static gboolean wpe_x11_display_connect(WPEDisplay* display, GError** error)
{
    WpeX11Display* self = WPE_X11_DISPLAY(display);
    if (!self->xdisplay) {
        g_set_error_literal(error, WPE_DISPLAY_ERROR, WPE_DISPLAY_ERROR_CONNECTION_FAILED,
            "No X11 display was provided");
        return FALSE;
    }

    if (self->egl_display == EGL_NO_DISPLAY) {
        self->egl_display = eglGetDisplay((EGLNativeDisplayType)self->xdisplay);
        if (self->egl_display == EGL_NO_DISPLAY)
            self->egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    }
    if (self->egl_display == EGL_NO_DISPLAY || !eglInitialize(self->egl_display, nullptr, nullptr)) {
        g_set_error_literal(error, WPE_DISPLAY_ERROR, WPE_DISPLAY_ERROR_CONNECTION_FAILED,
            "Could not initialize EGL for the X11 display (is a working EGL implementation installed?)");
        self->egl_display = EGL_NO_DISPLAY;
        return FALSE;
    }
    wpe_x11_display_ensure_drm_device(self);
    return TRUE;
}

static WPEDRMDevice* wpe_x11_display_get_drm_device(WPEDisplay* display)
{
    WpeX11Display* self = WPE_X11_DISPLAY(display);
    wpe_x11_display_ensure_drm_device(self);
    return self->drm_device;
}

static gpointer wpe_x11_display_get_egl_display(WPEDisplay* display, GError** error)
{
    WpeX11Display* self = WPE_X11_DISPLAY(display);
    if (self->egl_display == EGL_NO_DISPLAY) {
        g_set_error_literal(error, WPE_DISPLAY_ERROR, WPE_DISPLAY_ERROR_NOT_SUPPORTED,
            "No EGL display available");
        return nullptr;
    }
    return self->egl_display;
}

static WPEView* wpe_x11_display_create_view(WPEDisplay* display)
{
    return WPE_VIEW(g_object_new(wpe_x11_view_get_type(), "display", display, nullptr));
}

static WPEToplevel* wpe_x11_display_create_toplevel(WPEDisplay* display, guint max_views)
{
    return WPE_TOPLEVEL(g_object_new(wpe_x11_toplevel_get_type(), "display", display, "max-views", max_views, nullptr));
}

static void wpe_x11_display_dispose(GObject* object)
{
    WpeX11Display* self = WPE_X11_DISPLAY(object);
    g_clear_pointer(&self->drm_device, wpe_drm_device_unref);
    G_OBJECT_CLASS(wpe_x11_display_parent_class)->dispose(object);
}

static void wpe_x11_display_class_init(WpeX11DisplayClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->set_property = wpe_x11_display_set_property;
    object_class->dispose = wpe_x11_display_dispose;

    g_object_class_install_property(object_class, DISPLAY_PROP_XDISPLAY,
        g_param_spec_pointer("xdisplay", nullptr, nullptr,
            static_cast<GParamFlags>(G_PARAM_WRITABLE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS)));

    WPEDisplayClass* display_class = WPE_DISPLAY_CLASS(klass);
    display_class->connect = wpe_x11_display_connect;
    display_class->get_drm_device = wpe_x11_display_get_drm_device;
    display_class->get_egl_display = wpe_x11_display_get_egl_display;
    display_class->create_view = wpe_x11_display_create_view;
    display_class->create_toplevel = wpe_x11_display_create_toplevel;
}

static void wpe_x11_display_init(WpeX11Display* self)
{
    self->xdisplay = nullptr;
    self->egl_display = EGL_NO_DISPLAY;
    self->drm_device = nullptr;
    self->drm_checked = FALSE;
}

// ---------------------------------------------------------------------------------------------
// WpeX11Toplevel
// ---------------------------------------------------------------------------------------------

typedef struct _WpeX11Toplevel WpeX11Toplevel;
struct _WpeX11Toplevel {
    WPEToplevel parent;
};
typedef struct _WpeX11ToplevelClass WpeX11ToplevelClass;
struct _WpeX11ToplevelClass {
    WPEToplevelClass parent_class;
};

#define WPE_X11_TYPE_TOPLEVEL (wpe_x11_toplevel_get_type())
#define WPE_X11_TOPLEVEL(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), WPE_X11_TYPE_TOPLEVEL, WpeX11Toplevel))

GType wpe_x11_toplevel_get_type(void);
G_DEFINE_TYPE(WpeX11Toplevel, wpe_x11_toplevel, WPE_TYPE_TOPLEVEL)

static void wpe_x11_toplevel_constructed(GObject* object)
{
    G_OBJECT_CLASS(wpe_x11_toplevel_parent_class)->constructed(object);
    wpe_toplevel_state_changed(WPE_TOPLEVEL(object), WPE_TOPLEVEL_STATE_ACTIVE);
}

static void wpe_x11_toplevel_set_title(WPEToplevel*, const char*)
{
    // The frontend sets the X11 window title from WebKitWebView::notify::title.
}

static gboolean wpe_x11_toplevel_resize(WPEToplevel* toplevel, int width, int height)
{
    wpe_toplevel_resized(toplevel, width, height);
    return TRUE;
}

static gboolean wpe_x11_toplevel_set_fullscreen(WPEToplevel* toplevel, gboolean fullscreen)
{
    WPEToplevelState state = wpe_toplevel_get_state(toplevel);
    if (fullscreen)
        state = static_cast<WPEToplevelState>(state | WPE_TOPLEVEL_STATE_FULLSCREEN);
    else
        state = static_cast<WPEToplevelState>(state & ~WPE_TOPLEVEL_STATE_FULLSCREEN);
    wpe_toplevel_state_changed(toplevel, state);
    return TRUE;
}

static gboolean wpe_x11_toplevel_set_maximized(WPEToplevel* toplevel, gboolean maximized)
{
    WPEToplevelState state = wpe_toplevel_get_state(toplevel);
    if (maximized)
        state = static_cast<WPEToplevelState>(state | WPE_TOPLEVEL_STATE_MAXIMIZED);
    else
        state = static_cast<WPEToplevelState>(state & ~WPE_TOPLEVEL_STATE_MAXIMIZED);
    wpe_toplevel_state_changed(toplevel, state);
    return TRUE;
}

static void wpe_x11_toplevel_class_init(WpeX11ToplevelClass* klass)
{
    G_OBJECT_CLASS(klass)->constructed = wpe_x11_toplevel_constructed;

    WPEToplevelClass* toplevel_class = WPE_TOPLEVEL_CLASS(klass);
    toplevel_class->set_title = wpe_x11_toplevel_set_title;
    toplevel_class->resize = wpe_x11_toplevel_resize;
    toplevel_class->set_fullscreen = wpe_x11_toplevel_set_fullscreen;
    toplevel_class->set_maximized = wpe_x11_toplevel_set_maximized;
}

static void wpe_x11_toplevel_init(WpeX11Toplevel*)
{
}

// ---------------------------------------------------------------------------------------------
// WpeX11View
// ---------------------------------------------------------------------------------------------

typedef struct _WpeX11View WpeX11View;
struct _WpeX11View {
    WPEView parent;
    WpeX11RenderBufferFunc render_func;
    gpointer render_user_data;
};
typedef struct _WpeX11ViewClass WpeX11ViewClass;
struct _WpeX11ViewClass {
    WPEViewClass parent_class;
};

#define WPE_X11_TYPE_VIEW (wpe_x11_view_get_type())
#define WPE_X11_VIEW(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), WPE_X11_TYPE_VIEW, WpeX11View))
#define WPE_X11_IS_VIEW(obj) (G_TYPE_CHECK_INSTANCE_TYPE((obj), WPE_X11_TYPE_VIEW))

GType wpe_x11_view_get_type(void);
G_DEFINE_TYPE(WpeX11View, wpe_x11_view, WPE_TYPE_VIEW)

static gboolean wpe_x11_view_render_buffer(WPEView* view, WPEBuffer* buffer,
    const WPERectangle* damage_rects, guint n_damage_rects, GError** error)
{
    WpeX11View* self = WPE_X11_VIEW(view);
    if (!self->render_func) {
        g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED,
            "No X11 renderer is attached to this WPE view");
        return FALSE;
    }
    return self->render_func(view, buffer, damage_rects, n_damage_rects, error, self->render_user_data);
}

static void wpe_x11_view_class_init(WpeX11ViewClass* klass)
{
    WPE_VIEW_CLASS(klass)->render_buffer = wpe_x11_view_render_buffer;
}

static void wpe_x11_view_init(WpeX11View* self)
{
    self->render_func = nullptr;
    self->render_user_data = nullptr;
}

// ---------------------------------------------------------------------------------------------
// Public C API
// ---------------------------------------------------------------------------------------------

extern "C" {

WPEDisplay* wpe_x11_display_new(Display* xdisplay)
{
    return WPE_DISPLAY(g_object_new(WPE_X11_TYPE_DISPLAY, "xdisplay", xdisplay, nullptr));
}

Display* wpe_x11_display_get_xdisplay(WPEDisplay* display)
{
    if (!display || !WPE_X11_IS_DISPLAY(display))
        return nullptr;
    return WPE_X11_DISPLAY(display)->xdisplay;
}

WPEToplevel* wpe_x11_toplevel_new(WPEDisplay* display)
{
    if (!display || !WPE_X11_IS_DISPLAY(display))
        return nullptr;
    return WPE_TOPLEVEL(g_object_new(WPE_X11_TYPE_TOPLEVEL, "display", display, "max-views", 0u, nullptr));
}

gboolean wpe_x11_view_set_render_func(WPEView* view, WpeX11RenderBufferFunc func, gpointer user_data)
{
    if (!view || !WPE_X11_IS_VIEW(view))
        return FALSE;
    WpeX11View* self = WPE_X11_VIEW(view);
    self->render_func = func;
    self->render_user_data = user_data;
    return TRUE;
}

} // extern "C"

#endif // !__APPLE__
#endif // !_WIN32
