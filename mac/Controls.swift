import AppKit
import ApplicationServices
import CoreGraphics

private enum Button: UInt32 {
    case select = 0x1, start = 0x8, up = 0x10, right = 0x20, down = 0x40, left = 0x80
    case l = 0x100, r = 0x200, triangle = 0x1000, circle = 0x2000, cross = 0x4000, square = 0x8000
}

private enum KeyCode {
    static let a: CGKeyCode = 0
    static let z: CGKeyCode = 6
    static let x: CGKeyCode = 7
    static let c: CGKeyCode = 8
    static let v: CGKeyCode = 9
    static let w: CGKeyCode = 13
    static let returnKey: CGKeyCode = 36
    static let space: CGKeyCode = 49
    static let tab: CGKeyCode = 48
    static let backspace: CGKeyCode = 51
    static let escape: CGKeyCode = 53
    static let command: CGKeyCode = 55
    static let shift: CGKeyCode = 56
    static let control: CGKeyCode = 59
    static let leftArrow: CGKeyCode = 123
    static let rightArrow: CGKeyCode = 124
    static let downArrow: CGKeyCode = 125
    static let upArrow: CGKeyCode = 126
}

private enum CursorTuning {
    static let deadzone = 18.0
    static let maxAxis = 109.0
    static let normalSpeed = 880.0
    static let precisionSpeed = 165.0
    static let smoothing = 0.45
    static let magnetFriction = 0.09
    static let magnetHalo = 24.0
    static let magnetMaxPull = 10.0
    static let magnetPullFactor = 0.34
    static let magnetMaxSpeed = 560.0
    static let magnetProbeInterval = 0.03
    static let magnetLookahead = 30.0
    // Cruise decay: after moving fast for a while the magnet fades out, so long sweeps aren't caught
    static let cruiseSpeed = 430.0      // px/s considered "running"
    static let cruiseGrace = 0.12       // s of fast motion before the magnet starts fading
    static let cruiseFade = 0.30        // s to fade from full to zero
    static let cruiseRecover = 3.0      // recovery rate (x real time) once slowing down
    static let triggerTapMaxDuration = 0.45
    static let doubleTapWindow = 0.40 // second tap must land within this after the first tap
    static let selectTapMaxDuration = 0.35
    static let backspaceWordAfter = 1.0
    static let scrollSpeed = 1.15 // stick-to-scroll gain while L is held
}

private final class ButtonMagnet {
    private static let interactiveRoles: Set<String> = [
        kAXButtonRole as String,
        "AXLink",
        kAXMenuItemRole as String,
        kAXMenuBarItemRole as String,
        kAXCheckBoxRole as String,
        kAXRadioButtonRole as String,
        kAXPopUpButtonRole as String,
        "AXTab",
        kAXTextFieldRole as String,
        "AXSearchField",
        kAXDisclosureTriangleRole as String,
        kAXComboBoxRole as String,
        "AXDockItem",
        "AXSegmentedControl",
    ]

    private let systemWide = AXUIElementCreateSystemWide()
    private let queue = DispatchQueue(label: "dev.ndrt.psp-go-remote.magnet", qos: .userInteractive)
    private let lock = NSLock()
    private var cachedTarget: CGRect?
    private var probing = false
    private var lastProbe = 0.0

    func targetRect(at point: CGPoint, heading: CGPoint, now: TimeInterval) -> CGRect? {
        lock.lock()
        let target = cachedTarget
        let shouldProbe = !probing && now - lastProbe >= CursorTuning.magnetProbeInterval
        if shouldProbe {
            probing = true
            lastProbe = now
        }
        lock.unlock()

        if shouldProbe {
            queue.async { [weak self] in
                guard let self else { return }
                // Probe slightly ahead of the cursor so buttons pull it in before it reaches them
                let found = self.probe(at: heading) ?? self.probe(at: point)
                self.lock.lock()
                self.cachedTarget = found
                self.probing = false
                self.lock.unlock()
            }
        }
        guard let target, target.insetBy(dx: -CursorTuning.magnetHalo, dy: -CursorTuning.magnetHalo).contains(point)
                || target.contains(heading) else {
            return nil
        }
        return target
    }

    func reset() {
        lock.lock()
        cachedTarget = nil
        lock.unlock()
    }

