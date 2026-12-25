// Unix-like engine: WPE WebKit 2.54 (wpe-webkit-2.0 + WPEPlatform 2.54) rendered into a plain
// X11 window through a custom WPEPlatform display implementation (engine/unix/wpe_x11.cpp).
// There is no Qt, no GTK, no WPEPlatformGTK and no WebKitGTK. When the display exposes a DRM
// device, WPE WebKit renders with the GPU and hands over DMA-BUF frames; this engine imports them
// as EGLImages, composites them with GLES2 and copies the result into an X11 pixmap. Without GPU
// sharing it falls back to shared-memory frames blitted directly into the pixmap. The pixmap is
// painted into the host X11 window; X11 input events are translated to WPEEvent objects. One WPE
// display and one network session per profile are shared by all tabs, and background tabs stay
// unmapped so they do not render.
#ifndef _WIN32
#ifndef __APPLE__

#include "browser/engine.hpp"
#include "browser/json.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"
#include "wpe_x11.h"

#include <jsc/jsc.h>
#include <wpe/webkit.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace browser {

namespace {

// One WPE X11 display and one network session per profile are shared by every tab. This keeps a
// single EGL connection, a single set of caches and one network process per profile instead of
// duplicating them per tab.
WPEDisplay* sharedWpeDisplay(Display* xdisplay)
{
    static WPEDisplay* display = nullptr;
    static bool attempted = false;
    if (attempted)
        return display;
    attempted = true;
    if (!xdisplay) {
        std::fprintf(stderr, "gwb: no X11 display available for WPE\n");
        return nullptr;
    }
    display = wpe_x11_display_new(xdisplay);
    if (!display) {
        std::fprintf(stderr, "gwb: could not create the WPE X11 display\n");
        return nullptr;
    }
    // The engine attaches each WPE view to its own toplevel in the constructor.
    wpe_settings_set_boolean(wpe_display_get_settings(display), WPE_SETTING_CREATE_VIEWS_WITH_A_TOPLEVEL, FALSE,
        WPE_SETTINGS_SOURCE_APPLICATION, nullptr);
    GError* error = nullptr;
    if (!wpe_display_connect(display, &error)) {
        std::fprintf(stderr, "gwb: WPE display connection failed: %s\n", error && error->message ? error->message : "unknown error");
        g_clear_error(&error);
        g_object_unref(display);
        display = nullptr;
        return nullptr;
    }
    wpe_display_set_primary(display);
    return display;
}

WebKitNetworkSession* sharedNetworkSession(const EngineOptions& options)
{
    static std::map<std::string, WebKitNetworkSession*> sessions;
    std::string key;
    if (options.privateMode) {
        key = std::string(1, '\x01') + "private";
    } else if (!options.dataDirectory.empty()) {
        key = options.dataDirectory;
    } else {
        key = std::string(1, '\x01') + "default";
    }
    auto it = sessions.find(key);
    if (it != sessions.end())
        return static_cast<WebKitNetworkSession*>(g_object_ref(it->second));

    WebKitNetworkSession* session = nullptr;
    if (options.privateMode || options.dataDirectory.empty()) {
        session = webkit_network_session_new_ephemeral();
    } else {
        std::string websiteData = util::pathJoin(options.dataDirectory, "webkit-data");
        std::string cacheDir = util::pathJoin(options.dataDirectory, "webkit-cache");
        util::ensureDir(websiteData);
        util::ensureDir(cacheDir);
        session = webkit_network_session_new(websiteData.c_str(), cacheDir.c_str());
    }
    if (!session)
        return nullptr;
    sessions.emplace(key, session);
    return static_cast<WebKitNetworkSession*>(g_object_ref(session));
}

// One WebKitWebContext per profile is shared by every tab, so all views use the same web
// process pool and cache configuration. On low-end machines the cache model is reduced.
WebKitWebContext* sharedWebContext(const EngineOptions& options, bool lowEnd)
{
    static std::map<std::string, WebKitWebContext*> contexts;
    std::string key;
    if (options.privateMode) {
        key = std::string(1, '\x01') + "private";
    } else if (!options.dataDirectory.empty()) {
        key = options.dataDirectory;
    } else {
        key = std::string(1, '\x01') + "default";
    }
    auto it = contexts.find(key);
    if (it != contexts.end())
        return WEBKIT_WEB_CONTEXT(g_object_ref(it->second));

    WebKitWebContext* context = webkit_web_context_new();
    if (!context)
        return nullptr;
    webkit_web_context_set_cache_model(context,
        lowEnd ? WEBKIT_CACHE_MODEL_DOCUMENT_BROWSER : WEBKIT_CACHE_MODEL_WEB_BROWSER);
    contexts.emplace(key, context);
    return context;
}

// Low-end machines get a smaller WebKit memory budget so the web process releases memory
// sooner instead of swapping or being killed by the system. The settings are global to the
// WebKit UI process (applies to every web process created afterwards).
void applyLowEndMemoryPressure()
{
    static bool applied = false;
    if (applied)
        return;
    applied = true;
    WebKitMemoryPressureSettings* pressure = webkit_memory_pressure_settings_new();
    if (!pressure)
        return;
    webkit_memory_pressure_settings_set_memory_limit(pressure, 768);
    webkit_memory_pressure_settings_set_conservative_threshold(pressure, 0.35);
    webkit_memory_pressure_settings_set_strict_threshold(pressure, 0.55);
    webkit_memory_pressure_settings_set_poll_interval(pressure, 2.0);
    webkit_network_session_set_memory_pressure_settings(pressure);
    webkit_memory_pressure_settings_free(pressure);
}

// Composites GPU-shared DMA-BUF frames into pixels for the X11 pixmap. Shared per EGLDisplay so
// all tabs reuse one GL context; rendering happens on the main thread from the WPE render callback.
class EglCompositor {
public:
    static EglCompositor* get(EGLDisplay eglDisplay)
    {
        static std::map<EGLDisplay, std::unique_ptr<EglCompositor>> cache;
        auto it = cache.find(eglDisplay);
        if (it != cache.end())
            return it->second.get();
        auto compositor = std::unique_ptr<EglCompositor>(new EglCompositor());
        if (!compositor->initialize(eglDisplay)) {
            compositor->destroy();
            std::fprintf(stderr, "gwb: EGL image compositor unavailable; GPU buffers fall back to CPU copies\n");
            cache.emplace(eglDisplay, nullptr);
            return nullptr;
        }
        EglCompositor* raw = compositor.get();
        cache.emplace(eglDisplay, std::move(compositor));
        return raw;
    }

