// Licensed under GPLv3 or any later version
#pragma once

#include <cstring>
#include <map>
#include <QEvent>
#include <QGuiApplication>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QWidget>
#include <QWindow>
#include <wayland-client.h>
#include "core/frontend/output_rotation.h"

namespace Frontend {

// A compositor can honour the requested fullscreen output before any rules
// matching the title run. Give it an explicit target when there is one choice.
inline bool ShowOnOtherOutput(QWidget* main, QWidget* secondary) {
    if (secondary->isVisible()) {
        return true; // Keep the current output and the user's fullscreen choice.
    }
    const auto screens = QGuiApplication::screens();
    auto* current = main->screen();
    if (!main->isFullScreen() || screens.size() != 2 || !current || !screens.contains(current)) {
        return false;
    }
    auto* other = screens.front() == current ? screens.back() : screens.front();
    // Avoid recreating native windows after Vulkan has acquired the surface.
    if (!current->virtualSiblings().contains(other)) {
        return false;
    }
    secondary->setScreen(other);
    secondary->showFullScreen();
    return true;
}

// Qt owns the surface listener. Bind independent wl_output proxies on the
// GUI thread and wait for a complete set of properties before using them.
class OutputWatch final : public QObject {
    struct Output {
        OutputWatch* owner{};
        wl_output* proxy{};
        QString name;
        QSize mode;
        int transform = -1;
        int scale = 1;
        bool done = false;
        ~Output() {
            if (proxy)
                wl_output_release(proxy);
        }
    };
    static void Geometry(void* ptr, wl_output*, int, int, int, int, int, const char*, const char*,
                         int tr) {
        auto& out = *static_cast<Output*>(ptr);
        out.done = false;
        out.transform = tr;
    }
    static void Mode(void* ptr, wl_output*, uint32_t flags, int w, int h, int) {
        if (flags & WL_OUTPUT_MODE_CURRENT) {
            auto& out = *static_cast<Output*>(ptr);
            out.done = false;
            out.mode = {w, h};
        }
    }
    static void Done(void* ptr, wl_output*) {
        auto& out = *static_cast<Output*>(ptr);
        out.done = true;
        out.owner->Update();
    }
    static void Scale(void* ptr, wl_output*, int scale) {
        auto& out = *static_cast<Output*>(ptr);
        out.done = false;
        out.scale = scale;
    }
    static void Name(void* ptr, wl_output*, const char* name) {
        static_cast<Output*>(ptr)->name = QString::fromUtf8(name);
    }
    static void Description(void*, wl_output*, const char*) {}
    static void Global(void* ptr, wl_registry* registry, uint32_t id, const char* interface,
                       uint32_t version) {
        if (version < 4 || std::strcmp(interface, "wl_output") != 0)
            return;
        auto* self = static_cast<OutputWatch*>(ptr);
        static const wl_output_listener listener{Geometry, Mode, Done, Scale, Name, Description};
        auto* proxy =
            static_cast<wl_output*>(wl_registry_bind(registry, id, &wl_output_interface, 4));
        if (!proxy)
            return;
        auto& out = self->outputs[id];
        out.owner = self;
        out.proxy = proxy;
        if (wl_output_add_listener(proxy, &listener, &out) != 0)
            self->outputs.erase(id);
    }
    static void Remove(void* ptr, wl_registry*, uint32_t id) {
        auto* self = static_cast<OutputWatch*>(ptr);
        if (self->outputs.erase(id))
            self->Update();
    }
    u32 Rotation() const {
        const QScreen* screen = widget->screen();
        const QSize size = widget->size();
        if (!screen || !widget->isVisible() || !widget->window()->isFullScreen() ||
            size != screen->size() || widget->devicePixelRatioF() != 1 ||
            widget->mapTo(widget->window(), QPoint{}) != QPoint{} || screen->name().isEmpty()) {
            return 0;
        }

        // Use the current mode in physical pixels. Window coordinates are not
        // global on Wayland. Never guess the output by its resolution or order.
        const Output* found = nullptr;
        for (const auto& [id, out] : outputs) {
            if (out.name == screen->name()) {
                if (found || !out.done || out.scale != 1)
                    return 0;
                found = &out;
            }
        }
        if (!found)
            return 0;
        switch (found->transform) {
        case WL_OUTPUT_TRANSFORM_90:
            return found->mode.transposed() == size ? 270 : 0;
        case WL_OUTPUT_TRANSFORM_180:
            return found->mode == size ? 180 : 0;
        case WL_OUTPUT_TRANSFORM_270:
            return found->mode.transposed() == size ? 90 : 0;
        default:
            return 0;
        }
    }
    void Update() {
        if (widget) {
            wanted.Set(widget->width(), widget->height(), Rotation());
        } else {
            wanted.Set(0, 0, 0);
        }
    }
    bool eventFilter(QObject*, QEvent* ev) override {
        switch (ev->type()) {
        case QEvent::Move:
        case QEvent::Show:
        case QEvent::Hide:
        case QEvent::Resize:
        case QEvent::WindowStateChange:
        case QEvent::ScreenChangeInternal:
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
        case QEvent::DevicePixelRatioChange:
#endif
            if (!pending) {
                pending = true;
                QTimer::singleShot(0, this, [this] {
                    pending = false;
                    Update();
                });
            }
            break;
        default:
            break;
        }
        return false;
    }
    QPointer<QWidget> widget;
    OutputRotation& wanted;
    std::map<uint32_t, Output> outputs;
    wl_registry* registry;
    bool pending{};

public:
    OutputWatch(QWidget* child, void* display, OutputRotation& extent)
        : widget{child}, wanted{extent},
          registry{wl_display_get_registry(static_cast<wl_display*>(display))} {
        static const wl_registry_listener listener{Global, Remove};
        if (!registry || wl_registry_add_listener(registry, &listener, this) != 0)
            return;
        child->installEventFilter(this);
        if (child->window() != child) {
            child->window()->installEventFilter(this);
        }
        connect(child->windowHandle(), &QWindow::screenChanged, this, [this] { Update(); });
    }
    ~OutputWatch() override {
        if (registry)
            wl_registry_destroy(registry);
    }
};

} // namespace Frontend