    private func probe(at point: CGPoint) -> CGRect? {
        var hit: AXUIElement?
        guard AXUIElementCopyElementAtPosition(systemWide, Float(point.x), Float(point.y), &hit) == .success,
              let element = hit else { return nil }
        if let rect = interactiveRect(of: element) { return rect }
        var parentValue: CFTypeRef?
        if AXUIElementCopyAttributeValue(element, kAXParentAttribute as CFString, &parentValue) == .success,
           let parent = parentValue, CFGetTypeID(parent) == AXUIElementGetTypeID() {
            return interactiveRect(of: parent as! AXUIElement)
        }
        return nil
    }

    private func interactiveRect(of element: AXUIElement) -> CGRect? {
        var roleValue: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, kAXRoleAttribute as CFString, &roleValue) == .success,
              let role = roleValue as? String else { return nil }
        let isInteractive = Self.interactiveRoles.contains(role) || hasPressAction(element)
        guard isInteractive, let rect = frame(of: element) else { return nil }
        guard rect.width >= 8, rect.height >= 8, rect.width <= 460, rect.height <= 120 else { return nil }
        return rect
    }

    private func hasPressAction(_ element: AXUIElement) -> Bool {
        var actions: CFArray?
        guard AXUIElementCopyActionNames(element, &actions) == .success,
              let names = actions as? [String] else { return false }
        return names.contains(kAXPressAction as String)
    }

    private func frame(of element: AXUIElement) -> CGRect? {
        var posValue: CFTypeRef?
        var sizeValue: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, kAXPositionAttribute as CFString, &posValue) == .success,
              AXUIElementCopyAttributeValue(element, kAXSizeAttribute as CFString, &sizeValue) == .success,
              let pos = posValue, let size = sizeValue,
              CFGetTypeID(pos) == AXValueGetTypeID(), CFGetTypeID(size) == AXValueGetTypeID() else { return nil }
        var origin = CGPoint.zero
        var bounds = CGSize.zero
        guard AXValueGetValue(pos as! AXValue, .cgPoint, &origin),
              AXValueGetValue(size as! AXValue, .cgSize, &bounds) else { return nil }
        return CGRect(origin: origin, size: bounds)
    }
}

final class Controls {
    private let microphone: PSPMicrophone
    private let magnet = ButtonMagnet()
    private var eventSource: CGEventSource? { CGEventSource(stateID: .combinedSessionState) }
    private var buttons: UInt32 = 0
    private var targetVelocity = CGVector.zero
    private var smoothVelocity = CGVector.zero
    private var remainder = CGVector.zero
    private var previousTick = ProcessInfo.processInfo.systemUptime
    private var scrollRemainder = CGVector.zero
    private var cruiseTime = 0.0
    private var nextHorizontalRepeat = 0.0
    private var nextVerticalRepeat = 0.0
    private var nextBackspaceRepeat = 0.0
    private var leftMouseDown = false
    private var rightMouseDown = false
    private var backspaceHeld = false
    private var backspaceWordMode = false
    private var backspacePressedAt = 0.0
    private var shiftClickDown = false
    private var selectPressedAt = 0.0
    private var selectUsedAsChord = false
    private var recordingActive = false
    private var lPressedAt = 0.0
    private var rPressedAt = 0.0
    private var lLastTap = -Double.infinity
    private var rLastTap = -Double.infinity
    private var lUsedAsChord = false
    private var rUsedAsChord = false
    private var lastClick = -Double.infinity
    private var lastClickPosition = CGPoint.zero
    private var clickCount: Int64 = 1
    var magnetEnabled = true

    init(microphone: PSPMicrophone) {
        self.microphone = microphone
    }

    private func held(_ button: Button) -> Bool { buttons & button.rawValue != 0 }

    private func markTriggersUsed() {
        if held(.l) { lUsedAsChord = true; lLastTap = -Double.infinity }
        if held(.r) { rUsedAsChord = true; rLastTap = -Double.infinity }
    }