    // Renders image into out as top-down BGRX pixels (X11 24/32-bit layout).
    bool compose(EGLImage image, int width, int height, std::vector<guint8>& out)
    {
        if (!context_ || !imageTarget_ || !texture_ || width <= 0 || height <= 0)
            return false;
        if (!eglMakeCurrent(display_, surface_, surface_, context_))
            return false;
        while (glGetError() != GL_NO_ERROR) { }
        bool ok = false;
        do {
            if (!ensureFramebuffer(width, height))
                break;
            glBindTexture(GL_TEXTURE_2D, texture_);
            imageTarget_(GL_TEXTURE_2D, image);
            if (glGetError() != GL_NO_ERROR)
                break;
            glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
            glViewport(0, 0, width, height);
            glUseProgram(program_);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, texture_);
            glUniform1i(sampler_, 0);
            glBindBuffer(GL_ARRAY_BUFFER, vbo_);
            glEnableVertexAttribArray(static_cast<GLuint>(position_));
            glVertexAttribPointer(static_cast<GLuint>(position_), 2, GL_FLOAT, GL_FALSE, 0, nullptr);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            glDisableVertexAttribArray(static_cast<GLuint>(position_));
            const size_t rowBytes = static_cast<size_t>(width) * 4u;
            readback_.resize(rowBytes * static_cast<size_t>(height));
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, readback_.data());
            if (glGetError() != GL_NO_ERROR)
                break;
            // FBO row 0 is the bottom row (OpenGL origin is bottom-left) and glReadPixels returns
            // RGBA bytes; the X11 pixel layout is top-down BGRX on little-endian systems.
            out.resize(rowBytes * static_cast<size_t>(height));
            for (int y = 0; y < height; ++y) {
                const guint8* src = readback_.data() + rowBytes * static_cast<size_t>(height - 1 - y);
                guint8* dst = out.data() + rowBytes * static_cast<size_t>(y);
                for (int x = 0; x < width; ++x) {
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                    dst[3] = 255;
                    src += 4;
                    dst += 4;
                }
            }
            ok = true;
        } while (false);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glUseProgram(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        return ok;
    }

private:
    bool initialize(EGLDisplay eglDisplay)
    {
        display_ = eglDisplay;
        const char* extensions = eglQueryString(display_, EGL_EXTENSIONS);
        if (!extensions || !std::strstr(extensions, "EGL_KHR_image_base"))
            return false;
        imageTarget_ = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
        if (!imageTarget_ || !eglBindAPI(EGL_OPENGL_ES_API))
            return false;
        EGLint configAttribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
        EGLConfig config = nullptr;
        EGLint count = 0;
        if (!eglChooseConfig(display_, configAttribs, &config, 1, &count) || count < 1) {
            EGLint fallbackAttribs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
            if (!eglChooseConfig(display_, fallbackAttribs, &config, 1, &count) || count < 1)
                return false;
        }
        const EGLint contextAttribs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
        context_ = eglCreateContext(display_, config, EGL_NO_CONTEXT, contextAttribs);
        if (context_ == EGL_NO_CONTEXT)
            return false;
        const EGLint surfaceAttribs[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
        surface_ = eglCreatePbufferSurface(display_, config, surfaceAttribs);
        if (surface_ == EGL_NO_SURFACE)
            return false;
        if (!eglMakeCurrent(display_, surface_, surface_, context_))
            return false;
        bool ok = createProgram();
        if (ok) {
            glGenTextures(1, &texture_);
            ok = texture_ != 0;
            if (ok) {
                glBindTexture(GL_TEXTURE_2D, texture_);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glBindTexture(GL_TEXTURE_2D, 0);
            }
        }
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        return ok;
    }

    static GLuint compileShader(GLenum type, const char* source)
    {
        GLuint shader = glCreateShader(type);
        if (!shader)
            return 0;
        glShaderSource(shader, 1, &source, nullptr);
        glCompileShader(shader);
        GLint compiled = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) {
            glDeleteShader(shader);
            return 0;
        }
        return shader;
    }

    bool createProgram()
    {
        static const char* vertexSource =
            "attribute vec2 a_pos;\n"
            "varying vec2 v_uv;\n"
            "void main() {\n"
            "  v_uv = vec2(0.5 * (a_pos.x + 1.0), 0.5 * (1.0 - a_pos.y));\n"
            "  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
            "}\n";
        static const char* fragmentSource =
            "precision mediump float;\n"
            "varying vec2 v_uv;\n"
            "uniform sampler2D u_texture;\n"
            "void main() {\n"
            "  gl_FragColor = texture2D(u_texture, v_uv);\n"
            "}\n";
        GLuint vertexShader = compileShader(GL_VERTEX_SHADER, vertexSource);
        GLuint fragmentShader = compileShader(GL_FRAGMENT_SHADER, fragmentSource);
        if (!vertexShader || !fragmentShader) {
            if (vertexShader) glDeleteShader(vertexShader);
            if (fragmentShader) glDeleteShader(fragmentShader);
            return false;
        }
        program_ = glCreateProgram();
        glAttachShader(program_, vertexShader);
        glAttachShader(program_, fragmentShader);
        glBindAttribLocation(program_, 0, "a_pos");
        glLinkProgram(program_);
        glDeleteShader(vertexShader);
        glDeleteShader(fragmentShader);
        GLint linked = 0;
        glGetProgramiv(program_, GL_LINK_STATUS, &linked);
        if (!linked) {
            glDeleteProgram(program_);
            program_ = 0;
            return false;
        }
        position_ = glGetAttribLocation(program_, "a_pos");
        sampler_ = glGetUniformLocation(program_, "u_texture");
        static const GLfloat vertices[] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
        glGenBuffers(1, &vbo_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        return position_ >= 0 && sampler_ >= 0;
    }

    // Releases partial EGL/GL state after a failed initialize().
    void destroy()
    {
        if (display_ == EGL_NO_DISPLAY)
            return;
        if (context_ != EGL_NO_CONTEXT) {
            if (surface_ != EGL_NO_SURFACE && eglMakeCurrent(display_, surface_, surface_, context_) == EGL_TRUE) {
                if (fbo_) glDeleteFramebuffers(1, &fbo_);
                if (fboTexture_) glDeleteTextures(1, &fboTexture_);
                if (texture_) glDeleteTextures(1, &texture_);
                if (vbo_) glDeleteBuffers(1, &vbo_);
                if (program_) glDeleteProgram(program_);
                eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            }
            if (surface_ != EGL_NO_SURFACE)
                eglDestroySurface(display_, surface_);
            eglDestroyContext(display_, context_);
            surface_ = EGL_NO_SURFACE;
            context_ = EGL_NO_CONTEXT;
        }
        display_ = EGL_NO_DISPLAY;
    }

    bool ensureFramebuffer(int width, int height)
    {
        if (fbo_ && fboWidth_ == width && fboHeight_ == height)
            return true;
        if (fboTexture_) {
            glDeleteTextures(1, &fboTexture_);
            fboTexture_ = 0;
        }
        if (fbo_) {
            glDeleteFramebuffers(1, &fbo_);
            fbo_ = 0;
        }
        glGenTextures(1, &fboTexture_);
        glBindTexture(GL_TEXTURE_2D, fboTexture_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fboTexture_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            glDeleteFramebuffers(1, &fbo_);
            fbo_ = 0;
            glDeleteTextures(1, &fboTexture_);
            fboTexture_ = 0;
            fboWidth_ = 0;
            fboHeight_ = 0;
            return false;
        }
        fboWidth_ = width;
        fboHeight_ = height;
        return true;
    }

    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLContext context_ = EGL_NO_CONTEXT;
    EGLSurface surface_ = EGL_NO_SURFACE;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC imageTarget_ = nullptr;
    GLuint program_ = 0;
    GLuint vbo_ = 0;
    GLuint fbo_ = 0;
    GLuint fboTexture_ = 0;
    GLuint texture_ = 0;
    GLint position_ = -1;
    GLint sampler_ = -1;
    int fboWidth_ = 0;
    int fboHeight_ = 0;
    std::vector<guint8> readback_;
};

class WpeEngine : public BrowserEngine {
public:
    explicit WpeEngine(const EngineOptions& options)
        : options_(options)
        , lowEnd_(util::lowEndDevice())
    {
        xdisplay_ = static_cast<Display*>(options_.nativeDisplay);
        ownsXDisplay_ = false;
        if (!xdisplay_) {
            xdisplay_ = XOpenDisplay(nullptr);
            ownsXDisplay_ = xdisplay_ != nullptr;
        }
        display_ = sharedWpeDisplay(xdisplay_);
        if (!display_)
            throw std::runtime_error("WPE X11 display is not available (is an X11 display with EGL running?)");

        if (lowEnd_)
            applyLowEndMemoryPressure();
        session_ = sharedNetworkSession(options_);
        if (!session_)
            throw std::runtime_error("WPE WebKit could not create a network session");
        webkit_network_session_set_itp_enabled(session_, options_.blockCrossSiteTracking ? TRUE : FALSE);

        context_ = sharedWebContext(options_, lowEnd_);
        if (!context_) {
            g_object_unref(session_);
            session_ = nullptr;
            throw std::runtime_error("WPE WebKit could not create a web context");
        }

        settings_ = webkit_settings_new();
        webkit_settings_set_enable_javascript(settings_, options_.javaScript ? TRUE : FALSE);
        webkit_settings_set_enable_developer_extras(settings_, options_.developerExtras ? TRUE : FALSE);
        webkit_settings_set_enable_smooth_scrolling(settings_, FALSE);
        webkit_settings_set_javascript_can_access_clipboard(settings_, FALSE);
        webkit_settings_set_javascript_can_open_windows_automatically(settings_, options_.blockPopups ? FALSE : TRUE);
        webkit_settings_set_enable_media(settings_, TRUE);
        // Low-end profile: fewer memory-hungry caches and GPU features, so old machines stay
        // responsive. GWB_LOW_END=0 disables the profile on a fast machine.
        webkit_settings_set_enable_page_cache(settings_, lowEnd_ ? FALSE : TRUE);
        webkit_settings_set_enable_webaudio(settings_, lowEnd_ ? FALSE : TRUE);
        webkit_settings_set_enable_webgl(settings_, lowEnd_ ? FALSE : TRUE);
        webkit_settings_set_enable_2d_canvas_acceleration(settings_, lowEnd_ ? FALSE : TRUE);
        webkit_settings_set_enable_fullscreen(settings_, TRUE);
        webkit_settings_set_allow_file_access_from_file_urls(settings_, TRUE);
        if (!options_.userAgent.empty())
            webkit_settings_set_user_agent(settings_, options_.userAgent.c_str());
        else
            webkit_settings_set_user_agent(settings_, nullptr);

        ucm_ = webkit_user_content_manager_new();

        webView_ = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW,
            "display", display_,
            "web-context", context_,
            "network-session", session_,
            "settings", settings_,
            "user-content-manager", ucm_,
            nullptr));
        g_object_ref_sink(webView_);

