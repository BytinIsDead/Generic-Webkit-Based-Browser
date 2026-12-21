// Qt widget that hosts one platform web view. On Linux it reparents the GTK window into this
// widget's X11 window; on macOS/Windows the engine embeds its native view into the NSView/HWND.
#pragma once

#include "browser/engine.hpp"

#include <QWidget>
#include <memory>

class WebViewHost : public QWidget {
public:
    explicit WebViewHost(QWidget* parent = nullptr);
    ~WebViewHost() override;

    void setEngine(std::unique_ptr<browser::BrowserEngine> engine);
    browser::BrowserEngine* engine() const { return engine_.get(); }

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void ensureAttached();

    std::unique_ptr<browser::BrowserEngine> engine_;
    bool attached_ = false;
};