    func apply(_ data: Data) {
        let now = ProcessInfo.processInfo.systemUptime
        let mask = data.prefix(4).enumerated().reduce(UInt32(0)) { $0 | UInt32($1.element) << (8 * $1.offset) }
        let changed = buttons ^ mask
        buttons = mask

        let flags = data[6]
        let precision = (flags & 0x01) != 0
        let recActive = (flags & 0x02) != 0
        let recCancel = (flags & 0x04) != 0
        let speed = precision ? CursorTuning.precisionSpeed : CursorTuning.normalSpeed
        targetVelocity = stickVelocity(x: data[4], y: data[5], maxSpeed: speed)

        func pressed(_ button: Button) -> Bool { changed & mask & button.rawValue != 0 }
        func released(_ button: Button) -> Bool { changed & ~mask & button.rawValue != 0 }

        if recCancel {
            if recordingActive {
                recordingActive = false
                microphone.cancelAndDismiss()
            }
        } else if recActive != recordingActive {
            recordingActive = recActive
            if recActive {
                microphone.begin()
            } else {
                microphone.finish()
            }
        }

        // L and R: double-tap = Switch Mac Space; hold = intuitive modifier layers
        // D-Pad layers: L = Option/Cmd jumps, R = Shift selection, L + R = select words
        if pressed(.l) {
            lPressedAt = now
            lUsedAsChord = false
            if held(.r) {
                rUsedAsChord = true
                lUsedAsChord = true
            }
        }
        if pressed(.r) {
            rPressedAt = now
            rUsedAsChord = false
            if held(.l) {
                lUsedAsChord = true
                rUsedAsChord = true
            }
        }
        // Double-tap L / R = previous / next desktop (a single tap does nothing, so no accidental switches)
        if released(.l) && !lUsedAsChord && now - lPressedAt <= CursorTuning.triggerTapMaxDuration {
            if now - lLastTap <= CursorTuning.doubleTapWindow {
                switchSpace(left: true)
                lLastTap = -Double.infinity
            } else {
                lLastTap = now
            }
        }
        if released(.r) && !rUsedAsChord && now - rPressedAt <= CursorTuning.triggerTapMaxDuration {
            if now - rLastTap <= CursorTuning.doubleTapWindow {
                switchSpace(left: false)
                rLastTap = -Double.infinity
            } else {
                rLastTap = now
            }
        }

        // Face buttons mirror on the same key: L = back / take, R = forward / put
        //   Square: L Undo  | R Redo
        //   Circle: L Copy  | R Paste
        //   Cross:  L Cut   | R Shift-click (extend selection)
        //   L + R:  Cross = Select All, Circle = Esc
        if pressed(.cross) && held(.l) && held(.r) {
            markTriggersUsed()
            pressCommand(KeyCode.a)
        } else if pressed(.cross) {
            if held(.l) {
                markTriggersUsed()
                pressCommand(KeyCode.x)
            } else if held(.r) {
                markTriggersUsed()
                leftMouseDown = true
                shiftClickDown = true
                mouse(.left, down: true, flags: .maskShift)
            } else {
                leftMouseDown = true
                mouse(.left, down: true)
            }
        } else if released(.cross) && leftMouseDown {
            leftMouseDown = false
            mouse(.left, down: false, flags: shiftClickDown ? .maskShift : [])
            shiftClickDown = false
        }

        if pressed(.circle) && !recActive && !recCancel && held(.l) && held(.r) {
            markTriggersUsed()
            pressKey(KeyCode.escape)
        } else if pressed(.circle) && !recActive && !recCancel {
            if held(.l) {
                markTriggersUsed()
                pressCommand(KeyCode.c)
            } else if held(.r) {
                markTriggersUsed()
                pressCommand(KeyCode.v)
            } else {
                rightMouseDown = true
                mouse(.right, down: true)
            }
        } else if released(.circle) && rightMouseDown {
            rightMouseDown = false
            mouse(.right, down: false)
        }

        if pressed(.square) {
            if held(.l) {
                markTriggersUsed()
                pressCommand(KeyCode.z)
            } else if held(.r) {
                markTriggersUsed()
                pressCommand(KeyCode.z, extraFlags: .maskShift)
            } else {
                // Hold accelerates from characters to whole words
                backspaceHeld = true
                backspaceWordMode = false
                backspacePressedAt = now
                pressKey(KeyCode.backspace)
                nextBackspaceRepeat = now + 0.30
            }
        } else if released(.square) {
            backspaceHeld = false
        }

        // SELECT sits next to START like Space next to Return: tap = Space, hold + stick = precise cursor
        if pressed(.select) {
            selectPressedAt = now
            selectUsedAsChord = false
            if held(.l) {
                markTriggersUsed()
                selectUsedAsChord = true
                pressCommand(KeyCode.w)
            }
        }
        if held(.select) && targetVelocity != .zero {
            selectUsedAsChord = true
        }
        if released(.select) && !selectUsedAsChord && !held(.l) && !held(.r)
            && now - selectPressedAt <= CursorTuning.selectTapMaxDuration {
            pressKey(KeyCode.space)
        }

        // START = Return; same layer logic as everywhere: L = Cmd, R = Shift
        if pressed(.start) {
            if held(.l) && !held(.r) {
                markTriggersUsed()
                pressCommand(KeyCode.returnKey)
            } else if held(.r) && !held(.l) {
                markTriggersUsed()
                postKey(KeyCode.shift, down: true, flags: .maskShift, modifier: true)
                pressKey(KeyCode.returnKey, flags: .maskShift)
                postKey(KeyCode.shift, down: false, flags: [], modifier: true)
            } else if !held(.l) && !held(.r) {
                pressKey(KeyCode.returnKey)
            }
        }

        if pressed(.up) || pressed(.down) {
            handleVerticalDpad(initial: true)
        }
        if pressed(.left) || pressed(.right) {
            handleHorizontalDpad(initial: true)
        }
    }