        wpeView_ = webkit_web_view_get_wpe_view(webView_);
        if (!wpeView_ || !wpe_x11_view_set_render_func(wpeView_, &WpeEngine::renderBufferCallback, this)) {
            g_object_unref(webView_);
            webView_ = nullptr;
            wpeView_ = nullptr;
            throw std::runtime_error("WPE WebKit did not create a WPE X11 view");
        }
        toplevel_ = wpe_x11_toplevel_new(display_);
        if (toplevel_)
            wpe_view_set_toplevel(wpeView_, toplevel_);

        g_signal_connect(webView_, "load-changed", G_CALLBACK(&WpeEngine::loadChanged), this);
        g_signal_connect(webView_, "load-failed", G_CALLBACK(&WpeEngine::loadFailed), this);
        g_signal_connect(webView_, "decide-policy", G_CALLBACK(&WpeEngine::decidePolicy), this);
        g_signal_connect(webView_, "create", G_CALLBACK(&WpeEngine::createWebView), this);
        g_signal_connect(webView_, "script-dialog", G_CALLBACK(&WpeEngine::scriptDialog), this);
        g_signal_connect(webView_, "permission-request", G_CALLBACK(&WpeEngine::permissionRequested), this);
        g_signal_connect(webView_, "web-process-terminated", G_CALLBACK(&WpeEngine::webProcessTerminated), this);
        g_signal_connect(webView_, "notify::uri", G_CALLBACK(&WpeEngine::uriChanged), this);
        g_signal_connect(webView_, "notify::title", G_CALLBACK(&WpeEngine::titleChanged), this);
        g_signal_connect(webView_, "notify::estimated-load-progress", G_CALLBACK(&WpeEngine::progressChanged), this);
        g_signal_connect(webView_, "notify::is-loading", G_CALLBACK(&WpeEngine::loadingChanged), this);

