import AppKit
import CVST3
import BRoicesCore
import SwiftUI

// MARK: - Coordinator

/// Owns every open plugin editor window, keyed by rack slot id.
@MainActor
final class EditorCoordinator {
    private var controllers: [UUID: EditorWindowController] = [:]

    func open(slot: RackSlot, model: AppModel) {
        if let existing = controllers[slot.id] {
            existing.show()
            return
        }
        let controller = EditorWindowController(slot: slot, model: model)
        controllers[slot.id] = controller
        controller.onClose = { [weak self, weak model] in
            self?.controllers.removeValue(forKey: slot.id)
            model?.editorSlotIDs.remove(slot.id)
        }
        model.editorSlotIDs.insert(slot.id)
        controller.show()
    }

    func close(slotID: UUID) {
        controllers[slotID]?.close()
    }

    func closeAll() {
        let all = Array(controllers.values)
        for controller in all { controller.close() }
    }
}

// MARK: - Window controller

/// Hosts a plugin's native VST3 editor (NSView) or falls back to a generic
/// SwiftUI parameter editor when the plugin has no Cocoa view.
@MainActor
final class EditorWindowController: NSObject, NSWindowDelegate {
    private let slot: RackSlot
    private let model: AppModel
    private(set) var window: NSWindow!
    private(set) var isNativeEditor = false
    private(set) var nativeError: String?
    private var editor: OpaquePointer?
    private var didClose = false
    var onClose: (() -> Void)?

    init(slot: RackSlot, model: AppModel) {
        self.slot = slot
        self.model = model
        super.init()
        buildWindow()
    }

    /// Wrapper so the deinit cleanup closure can hand the opaque handle to the
    /// main queue without a Sendable warning (`broices_editor_destroy` is main-thread only).
    private struct EditorHandle: @unchecked Sendable {
        let pointer: OpaquePointer
    }

    deinit {
        if let editor {
            // Only reached when the window was deallocated without windowWillClose.
            let handle = EditorHandle(pointer: editor)
            DispatchQueue.main.async {
                broices_editor_destroy(handle.pointer)
            }
        }
    }

    private func buildWindow() {
        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 640, height: 420),
            styleMask: [.titled, .closable, .miniaturizable, .resizable],
            backing: .buffered,
            defer: false
        )
        window.title = "\(slot.info.name) — Editor"
        window.isReleasedWhenClosed = false
        window.isRestorable = false
        window.backgroundColor = NSColor(Theme.background)
        window.delegate = self
        self.window = window

        let container = EditorContainerView(frame: NSRect(x: 0, y: 0, width: 640, height: 420))
        container.autoresizingMask = [.width, .height]
        window.contentView = container

        var errorBuffer = [CChar](repeating: 0, count: 256)
        let raw: OpaquePointer? = broices_plugin_editor_create(
            slot.plugin.rawPointer,
            Unmanaged.passUnretained(container).toOpaque(),
            Unmanaged.passUnretained(window).toOpaque(),
            &errorBuffer,
            Int32(errorBuffer.count)
        )
        if let raw {
            editor = raw
            isNativeEditor = true
            if broices_editor_is_resizable(raw) == 0 {
                window.styleMask.remove(.resizable)
            }
            window.center()
        } else {
            let message = String(cString: errorBuffer)
            nativeError = message
            let fallback = GenericEditorView(model: model, slot: slot, nativeError: message)
            let hosting = NSHostingView(rootView: fallback)
            hosting.frame = NSRect(x: 0, y: 0, width: 560, height: 620)
            window.contentView = hosting
            window.setContentSize(NSSize(width: 560, height: 620))
            window.minSize = NSSize(width: 460, height: 360)
            window.center()
        }
    }

    func show() {
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
    }

    func close() {
        window.close()
    }

    // MARK: NSWindowDelegate

    func windowWillResize(_ sender: NSWindow, to frameSize: NSSize) -> NSSize {
        guard isNativeEditor, let editor else { return frameSize }
        let content = sender.contentRect(forFrameRect: NSRect(origin: .zero, size: frameSize))
        var width = Int32(content.width.rounded())
        var height = Int32(content.height.rounded())
        if broices_editor_constrain_size(editor, &width, &height) != 0 {
            let adjustedContent = NSRect(x: 0, y: 0, width: CGFloat(width), height: CGFloat(height))
            return sender.frameRect(forContentRect: adjustedContent).size
        }
        return frameSize
    }

    func windowDidResize(_ notification: Notification) {
        guard isNativeEditor, let editor else { return }
        broices_editor_window_resized(editor)
    }

    func windowWillClose(_ notification: Notification) {
        guard !didClose else { return }
        didClose = true
        if let editor {
            broices_editor_destroy(editor)
            self.editor = nil
        }
        onClose?()
        onClose = nil
    }
}

// MARK: - Container view

/// Plain container the plugin attaches its own view to. It accepts mouse and
/// key events so plugin editors receive them like in any other host.
private final class EditorContainerView: NSView {
    override var acceptsFirstResponder: Bool { true }
    override var isOpaque: Bool { true }

    override func draw(_ dirtyRect: NSRect) {
        NSColor(Theme.background).setFill()
        dirtyRect.fill()
    }
}

// MARK: - Fallback editor

/// Generic parameter editor shown when a plugin has no native Cocoa view or
/// fails to create one. Also used from the rack card (embedded parameter list).
struct GenericEditorView: View {
    @ObservedObject var model: AppModel
    @ObservedObject var slot: RackSlot
    var nativeError: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(spacing: 12) {
                Image(systemName: slot.info.symbolName)
                    .font(.system(size: 16, weight: .semibold))
                    .foregroundStyle(Theme.accent)
                    .frame(width: 34, height: 34)
                    .background(RoundedRectangle(cornerRadius: 9, style: .continuous).fill(Theme.accentSoft))
                VStack(alignment: .leading, spacing: 2) {
                    Text(slot.info.name)
                        .font(.system(size: 14, weight: .semibold))
                        .foregroundStyle(Theme.textPrimary)
                    Text(slot.info.subtitle)
                        .font(.system(size: 11))
                        .foregroundStyle(Theme.textSecondary)
                }
                Spacer()
                PillBadge(text: "Kontrol Generik · Efek", color: Theme.accent)
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 14)

            if let nativeError, !nativeError.isEmpty {
                HStack(alignment: .top, spacing: 8) {
                    Image(systemName: "info.circle.fill").foregroundStyle(Theme.amber)
                    Text("Editor native tidak tersedia — menampilkan kontrol generik. \(nativeError)")
                        .font(.system(size: 11))
                        .foregroundStyle(Theme.amber)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .padding(10)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(RoundedRectangle(cornerRadius: 9, style: .continuous).fill(Theme.amber.opacity(0.1)))
                .padding(.horizontal, 16)
                .padding(.bottom, 10)
            }

            Rectangle().fill(Theme.hairline).frame(height: 1)

            ScrollView {
                ParameterListView(model: model, slot: slot, rowSpacing: 8)
                    .padding(16)
            }
        }
        .background(Theme.background)
        .frame(minWidth: 440, minHeight: 320)
    }
}
