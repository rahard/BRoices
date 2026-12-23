#include "VSTInternal.h"

#import <Cocoa/Cocoa.h>

#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <cmath>
#include <cstdio>

namespace broices {

using namespace Steinberg;
using namespace Steinberg::Vst;

/* IPlugFrame implementation that keeps an NSWindow in sync with the plugin view. */
class EditorHost : public IPlugFrame {
public:
    IPtr<IPlugView> view;
    NSWindow* __strong window = nil;
    NSView* __strong container = nil;
    bool resizable = false;
    ViewRect lastSize{0, 0, 0, 0};

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (FUnknownPrivate::iidEqual(iid, IPlugFrame::iid) || FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = static_cast<IPlugFrame*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1000; }
    uint32 PLUGIN_API release() override { return 1000; }

    tresult PLUGIN_API resizeView(IPlugView* plugView, ViewRect* newSize) override {
        if (!plugView || !newSize || plugView != view.get()) return kInvalidArgument;
        if (!window) return kInternalError;
        if (![NSThread isMainThread]) return kResultFalse;
        const int width = newSize->right - newSize->left;
        const int height = newSize->bottom - newSize->top;
        if (width <= 0 || height <= 0) return kInvalidArgument;
        NSSize current = window.contentView.frame.size;
        if (std::lround(current.width) != width || std::lround(current.height) != height) {
            [window setContentSize:NSMakeSize(width, height)];
        }
        ViewRect actual{};
        if (view->getSize(&actual) != kResultTrue) return kInternalError;
        if (actual.left != newSize->left || actual.top != newSize->top ||
            actual.right != newSize->right || actual.bottom != newSize->bottom) {
            view->onSize(newSize);
        }
        lastSize = *newSize;
        return kResultTrue;
    }

    bool attach(NSWindow* nsWindow, NSView* parent) {
        window = nsWindow;
        container = parent;
        resizable = view->canResize() == kResultTrue;
        if (view->getSize(&lastSize) != kResultTrue || lastSize.right <= lastSize.left ||
            lastSize.bottom <= lastSize.top) {
            lastSize = ViewRect(0, 0, 640, 400);
        }
        [window setContentSize:NSMakeSize(lastSize.right - lastSize.left, lastSize.bottom - lastSize.top)];
        if (view->isPlatformTypeSupported(kPlatformTypeNSView) != kResultTrue) return false;
        view->setFrame(this);
        if (view->attached((__bridge void*)parent, kPlatformTypeNSView) != kResultTrue) {
            view->setFrame(nullptr);
            return false;
        }
        if (auto scaleSupport = U::cast<IPlugViewContentScaleSupport>(view)) {
            const CGFloat scale = window.backingScaleFactor > 0 ? window.backingScaleFactor : 2.0;
            scaleSupport->setContentScaleFactor(static_cast<float>(scale));
        }
        view->getSize(&lastSize);
        return true;
    }

    void detach() {
        if (view) {
            view->setFrame(nullptr);
            view->removed();
            view = nullptr;
        }
        container = nil;
        window = nil;
    }
};

} // namespace broices

using broices::EditorHost;

static void setEditorError(char* error, int capacity, const char* message) {
    if (!error || capacity <= 0) return;
    std::snprintf(error, static_cast<size_t>(capacity), "%s", message ? message : "");
}

extern "C" broices_editor* broices_plugin_editor_create(broices_plugin* plugin, void* parentView, void* window,
                                              char* error, int errorCap) {
    if (error && errorCap > 0) error[0] = '\0';
    if (!plugin || !parentView || !window) {
        setEditorError(error, errorCap, "Argumen editor tidak lengkap");
        return nullptr;
    }
    if (![NSThread isMainThread]) {
        setEditorError(error, errorCap, "Editor harus dibuat di main thread");
        return nullptr;
    }
    auto* hosted = reinterpret_cast<broices::HostedPlugin*>(plugin);
    Steinberg::IPlugView* rawView = hosted->createEditorView();
    if (!rawView) {
        setEditorError(error, errorCap, "Plugin tidak menyediakan editor native");
        return nullptr;
    }
    auto* host = new EditorHost();
    host->view = Steinberg::owned(rawView);
    if (!host->attach((__bridge NSWindow*)window, (__bridge NSView*)parentView)) {
        host->view = nullptr;
        delete host;
        setEditorError(error, errorCap, "Editor plugin tidak mendukung tampilan macOS (NSView)");
        return nullptr;
    }
    return reinterpret_cast<broices_editor*>(host);
}

extern "C" void broices_editor_destroy(broices_editor* editor) {
    if (!editor) return;
    auto* host = reinterpret_cast<EditorHost*>(editor);
    if (![NSThread isMainThread]) {
        dispatch_async(dispatch_get_main_queue(), ^{
            auto* host = reinterpret_cast<EditorHost*>(editor);
            host->detach();
            delete host;
        });
        return;
    }
    host->detach();
    delete host;
}

extern "C" int broices_editor_is_resizable(broices_editor* editor) {
    if (!editor) return 0;
    auto* host = reinterpret_cast<EditorHost*>(editor);
    return host->resizable ? 1 : 0;
}

extern "C" int broices_editor_constrain_size(broices_editor* editor, int* width, int* height) {
    if (!editor || !width || !height) return 0;
    auto* host = reinterpret_cast<EditorHost*>(editor);
    if (!host->view || !host->window) return 0;
    if (!host->resizable) {
        *width = host->lastSize.right - host->lastSize.left;
        *height = host->lastSize.bottom - host->lastSize.top;
        return 1;
    }
    Steinberg::ViewRect rect(0, 0, *width, *height);
    if (host->view->checkSizeConstraint(&rect) != Steinberg::kResultTrue) {
        const int newWidth = rect.right - rect.left;
        const int newHeight = rect.bottom - rect.top;
        if (newWidth > 0 && newHeight > 0 && (newWidth != *width || newHeight != *height)) {
            *width = newWidth;
            *height = newHeight;
            return 1;
        }
    }
    return 0;
}

extern "C" void broices_editor_window_resized(broices_editor* editor) {
    if (!editor) return;
    auto* host = reinterpret_cast<EditorHost*>(editor);
    if (!host->view || !host->window || !host->window.contentView) return;
    NSSize size = host->window.contentView.bounds.size;
    const int width = static_cast<int>(std::lround(size.width));
    const int height = static_cast<int>(std::lround(size.height));
    Steinberg::ViewRect current{};
    if (host->view->getSize(&current) == Steinberg::kResultTrue) {
        if (current.right - current.left != width || current.bottom - current.top != height) {
            Steinberg::ViewRect rect(0, 0, width, height);
            host->view->onSize(&rect);
            host->lastSize = rect;
        }
    }
}