        if (!options_.contentBlockerJson.empty() && options_.contentBlockerJson != "[]")
            installContentBlocker(options_.contentBlockerJson);
    }

    ~WpeEngine() override
    {
        alive_->store(false);
        callbacks_ = {};
        attached_ = false;
        visible_ = false;
        if (webView_)
            g_signal_handlers_disconnect_by_data(webView_, this);
        if (wpeView_ && toplevel_)
            wpe_view_set_toplevel(wpeView_, nullptr);
        if (toplevel_) {
            g_object_unref(toplevel_);
            toplevel_ = nullptr;
        }
        if (webView_) {
            g_object_unref(webView_);
            webView_ = nullptr;
        }
        wpeView_ = nullptr;
        if (gc_ && xdisplay_) {
            XFreeGC(xdisplay_, gc_);
            gc_ = 0;
        }
        if (pixmap_ && xdisplay_) {
            XFreePixmap(xdisplay_, pixmap_);
            pixmap_ = 0;
        }
        if (docStartScript_) {
            webkit_user_script_unref(docStartScript_);
            docStartScript_ = nullptr;
        }
        if (ucm_) {
            g_object_unref(ucm_);
            ucm_ = nullptr;
        }
        if (settings_) {
            g_object_unref(settings_);
            settings_ = nullptr;
        }
        if (filterStore_) {
            g_object_unref(filterStore_);
            filterStore_ = nullptr;
        }
        if (context_) {
            g_object_unref(context_);
            context_ = nullptr;
        }
        if (session_) {
            g_object_unref(session_);
            session_ = nullptr;
        }
        if (ownsXDisplay_ && xdisplay_) {
            XCloseDisplay(xdisplay_);
            xdisplay_ = nullptr;
        }
    }

    void setCallbacks(EngineCallbacks callbacks) override { callbacks_ = std::move(callbacks); }

    // parent.value is an X11NativeHandle* describing the host browser window.
    void attachTo(NativeHandle parent) override
    {
        if (!parent.isValid() || !xdisplay_)
            return;
        auto* handle = static_cast<X11NativeHandle*>(parent.value);
        if (!handle || !handle->display || !handle->window)
            return;
        if (static_cast<Display*>(handle->display) != xdisplay_) {
            std::fprintf(stderr, "gwb: engine attachTo requires the X11 display passed in EngineOptions::nativeDisplay\n");
            return;
        }
        xwindow_ = static_cast<Window>(handle->window);
        if (!gc_)
            gc_ = XCreateGC(xdisplay_, xwindow_, 0, nullptr);
        attached_ = true;
        if (boundW_ > 0 && boundH_ > 0)
            ensurePixmap(boundW_, boundH_);
        syncGeometry();
    }

    void setBounds(int x, int y, int width, int height) override
    {
        if (width < 0)
            width = 0;
        if (height < 0)
            height = 0;
        bool sizeChanged = width != boundW_ || height != boundH_;
        boundX_ = x;
        boundY_ = y;
        boundW_ = width;
        boundH_ = height;
        if (sizeChanged && attached_ && width > 0 && height > 0)
            ensurePixmap(width, height);
        if (attached_)
            syncGeometry();
    }

    void setVisible(bool visible) override
    {
        visible_ = visible;
        if (!attached_)
            return;
        if (visible_) {
            syncGeometry();
        } else {
            if (focused_)
                releaseFocus();
            pointerInside_ = false;
            if (wpeView_)
                wpe_view_unmap(wpeView_);
        }
    }

    void setFocus() override
    {
        if (!wpeView_ || !attached_ || !visible_)
            return;
        if (focused_)
            return;
        focused_ = true;
        wpe_view_focus_in(wpeView_);
        if (toplevel_)
            wpe_toplevel_state_changed(toplevel_, static_cast<WPEToplevelState>(wpe_toplevel_get_state(toplevel_) | WPE_TOPLEVEL_STATE_ACTIVE));
    }

    void releaseFocus() override
    {
        if (!focused_)
            return;
        focused_ = false;
        if (wpeView_)
            wpe_view_focus_out(wpeView_);
        if (toplevel_)
            wpe_toplevel_state_changed(toplevel_, static_cast<WPEToplevelState>(wpe_toplevel_get_state(toplevel_) & ~WPE_TOPLEVEL_STATE_ACTIVE));
    }

    // Paint the last presented page frame into the target browser window. The frame is kept in
    // an X11 pixmap, so repainting the chrome or exposing the window never waits for WebKit.
    void paintNative(NativeHandle target) override
    {
        if (!pixmap_ || !xdisplay_ || !target.isValid())
            return;
        auto* handle = static_cast<X11NativeHandle*>(target.value);
        if (!handle || !handle->display || !handle->window)
            return;
        int width = std::min(boundW_, pixmapWidth_);
        int height = std::min(boundH_, pixmapHeight_);
        if (width <= 0 || height <= 0 || boundX_ < 0 || boundY_ < 0)
            return;
        Display* display = static_cast<Display*>(handle->display);
        Window window = static_cast<Window>(handle->window);
        GC gc = gc_;
        bool ownGc = false;
        if (display != xdisplay_ || !gc) {
            gc = XCreateGC(display, window, 0, nullptr);
            ownGc = true;
        }
        XCopyArea(display, pixmap_, window, gc, 0, 0, static_cast<unsigned int>(width), static_cast<unsigned int>(height),
            boundX_, boundY_);
        if (ownGc)
            XFreeGC(display, gc);
    }

    // Forward an Xlib XEvent* from the host window to the web page (pointer, wheel, keyboard).
    bool handleNativeEvent(void* nativeEvent) override
    {
        if (!wpeView_ || !attached_ || !visible_ || !nativeEvent || !xdisplay_)
            return false;
        XEvent* event = static_cast<XEvent*>(nativeEvent);
        switch (event->type) {
        case MotionNotify:
            handleMotion(event->xmotion);
            return true;
        case LeaveNotify:
            if (pointerInside_)
                sendPointerLeave(lastPointerX_, lastPointerY_, 0);
            return true;
        case ButtonPress:
            handleButton(event->xbutton, true);
            return true;
        case ButtonRelease:
            handleButton(event->xbutton, false);
            return true;
        case KeyPress:
            handleKey(event->xkey, true);
            return true;
        case KeyRelease:
            handleKey(event->xkey, false);
            return true;
        default:
            return false;
        }
    }

    void loadUrl(const std::string& url) override
    {
        if (contentFilterPending_) {
            pendingUrl_ = url;
            hasPendingUrl_ = true;
            hasPendingHtml_ = false;
            pendingHtml_.clear();
            pendingHtmlBase_.clear();
            return;
        }
        if (webView_)
            webkit_web_view_load_uri(webView_, url.c_str());
    }

    void loadHtml(const std::string& html, const std::string& baseUrl) override
    {
        if (contentFilterPending_) {
            pendingHtml_ = html;
            pendingHtmlBase_ = baseUrl;
            hasPendingHtml_ = true;
            hasPendingUrl_ = false;
            pendingUrl_.clear();
            return;
        }
        if (webView_)
            webkit_web_view_load_html(webView_, html.c_str(), baseUrl.empty() ? nullptr : baseUrl.c_str());
    }

    void reload() override
    {
        if (!contentFilterPending_ && webView_)
            webkit_web_view_reload(webView_);
    }

    void reloadIgnoringCache() override
    {
        if (!contentFilterPending_ && webView_)
            webkit_web_view_reload_bypass_cache(webView_);
    }

    void stopLoading() override
    {
        hasPendingUrl_ = false;
        hasPendingHtml_ = false;
        pendingUrl_.clear();
        pendingHtml_.clear();
        if (webView_)
            webkit_web_view_stop_loading(webView_);
    }

    void goBack() override
    {
        if (webView_)
            webkit_web_view_go_back(webView_);
    }
    void goForward() override
    {
        if (webView_)
            webkit_web_view_go_forward(webView_);
    }
    bool canGoBack() const override { return webView_ && webkit_web_view_can_go_back(webView_) == TRUE; }
    bool canGoForward() const override { return webView_ && webkit_web_view_can_go_forward(webView_) == TRUE; }
    std::string url() const override
    {
        if (!webView_)
            return std::string();
        const gchar* uri = webkit_web_view_get_uri(webView_);
        return uri ? std::string(uri) : std::string();
    }
    std::string title() const override
    {
        if (!webView_)
            return std::string();
        const gchar* title = webkit_web_view_get_title(webView_);
        return title ? std::string(title) : std::string();
    }
    bool isLoading() const override { return webView_ && webkit_web_view_is_loading(webView_) == TRUE; }
    double estimatedProgress() const override { return webView_ ? webkit_web_view_get_estimated_load_progress(webView_) : 0.0; }
    std::string userAgent() const override
    {
        if (!settings_)
            return std::string();
        const gchar* ua = webkit_settings_get_user_agent(settings_);
        return ua ? std::string(ua) : std::string();
    }
    void setUserAgent(const std::string& userAgent) override
    {
        options_.userAgent = userAgent;
        if (settings_)
            webkit_settings_set_user_agent(settings_, userAgent.empty() ? nullptr : userAgent.c_str());
    }
    void setJavaScriptEnabled(bool enabled) override
    {
        options_.javaScript = enabled;
        if (settings_)
            webkit_settings_set_enable_javascript(settings_, enabled ? TRUE : FALSE);
    }
    void setBlockPopups(bool block) override
    {
        options_.blockPopups = block;
        if (settings_)
            webkit_settings_set_javascript_can_open_windows_automatically(settings_, block ? FALSE : TRUE);
    }
    void setBlockCrossSiteTracking(bool block) override
    {
        options_.blockCrossSiteTracking = block;
        if (session_)
            webkit_network_session_set_itp_enabled(session_, block ? TRUE : FALSE);
    }
    bool supportsNativeResponsiveness() const override { return true; }
    bool isResponsive() const override
    {
        return webView_ ? webkit_web_view_get_is_web_process_responsive(webView_) != FALSE : true;
    }
    void setZoom(double factor) override
    {
        if (webView_)
            webkit_web_view_set_zoom_level(webView_, factor);
    }
    double zoom() const override { return webView_ ? webkit_web_view_get_zoom_level(webView_) : 1.0; }

    void evaluateJavaScript(const std::string& script, std::function<void(const std::string&, const std::string&)> callback) override
    {
        if (!webView_) {
            if (callback)
                callback(std::string(), "No web view");
            return;
        }
        auto* context = new JsCallbackContext { std::move(callback), alive_ };
        webkit_web_view_evaluate_javascript(webView_, script.c_str(), static_cast<gssize>(script.size()), nullptr, nullptr, nullptr,
            &WpeEngine::javaScriptFinished, context);
    }

    void setDocumentStartScript(const std::string& js) override
    {
        if (!ucm_)
            return;
        if (docStartScript_) {
            webkit_user_content_manager_remove_script(ucm_, docStartScript_);
            webkit_user_script_unref(docStartScript_);
            docStartScript_ = nullptr;
        }
        if (js.empty())
            return;
        WebKitUserScript* script = webkit_user_script_new(js.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, nullptr, nullptr);
        webkit_user_content_manager_add_script(ucm_, script);
        docStartScript_ = webkit_user_script_ref(script);
        webkit_user_script_unref(script);
    }

    bool installContentBlocker(const std::string& rulesJson) override
    {
        if (!ucm_)
            return false;
        if (rulesJson.empty() || rulesJson == "[]") {
            // Empty rules explicitly clear a previously installed blocker.
            ++filterGeneration_;
            contentFilterPending_ = false;
            webkit_user_content_manager_remove_all_filters(ucm_);
            filterInstalled_ = false;
            flushPendingLoad();
            return true;
        }
        if (!filterStore_) {
            std::string storeDir = util::pathJoin(options_.dataDirectory.empty() ? util::getEnv("TMPDIR").empty() ? "/tmp" : util::getEnv("TMPDIR") : options_.dataDirectory, "content-filters");
            util::ensureDir(storeDir);
            filterStore_ = webkit_user_content_filter_store_new(storeDir.c_str());
        }
        contentFilterPending_ = true;
        uint64_t generation = ++filterGeneration_;
        GBytes* bytes = g_bytes_new(rulesJson.data(), rulesJson.size());
        auto* ctx = new FilterSaveContext { this, alive_, generation };
        webkit_user_content_filter_store_save(filterStore_, "safari-blocker", bytes, nullptr, &WpeEngine::filterSaved, ctx);
        g_bytes_unref(bytes);
        return true;
    }

    std::string engineName() const override { return "WPE WebKit (X11)"; }

    // ---- signal handlers ----

    void handleLoadChanged(WebKitLoadEvent event)
    {
        if (event == WEBKIT_LOAD_STARTED) {
            if (callbacks_.onLoadStarted)
                callbacks_.onLoadStarted();
            if (callbacks_.onLoadingChanged)
                callbacks_.onLoadingChanged(true);
        } else if (event == WEBKIT_LOAD_COMMITTED) {
            if (callbacks_.onUrlChanged)
                callbacks_.onUrlChanged(url());
            if (callbacks_.onNavigationStateChanged)
                callbacks_.onNavigationStateChanged(canGoBack(), canGoForward());
        } else if (event == WEBKIT_LOAD_FINISHED) {
            if (callbacks_.onProgress)
                callbacks_.onProgress(1.0);
            if (callbacks_.onUrlChanged)
                callbacks_.onUrlChanged(url());
            if (callbacks_.onTitleChanged)
                callbacks_.onTitleChanged(title());
            if (callbacks_.onLoadingChanged)
                callbacks_.onLoadingChanged(false);
            if (callbacks_.onNavigationStateChanged)
                callbacks_.onNavigationStateChanged(canGoBack(), canGoForward());
            if (callbacks_.onLoadFinished)
                callbacks_.onLoadFinished(true, std::string());
        }
    }

    gboolean handleLoadFailed(WebKitLoadEvent, const gchar*, GError* error)
    {
        if (callbacks_.onLoadingChanged)
            callbacks_.onLoadingChanged(false);
        if (callbacks_.onLoadFinished)
            callbacks_.onLoadFinished(false, error && error->message ? error->message : "Load failed");
        return TRUE; // keep the current view; the host shows a banner
    }

    gboolean handleDecidePolicy(WebKitPolicyDecision* decision, WebKitPolicyDecisionType type)
    {
        if (type != WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION && type != WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION)
            return FALSE;
        WebKitNavigationAction* action = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        if (!action)
            return FALSE;
        WebKitURIRequest* request = webkit_navigation_action_get_request(action);
        const gchar* uri = request ? webkit_uri_request_get_uri(request) : nullptr;
        std::string target = uri ? uri : "";
        WebKitNavigationType navType = webkit_navigation_action_get_navigation_type(action);
        bool userGesture = navType == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED || navType == WEBKIT_NAVIGATION_TYPE_FORM_SUBMITTED
            || navType == WEBKIT_NAVIGATION_TYPE_BACK_FORWARD || navType == WEBKIT_NAVIGATION_TYPE_RELOAD
            || navType == WEBKIT_NAVIGATION_TYPE_FORM_RESUBMITTED;
        if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
            webkit_policy_decision_ignore(decision);
            if (options_.blockPopups && !userGesture) {
                if (callbacks_.onPopupBlocked)
                    callbacks_.onPopupBlocked(target);
            } else if (callbacks_.onNewTabRequested) {
                callbacks_.onNewTabRequested(target, userGesture, true);
            }
            return TRUE;
        }
        bool allow = true;
        if (callbacks_.onNavigationPolicy)
            allow = callbacks_.onNavigationPolicy(target, true, userGesture);
        if (allow)
            webkit_policy_decision_use(decision);
        else
            webkit_policy_decision_ignore(decision);
        return TRUE;
    }

    void handleNewWindowRequested(const std::string& target, bool userGesture)
    {
        if (target.empty() || target == "about:blank")
            return;
        if (options_.blockPopups && !userGesture) {
            if (callbacks_.onPopupBlocked)
                callbacks_.onPopupBlocked(target);
        } else if (callbacks_.onNewTabRequested) {
            callbacks_.onNewTabRequested(target, userGesture, true);
        }
    }

    gboolean handleScriptDialog(WebKitScriptDialog* dialog)
    {
        if (!callbacks_.onScriptDialog)
            return FALSE;
        WebKitScriptDialogType type = webkit_script_dialog_get_dialog_type(dialog);
        ScriptDialogRequest request;
        request.type = static_cast<ScriptDialogType>(static_cast<int>(type));
        const gchar* message = webkit_script_dialog_get_message(dialog);
        request.message = message ? message : "";
        request.url = url();
        if (type == WEBKIT_SCRIPT_DIALOG_PROMPT) {
            const gchar* defaultText = webkit_script_dialog_prompt_get_default_text(dialog);
            request.defaultText = defaultText ? defaultText : "";
        }
        bool accepted = false;
        std::string response = request.defaultText;
        if (!callbacks_.onScriptDialog(request, accepted, response))
            return FALSE;
        if (type == WEBKIT_SCRIPT_DIALOG_CONFIRM || type == WEBKIT_SCRIPT_DIALOG_BEFORE_UNLOAD_CONFIRM)
            webkit_script_dialog_confirm_set_confirmed(dialog, accepted ? TRUE : FALSE);
        else if (type == WEBKIT_SCRIPT_DIALOG_PROMPT)
            webkit_script_dialog_prompt_set_text(dialog, response.c_str());
        return TRUE;
    }

    gboolean handlePermissionRequest(WebKitPermissionRequest* request)
    {
        // Pages never get camera, microphone, geolocation or notifications without a UI prompt.
        webkit_permission_request_deny(request);
        return TRUE;
    }

    void handleProcessTerminated(WebKitWebProcessTerminationReason reason)
    {
        if (callbacks_.onProcessTerminated) {
            const char* text = "Web content process terminated";
            if (reason == WEBKIT_WEB_PROCESS_CRASHED)
                text = "Web content process crashed";
            else if (reason == WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT)
                text = "Web content process ran out of memory";
            callbacks_.onProcessTerminated(text);
        }
    }

    void handleFilterSaved(WebKitUserContentFilter* filter, GError* error, uint64_t generation)
    {
        if (generation != filterGeneration_)
            return;
        contentFilterPending_ = false;
        if (!error && filter) {
            webkit_user_content_manager_remove_all_filters(ucm_);
            webkit_user_content_manager_add_filter(ucm_, filter);
            filterInstalled_ = true;
        }
        flushPendingLoad();
    }

    void flushPendingLoad()
    {
        if (contentFilterPending_ || !webView_)
            return;
        if (hasPendingUrl_) {
            std::string pending = pendingUrl_;
            pendingUrl_.clear();
            hasPendingUrl_ = false;
            webkit_web_view_load_uri(webView_, pending.c_str());
        } else if (hasPendingHtml_) {
            std::string html = pendingHtml_;
            std::string base = pendingHtmlBase_;
            pendingHtml_.clear();
            pendingHtmlBase_.clear();
            hasPendingHtml_ = false;
            webkit_web_view_load_html(webView_, html.c_str(), base.empty() ? nullptr : base.c_str());
        }
    }