    func reset() {
        if leftMouseDown { mouse(.left, down: false) }
        if rightMouseDown { mouse(.right, down: false) }
        leftMouseDown = false
        rightMouseDown = false
        shiftClickDown = false
        selectUsedAsChord = true
        backspaceHeld = false
        backspaceWordMode = false
        recordingActive = false
        lUsedAsChord = false
        rUsedAsChord = false
        buttons = 0
        targetVelocity = .zero
        smoothVelocity = .zero
        remainder = .zero
        magnet.reset()
        microphone.cancel()
    }

    private func stickVelocity(x: UInt8, y: UInt8, maxSpeed: Double) -> CGVector {
        let rx = Double(Int(x) - 128)
        let ry = Double(Int(y) - 128)
        let magnitude = hypot(rx, ry)
        guard magnitude > CursorTuning.deadzone else { return .zero }
        let normalized = min(1.0, (magnitude - CursorTuning.deadzone) / CursorTuning.maxAxis)
        let curved = 0.22 * normalized + 0.78 * normalized * normalized * normalized
        let scale = (curved * maxSpeed) / magnitude
        return CGVector(dx: rx * scale, dy: ry * scale)
    }

    // Horizontal D-Pad:
    //   plain     -> Left/Right char
    //   L         -> Option + Left/Right (jump word)
    //   R         -> Shift + Left/Right (select char)
    //   L + R     -> Shift + Option + Left/Right (select whole word!)
    private func handleHorizontalDpad(initial: Bool) {
        let code: CGKeyCode
        if held(.left) && !held(.right) {
            code = KeyCode.leftArrow
        } else if held(.right) && !held(.left) {
            code = KeyCode.rightArrow
        } else {
            return
        }
        var flags: CGEventFlags = [.maskSecondaryFn, .maskNumericPad]
        if held(.l) {
            markTriggersUsed()
            flags.insert(.maskAlternate)
        }
        if held(.r) {
            markTriggersUsed()
            flags.insert(.maskShift)
        }
        pressKey(code, flags: flags)
        let repeatDelay = (held(.l) && held(.r)) ? 0.13 : 0.075
        nextHorizontalRepeat = ProcessInfo.processInfo.systemUptime + (initial ? 0.28 : repeatDelay)
    }

