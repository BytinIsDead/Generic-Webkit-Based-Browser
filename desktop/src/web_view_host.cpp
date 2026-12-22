#include "web_view_host.h"

#include <QHideEvent>
#include <QResizeEvent>
#include <QShowEvent>
#include <cstdint>

WebViewHost::WebViewHost(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(100, 100);
    setAutoFillBackground(true);
}

WebViewHost::~WebViewHost()
{
    if (engine_)
        engine_->setCallbacks({});
    engine_.reset();
}

void WebViewHost::setEngine(std::unique_ptr<browser::BrowserEngine> engine)
{
    // Destroy the old engine (and its native view) before the new one attaches.
    if (engine_) {
        engine_->setCallbacks({});
        engine_.reset();
    }
    attached_ = false;
    engine_ = std::move(engine);
    if (engine_ && isVisible())
        ensureAttached();
}

void WebViewHost::ensureAttached()
{
    if (attached_ || !engine_)
        return;
    attached_ = true;
    browser::NativeHandle parent(reinterpret_cast<void*>(static_cast<uintptr_t>(winId())));
    engine_->attachTo(parent);
    engine_->setBounds(0, 0, width(), height());
    engine_->setVisible(isVisible());
}

void WebViewHost::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (engine_ && attached_)
        engine_->setBounds(0, 0, width(), height());
}

void WebViewHost::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    ensureAttached();
    if (engine_) {
        engine_->setVisible(true);
        if (hasFocus())
            engine_->setFocus();
    }
}

void WebViewHost::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    if (engine_ && attached_)
        engine_->setVisible(false);
}