private:
    struct JsCallbackContext {
        std::function<void(const std::string&, const std::string&)> callback;
        std::shared_ptr<std::atomic<bool>> alive;
    };
    struct FilterSaveContext {
        WpeEngine* engine;
        std::shared_ptr<std::atomic<bool>> alive;
        uint64_t generation;
    };

    static gboolean renderBufferCallback(WPEView* view, WPEBuffer* buffer, const WPERectangle* damage,
        guint nDamage, GError** error, gpointer userData)
    {
        return static_cast<WpeEngine*>(userData)->presentBuffer(view, buffer, damage, nDamage, error);
    }

    static WPEModifiers x11Modifiers(unsigned int state)
    {
        int mods = 0;
        if (state & ControlMask)
            mods |= WPE_MODIFIER_KEYBOARD_CONTROL;
        if (state & ShiftMask)
            mods |= WPE_MODIFIER_KEYBOARD_SHIFT;
        if (state & Mod1Mask)
            mods |= WPE_MODIFIER_KEYBOARD_ALT;
        if (state & Mod4Mask)
            mods |= WPE_MODIFIER_KEYBOARD_META;
        if (state & LockMask)
            mods |= WPE_MODIFIER_KEYBOARD_CAPS_LOCK;
        return static_cast<WPEModifiers>(mods);
    }

    void ensurePixmap(int width, int height)
    {
        if (!xdisplay_ || width <= 0 || height <= 0)
            return;
        if (pixmap_ && pixmapWidth_ == width && pixmapHeight_ == height)
            return;
        if (pixmap_) {
            XFreePixmap(xdisplay_, pixmap_);
            pixmap_ = 0;
        }
        int screen = DefaultScreen(xdisplay_);
        Drawable drawable = xwindow_ ? xwindow_ : RootWindow(xdisplay_, screen);
        pixmap_ = XCreatePixmap(xdisplay_, drawable, static_cast<unsigned int>(width), static_cast<unsigned int>(height),
            static_cast<unsigned int>(DefaultDepth(xdisplay_, screen)));
        pixmapWidth_ = width;
        pixmapHeight_ = height;
        if (pixmap_ && gc_) {
            XSetForeground(xdisplay_, gc_, WhitePixel(xdisplay_, screen));
            XFillRectangle(xdisplay_, pixmap_, gc_, 0, 0, static_cast<unsigned int>(width), static_cast<unsigned int>(height));
        }
    }

    void syncGeometry()
    {
        if (!wpeView_ || !attached_)
            return;
        if (boundW_ > 0 && boundH_ > 0) {
            if (toplevel_)
                wpe_toplevel_resized(toplevel_, boundW_, boundH_);
            wpe_view_resized(wpeView_, boundW_, boundH_);
        }
        if (visible_ && boundW_ > 0 && boundH_ > 0) {
            wpe_view_map(wpeView_);
            if (focused_)
                wpe_view_focus_in(wpeView_);
        } else {
            wpe_view_unmap(wpeView_);
        }
    }

    gboolean presentBuffer(WPEView* view, WPEBuffer* buffer, const WPERectangle* damage, guint nDamage, GError** error)
    {
        if (!buffer || !wpeView_) {
            g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "Invalid WPE buffer");
            return FALSE;
        }
        int width = wpe_buffer_get_width(buffer);
        int height = wpe_buffer_get_height(buffer);
        if (width <= 0 || height <= 0 || !attached_ || !xwindow_ || !xdisplay_) {
            wpe_view_buffer_rendered(wpeView_, buffer);
            wpe_view_buffer_released(wpeView_, buffer);
            return TRUE;
        }
        if (!pixmap_ || pixmapWidth_ != width || pixmapHeight_ != height)
            ensurePixmap(width, height);
        if (!pixmap_ || !gc_) {
            g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "No X11 pixmap for the WPE view");
            return FALSE;
        }

        bool ok = false;
        if (WPE_IS_BUFFER_SHM(buffer)) {
            const guint8* pixels = nullptr;
            GBytes* bytes = wpe_buffer_shm_get_data(WPE_BUFFER_SHM(buffer));
            gsize size = 0;
            if (bytes)
                pixels = static_cast<const guint8*>(g_bytes_get_data(bytes, &size));
            guint stride = wpe_buffer_shm_get_stride(WPE_BUFFER_SHM(buffer));
            if (!pixels || stride < static_cast<guint>(width) * 4u) {
                g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "Invalid WPE shared-memory buffer");
                return FALSE;
            }
            ok = blitToPixmap(pixels, stride, width, height, damage, nDamage);
        } else {
            // GPU-shared buffer (DMA-BUF). Import it as an EGLImage and composite it with GLES2
            // into pixels for the X11 pixmap. If EGL import is not possible, fall back to a CPU
            // copy of the buffer pixels (portable, no GPU presentation).
            bool usedGpu = false;
            EGLDisplay eglDisplay = EGL_NO_DISPLAY;
            if (display_) {
                GError* displayError = nullptr;
                eglDisplay = static_cast<EGLDisplay>(wpe_display_get_egl_display(display_, &displayError));
                if (displayError)
                    g_error_free(displayError);
            }
            EglCompositor* compositor = eglDisplay != EGL_NO_DISPLAY ? EglCompositor::get(eglDisplay) : nullptr;
            if (compositor) {
                GError* importError = nullptr;
                EGLImage image = static_cast<EGLImage>(wpe_buffer_import_to_egl_image(buffer, &importError));
                if (image) {
                    // Reuse one readback buffer for every frame instead of allocating a full-screen
                    // buffer per frame (important on low-RAM machines).
                    if (compositor->compose(image, width, height, gpuPixels_))
                        usedGpu = blitToPixmap(gpuPixels_.data(), static_cast<guint>(width) * 4u, width, height, nullptr, 0);
                } else if (importError && std::getenv("WB_DEBUG")) {
                    std::fprintf(stderr, "gwb: could not import GPU buffer as EGLImage: %s\n", importError->message ? importError->message : "unknown error");
                }
                if (importError)
                    g_error_free(importError);
            }
            if (!usedGpu) {
                GError* pixelError = nullptr;
                GBytes* imported = wpe_buffer_import_to_pixels(buffer, &pixelError);
                if (!imported) {
                    if (error) {
                        const char* message = pixelError && pixelError->message ? pixelError->message : "Could not import WPE buffer pixels";
                        g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, message);
                    }
                    if (pixelError)
                        g_error_free(pixelError);
                    return FALSE;
                }
                if (pixelError)
                    g_error_free(pixelError);
                gsize size = 0;
                const guint8* pixels = static_cast<const guint8*>(g_bytes_get_data(imported, &size));
                // The GBytes is owned by the buffer (transfer none): do not unref it.
                if (!pixels) {
                    g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "Could not import WPE buffer pixels");
                    return FALSE;
                }
                ok = blitToPixmap(pixels, static_cast<guint>(width) * 4u, width, height, damage, nDamage);
            }
        }
        if (!ok) {
            g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "Could not draw the WPE buffer into X11");
            return FALSE;
        }
        wpe_view_buffer_rendered(view, buffer);
        wpe_view_buffer_released(view, buffer);
        if (callbacks_.onNeedsRepaint)
            callbacks_.onNeedsRepaint();
        return TRUE;
    }

    bool blitToPixmap(const guint8* pixels, guint stride, int width, int height, const WPERectangle* damage, guint nDamage)
    {
        if (!pixmap_ || !gc_ || !xdisplay_)
            return false;
        int screen = DefaultScreen(xdisplay_);
        int depth = DefaultDepth(xdisplay_, screen);
        if (depth < 24) {
            // The lean port expects a 24/32-bit TrueColor X visual (the default on modern X servers).
            return false;
        }
        XImage* image = XCreateImage(xdisplay_, DefaultVisual(xdisplay_, screen), static_cast<unsigned int>(depth), ZPixmap, 0,
            const_cast<char*>(reinterpret_cast<const char*>(pixels)), static_cast<unsigned int>(width),
            static_cast<unsigned int>(height), 32, stride);
        if (!image)
            return false;
        auto blitRect = [&](int rx, int ry, int rw, int rh) {
            int x0 = std::max(0, rx);
            int y0 = std::max(0, ry);
            int x1 = std::min(width, rx + rw);
            int y1 = std::min(height, ry + rh);
            if (x1 <= x0 || y1 <= y0)
                return;
            XPutImage(xdisplay_, pixmap_, gc_, image, x0, y0, x0, y0,
                static_cast<unsigned int>(x1 - x0), static_cast<unsigned int>(y1 - y0));
        };
        bool hadDamage = damage && nDamage > 0;
        if (hadDamage) {
            for (guint i = 0; i < nDamage; ++i)
                blitRect(damage[i].x, damage[i].y, damage[i].width, damage[i].height);
        } else {
            blitRect(0, 0, width, height);
        }
        // The pixels are owned by WPE (or by the GBytes above), so do not let XDestroyImage free them.
        image->data = nullptr;
        XDestroyImage(image);
        return true;
    }

    void sendPointerLeave(double x, double y, guint32 time)
    {
        if (!wpeView_)
            return;
        WPEEvent* event = wpe_event_pointer_move_new(WPE_EVENT_POINTER_LEAVE, wpeView_, WPE_INPUT_SOURCE_MOUSE, time, static_cast<WPEModifiers>(0),
            x, y, 0, 0);
        if (event) {
            wpe_view_event(wpeView_, event);
            wpe_event_unref(event);
        }
        pointerInside_ = false;
    }

    void handleMotion(const XMotionEvent& motion)
    {
        if (!wpeView_ || !attached_ || boundW_ <= 0 || boundH_ <= 0)
            return;
        double x = motion.x - boundX_;
        double y = motion.y - boundY_;
        bool inside = x >= 0 && y >= 0 && x < boundW_ && y < boundH_;
        WPEModifiers mods = x11Modifiers(motion.state);
        if (inside) {
            if (!pointerInside_) {
                WPEEvent* enter = wpe_event_pointer_move_new(WPE_EVENT_POINTER_ENTER, wpeView_, WPE_INPUT_SOURCE_MOUSE, motion.time, mods, x, y, 0, 0);
                if (enter) {
                    wpe_view_event(wpeView_, enter);
                    wpe_event_unref(enter);
                }
                pointerInside_ = true;
                hasPointerPosition_ = true;
                lastPointerX_ = x;
                lastPointerY_ = y;
            }
            double deltaX = hasPointerPosition_ ? x - lastPointerX_ : 0;
            double deltaY = hasPointerPosition_ ? y - lastPointerY_ : 0;
            WPEEvent* move = wpe_event_pointer_move_new(WPE_EVENT_POINTER_MOVE, wpeView_, WPE_INPUT_SOURCE_MOUSE, motion.time, mods, x, y, deltaX, deltaY);
            if (move) {
                wpe_view_event(wpeView_, move);
                wpe_event_unref(move);
            }
            lastPointerX_ = x;
            lastPointerY_ = y;
            hasPointerPosition_ = true;
        } else if (pointerInside_) {
            sendPointerLeave(lastPointerX_, lastPointerY_, motion.time);
        }
    }

    void handleButton(const XButtonEvent& button, bool press)
    {
        if (!wpeView_ || !attached_ || boundW_ <= 0 || boundH_ <= 0)
            return;
        double x = button.x - boundX_;
        double y = button.y - boundY_;
        bool inside = x >= 0 && y >= 0 && x < boundW_ && y < boundH_;
        WPEModifiers mods = x11Modifiers(button.state);
        if (press && button.button >= Button4 && button.button <= 7) {
            if (!inside)
                return;
            double deltaX = 0;
            double deltaY = 0;
            if (button.button == Button4)
                deltaY = 1;
            else if (button.button == Button5)
                deltaY = -1;
            else if (button.button == 6)
                deltaX = 1;
            else
                deltaX = -1;
            WPEEvent* event = wpe_event_scroll_new(wpeView_, WPE_INPUT_SOURCE_MOUSE, button.time, mods, deltaX, deltaY, FALSE, FALSE, x, y);
            if (event) {
                wpe_view_event(wpeView_, event);
                wpe_event_unref(event);
            }
            return;
        }
        // Deliver releases even when the pointer left the view while the button was held.
        if (!inside && press)
            return;
        guint wpeButtonNumber = button.button;
        if (button.button == Button1)
            wpeButtonNumber = WPE_BUTTON_PRIMARY;
        else if (button.button == Button2)
            wpeButtonNumber = WPE_BUTTON_MIDDLE;
        else if (button.button == Button3)
            wpeButtonNumber = WPE_BUTTON_SECONDARY;
        if (press && !pointerInside_) {
            WPEEvent* enter = wpe_event_pointer_move_new(WPE_EVENT_POINTER_ENTER, wpeView_, WPE_INPUT_SOURCE_MOUSE, button.time, mods, x, y, 0, 0);
            if (enter) {
                wpe_view_event(wpeView_, enter);
                wpe_event_unref(enter);
            }
            pointerInside_ = true;
        }
        guint pressCount = 0;
        if (press) {
            pressCount = wpe_view_compute_press_count(wpeView_, x, y, wpeButtonNumber, button.time);
            if (!pressCount)
                pressCount = 1;
        }
        WPEEvent* event = wpe_event_pointer_button_new(press ? WPE_EVENT_POINTER_DOWN : WPE_EVENT_POINTER_UP, wpeView_,
            WPE_INPUT_SOURCE_MOUSE, button.time, mods, wpeButtonNumber, x, y, pressCount);
        if (event) {
            wpe_view_event(wpeView_, event);
            wpe_event_unref(event);
        }
        lastPointerX_ = x;
        lastPointerY_ = y;
        hasPointerPosition_ = true;
    }

    void handleKey(const XKeyEvent& key, bool press)
    {
        if (!wpeView_)
            return;
        XKeyEvent copy = key;
        char buffer[16];
        KeySym keysym = NoSymbol;
        XLookupString(&copy, buffer, static_cast<int>(sizeof(buffer)), &keysym, nullptr);
        if (keysym == NoSymbol)
            keysym = XLookupKeysym(&copy, (key.state & ShiftMask) ? 1 : 0);
        if (keysym == NoSymbol)
            keysym = XLookupKeysym(&copy, 0);
        WPEEvent* event = wpe_event_keyboard_new(press ? WPE_EVENT_KEYBOARD_KEY_DOWN : WPE_EVENT_KEYBOARD_KEY_UP, wpeView_,
            WPE_INPUT_SOURCE_KEYBOARD, key.time, x11Modifiers(key.state), key.keycode, static_cast<guint>(keysym));
        if (event) {
            wpe_view_event(wpeView_, event);
            wpe_event_unref(event);
        }
    }

    static void javaScriptFinished(GObject* source, GAsyncResult* result, gpointer data)
    {
        auto* ctx = static_cast<JsCallbackContext*>(data);
        GError* error = nullptr;
        JSCValue* value = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(source), result, &error);
        const bool alive = !ctx->alive || ctx->alive->load();
        if (alive && ctx->callback) {
            if (error) {
                ctx->callback(std::string(), error->message ? error->message : "JavaScript error");
            } else if (!value || jsc_value_is_undefined(value) || jsc_value_is_null(value)) {
                ctx->callback(std::string(), std::string());
            } else {
                gchar* text = jsc_value_to_string(value);
                ctx->callback(text ? std::string(text) : std::string(), std::string());
                g_free(text);
            }
        }
        if (value)
            g_object_unref(value);
        if (error)
            g_error_free(error);
        delete ctx;
    }

    static void loadChanged(WebKitWebView*, WebKitLoadEvent event, gpointer data)
    {
        static_cast<WpeEngine*>(data)->handleLoadChanged(event);
    }
    static gboolean loadFailed(WebKitWebView*, WebKitLoadEvent event, const gchar* uri, GError* error, gpointer data)
    {
        return static_cast<WpeEngine*>(data)->handleLoadFailed(event, uri, error);
    }
    static gboolean decidePolicy(WebKitWebView*, WebKitPolicyDecision* decision, WebKitPolicyDecisionType type, gpointer data)
    {
        return static_cast<WpeEngine*>(data)->handleDecidePolicy(decision, type);
    }
    static WebKitWebView* createWebView(WebKitWebView*, WebKitNavigationAction* action, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
        std::string target;
        if (action) {
            if (WebKitURIRequest* request = webkit_navigation_action_get_request(action)) {
                const gchar* uri = webkit_uri_request_get_uri(request);
                if (uri)
                    target = uri;
            }
        }
        WebKitNavigationType navType = action ? webkit_navigation_action_get_navigation_type(action) : WEBKIT_NAVIGATION_TYPE_OTHER;
        bool userGesture = navType == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED || navType == WEBKIT_NAVIGATION_TYPE_FORM_SUBMITTED;
        self->handleNewWindowRequested(target, userGesture);
        return nullptr;
    }
    static gboolean scriptDialog(WebKitWebView*, WebKitScriptDialog* dialog, gpointer data)
    {
        return static_cast<WpeEngine*>(data)->handleScriptDialog(dialog);
    }
    static gboolean permissionRequested(WebKitWebView*, WebKitPermissionRequest* request, gpointer data)
    {
        return static_cast<WpeEngine*>(data)->handlePermissionRequest(request);
    }
    static void webProcessTerminated(WebKitWebView*, WebKitWebProcessTerminationReason reason, gpointer data)
    {
        static_cast<WpeEngine*>(data)->handleProcessTerminated(reason);
    }
    static void uriChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
        const gchar* uri = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(object));
        if (self->callbacks_.onUrlChanged)
            self->callbacks_.onUrlChanged(uri ? uri : "");
    }
    static void titleChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
        const gchar* title = webkit_web_view_get_title(WEBKIT_WEB_VIEW(object));
        if (self->callbacks_.onTitleChanged)
            self->callbacks_.onTitleChanged(title ? title : "");
    }
    static void progressChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
        if (self->callbacks_.onProgress)
            self->callbacks_.onProgress(webkit_web_view_get_estimated_load_progress(WEBKIT_WEB_VIEW(object)));
    }
    static void loadingChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
        if (self->callbacks_.onLoadingChanged)
            self->callbacks_.onLoadingChanged(webkit_web_view_is_loading(WEBKIT_WEB_VIEW(object)) == TRUE);
    }
    static void filterSaved(GObject* source, GAsyncResult* result, gpointer data)
    {
        auto* ctx = static_cast<FilterSaveContext*>(data);
        if (!ctx->alive || !ctx->alive->load()) {
            delete ctx;
            return;
        }
        GError* error = nullptr;
        WebKitUserContentFilter* filter = webkit_user_content_filter_store_save_finish(WEBKIT_USER_CONTENT_FILTER_STORE(source), result, &error);
        if (std::getenv("WB_DEBUG"))
            std::fprintf(stderr, "[filter] filter=%p error=%s\n", static_cast<void*>(filter), error && error->message ? error->message : "(none)");
        ctx->engine->handleFilterSaved(filter, error, ctx->generation);
        if (error)
            g_error_free(error);
        delete ctx;
    }

    EngineOptions options_;
    bool lowEnd_ = false;
    EngineCallbacks callbacks_;
    Display* xdisplay_ = nullptr;
    bool ownsXDisplay_ = false;
    Window xwindow_ = 0;
    GC gc_ = 0;
    Pixmap pixmap_ = 0;
    int pixmapWidth_ = 0;
    int pixmapHeight_ = 0;
    int boundX_ = 0;
    int boundY_ = 0;
    int boundW_ = 0;
    int boundH_ = 0;
    WPEDisplay* display_ = nullptr;
    WebKitNetworkSession* session_ = nullptr;
    WebKitWebContext* context_ = nullptr;
    WebKitUserContentManager* ucm_ = nullptr;
    WebKitSettings* settings_ = nullptr;
    WebKitWebView* webView_ = nullptr;
    WPEView* wpeView_ = nullptr;
    WPEToplevel* toplevel_ = nullptr;
    WebKitUserScript* docStartScript_ = nullptr;
    WebKitUserContentFilterStore* filterStore_ = nullptr;
    bool filterInstalled_ = false;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::vector<guint8> gpuPixels_;
    uint64_t filterGeneration_ = 0;
    bool contentFilterPending_ = false;
    bool hasPendingUrl_ = false;
    bool hasPendingHtml_ = false;
    std::string pendingUrl_;
    std::string pendingHtml_;
    std::string pendingHtmlBase_;
    bool attached_ = false;
    bool visible_ = false;
    bool focused_ = false;
    bool pointerInside_ = false;
    bool hasPointerPosition_ = false;
    double lastPointerX_ = 0;
    double lastPointerY_ = 0;
};

} // namespace

std::unique_ptr<BrowserEngine> createBrowserEngine(const EngineOptions& options)
{
    return std::make_unique<WpeEngine>(options);
}

} // namespace browser

#endif // !__APPLE__
#endif // !_WIN32