    // Vertical D-Pad:
    //   plain     -> Up/Down arrow (line above / below)
    //   L         -> Cmd + Up/Down (start / end of document)
    //   R         -> Shift + Up/Down (select lines)
    //   L + R     -> Shift + Cmd + Up/Down (select to start / end of document)
    private func handleVerticalDpad(initial: Bool) {
        let up = held(.up) && !held(.down)
        let down = held(.down) && !held(.up)
        guard up || down else { return }

        if held(.l) || held(.r) { markTriggersUsed() }
        let code = up ? KeyCode.upArrow : KeyCode.downArrow
        var flags: CGEventFlags = [.maskSecondaryFn, .maskNumericPad]
        if held(.l) { flags.insert(.maskCommand) }
        if held(.r) { flags.insert(.maskShift) }
        pressKey(code, flags: flags)
        let repeatDelay = (held(.l) || held(.r)) ? 0.10 : 0.075
        nextVerticalRepeat = ProcessInfo.processInfo.systemUptime + (initial ? 0.28 : repeatDelay)
    }

    func tick() {
        let now = ProcessInfo.processInfo.systemUptime
        let delta = min(0.05, now - previousTick)
        previousTick = now

        // Cmd+Up/Down jumps to start/end: no auto-repeat for plain L
        if (held(.up) || held(.down)) && !(held(.l) && !held(.r)) && now >= nextVerticalRepeat {
            handleVerticalDpad(initial: false)
        }
        if (held(.left) || held(.right)) && now >= nextHorizontalRepeat {
            handleHorizontalDpad(initial: false)
        }
        if backspaceHeld && now >= nextBackspaceRepeat && !held(.l) && !held(.r) {
            backspaceWordMode = now - backspacePressedAt >= CursorTuning.backspaceWordAfter
            if backspaceWordMode {
                pressKey(KeyCode.backspace, flags: .maskAlternate)
                nextBackspaceRepeat = now + 0.12
            } else {
                pressKey(KeyCode.backspace)
                nextBackspaceRepeat = now + 0.07
            }
        }

        if targetVelocity == .zero {
            smoothVelocity = .zero
            remainder = .zero
            scrollRemainder = .zero
            cruiseTime = 0
            return
        }

        // Hold L + stick = smooth two-axis scrolling (the cursor stays put)
        if held(.l) && !held(.r) {
            markTriggersUsed()
            smoothVelocity = .zero
            remainder = .zero
            let sx = -targetVelocity.dx * delta * CursorTuning.scrollSpeed + scrollRemainder.dx
            let sy = -targetVelocity.dy * delta * CursorTuning.scrollSpeed + scrollRemainder.dy
            let stepX = sx.rounded(.towardZero)
            let stepY = sy.rounded(.towardZero)
            scrollRemainder = CGVector(dx: sx - stepX, dy: sy - stepY)
            if stepX != 0 || stepY != 0 {
                CGEvent(scrollWheelEvent2Source: eventSource, units: .pixel, wheelCount: 2,
                        wheel1: Int32(stepY), wheel2: Int32(stepX), wheel3: 0)?.post(tap: .cghidEventTap)
            }
            return
        }
        smoothVelocity = CGVector(
            dx: smoothVelocity.dx + (targetVelocity.dx - smoothVelocity.dx) * CursorTuning.smoothing,
            dy: smoothVelocity.dy + (targetVelocity.dy - smoothVelocity.dy) * CursorTuning.smoothing
        )

        guard let point = CGEvent(source: nil)?.location else { return }
        var vx = smoothVelocity.dx
        var vy = smoothVelocity.dy
        var pullX = 0.0
        var pullY = 0.0

        let headingSpeed = hypot(smoothVelocity.dx, smoothVelocity.dy)
        let heading = headingSpeed > 1 ? CGPoint(
            x: point.x + smoothVelocity.dx / headingSpeed * CursorTuning.magnetLookahead,
            y: point.y + smoothVelocity.dy / headingSpeed * CursorTuning.magnetLookahead
        ) : point
        // Magnet strength: full when aiming, fades out while cruising fast, recovers when slowing
        if headingSpeed > CursorTuning.cruiseSpeed {
            cruiseTime += delta
        } else {
            cruiseTime = max(0, cruiseTime - delta * CursorTuning.cruiseRecover)
        }
        let strength = max(0, min(1, 1 - (cruiseTime - CursorTuning.cruiseGrace) / CursorTuning.cruiseFade))

        if magnetEnabled && strength > 0.02 && !leftMouseDown && !rightMouseDown,
           let target = magnet.targetRect(at: point, heading: heading, now: now) {
            let friction = 1 - (1 - CursorTuning.magnetFriction) * strength
            vx *= friction
            vy *= friction
            let speed = hypot(vx, vy)
            if speed < CursorTuning.magnetMaxSpeed {
                let toCenterX = target.midX - point.x
                let toCenterY = target.midY - point.y
                let alignment = toCenterX * vx + toCenterY * vy
                if alignment >= 0 {
                    let maxPull = CursorTuning.magnetMaxPull * strength
                    pullX = max(-maxPull, min(maxPull, toCenterX * CursorTuning.magnetPullFactor * strength))
                    pullY = max(-maxPull, min(maxPull, toCenterY * CursorTuning.magnetPullFactor * strength))
                }
            }
        }

        let dx = vx * delta + remainder.dx + pullX
        let dy = vy * delta + remainder.dy + pullY
        let stepX = dx.rounded(.towardZero)
        let stepY = dy.rounded(.towardZero)
        remainder = CGVector(dx: dx - stepX, dy: dy - stepY)
        guard stepX != 0 || stepY != 0 else { return }

        let end = CGPoint(x: point.x + stepX, y: point.y + stepY)
        let type: CGEventType = if leftMouseDown { .leftMouseDragged } else if rightMouseDown { .rightMouseDragged } else { .mouseMoved }
        let button: CGMouseButton = type == .rightMouseDragged ? .right : .left
        let event = CGEvent(mouseEventSource: eventSource, mouseType: type, mouseCursorPosition: end, mouseButton: button)
        event?.setIntegerValueField(.mouseEventDeltaX, value: Int64(stepX))
        event?.setIntegerValueField(.mouseEventDeltaY, value: Int64(stepY))
        event?.post(tap: .cghidEventTap)
    }

    private func mouse(_ button: CGMouseButton, down: Bool, flags: CGEventFlags = []) {
        guard let point = CGEvent(source: nil)?.location else { return }
        let type: CGEventType = switch (button, down) {
        case (.left, true): .leftMouseDown
        case (.left, false): .leftMouseUp
        case (_, true): .rightMouseDown
        case (_, false): .rightMouseUp
        }
        let event = CGEvent(mouseEventSource: eventSource, mouseType: type, mouseCursorPosition: point, mouseButton: button)
        if button == .left {
            if down {
                let now = ProcessInfo.processInfo.systemUptime
                let near = hypot(point.x - lastClickPosition.x, point.y - lastClickPosition.y) <= 6
                clickCount = near && now - lastClick <= NSEvent.doubleClickInterval ? clickCount + 1 : 1
                lastClickPosition = point
                lastClick = now
            }
            event?.setIntegerValueField(.mouseEventClickState, value: clickCount)
        }
        if !flags.isEmpty { event?.flags = flags }
        event?.post(tap: .cghidEventTap)
    }

    private func switchSpace(left: Bool) {
        let code: CGKeyCode = left ? KeyCode.leftArrow : KeyCode.rightArrow
        let flags: CGEventFlags = [.maskControl, .maskSecondaryFn, .maskNumericPad]
        postKey(KeyCode.control, down: true, flags: .maskControl, modifier: true)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.012) { [weak self] in
            self?.postKey(code, down: true, flags: flags)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.018) { [weak self] in
                self?.postKey(code, down: false, flags: flags)
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.012) { [weak self] in
                    self?.postKey(KeyCode.control, down: false, flags: [], modifier: true)
                }
            }
        }
    }

    private func pressCommand(_ code: CGKeyCode, extraFlags: CGEventFlags = []) {
        let flags = extraFlags.union(.maskCommand)
        postKey(KeyCode.command, down: true, flags: .maskCommand, modifier: true)
        postKey(code, down: true, flags: flags)
        postKey(code, down: false, flags: flags)
        postKey(KeyCode.command, down: false, flags: [], modifier: true)
    }

    private func pressKey(_ code: CGKeyCode, flags: CGEventFlags = []) {
        postKey(code, down: true, flags: flags)
        postKey(code, down: false, flags: flags)
    }

    private func postKey(_ code: CGKeyCode, down: Bool, flags: CGEventFlags, modifier: Bool = false) {
        let event = CGEvent(keyboardEventSource: eventSource, virtualKey: code, keyDown: down)
        if modifier { event?.type = .flagsChanged }
        event?.flags = flags
        event?.post(tap: .cghidEventTap)
    }
}
