import AppKit
import AudioToolbox
import AVFAudio
import CoreAudio

private let pspSampleRate = 11_025.0
private let whisperSampleRate = 16_000.0
private let liveSampleRate = 48_000.0
private let superwhisperID = "com.superduper.superwhisper"

// Clean, zero-artifact speech conditioning for PSP Go's 11025 Hz MEMS mic:
// skip 90 ms hardware startup pop -> 85 Hz 2nd-order Butterworth HPF (removes sub-sonic drift) ->
// 4.6 kHz gentle anti-alias LPF -> gentle speech RMS leveling (max 3x, no hiss pumping) +
// soft tanh limiter -> cubic Hermite resample to 16 kHz (Whisper/Parakeet native rate).
private enum SpeechDSP {
    private struct Biquad {
        let b0: Float, b1: Float, b2: Float, a1: Float, a2: Float
        var x1: Float = 0, x2: Float = 0, y1: Float = 0, y2: Float = 0

        mutating func process(_ x: Float) -> Float {
            let y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
            x2 = x1; x1 = x
            y2 = y1; y1 = y
            return y
        }

        static func highPass(freq: Double, sr: Double, q: Double = 0.7071) -> Biquad {
            let w0 = 2.0 * Double.pi * freq / sr
            let cw = cos(w0), sw = sin(w0), alpha = sw / (2.0 * q)
            let a0 = 1.0 + alpha
            return Biquad(
                b0: Float(((1.0 + cw) * 0.5) / a0),
                b1: Float((-(1.0 + cw)) / a0),
                b2: Float(((1.0 + cw) * 0.5) / a0),
                a1: Float((-2.0 * cw) / a0),
                a2: Float((1.0 - alpha) / a0)
            )
        }

        static func lowPass(freq: Double, sr: Double, q: Double = 0.7071) -> Biquad {
            let w0 = 2.0 * Double.pi * freq / sr
            let cw = cos(w0), sw = sin(w0), alpha = sw / (2.0 * q)
            let a0 = 1.0 + alpha
            return Biquad(
                b0: Float(((1.0 - cw) * 0.5) / a0),
                b1: Float((1.0 - cw) / a0),
                b2: Float(((1.0 - cw) * 0.5) / a0),
                a1: Float((-2.0 * cw) / a0),
                a2: Float((1.0 - alpha) / a0)
            )
        }
    }

    static func enhance(_ raw: [Float], inputRate: Double, outputRate: Double) -> [Int16] {
        // Drop initial 90ms PSP mic hardware power-on pop if recording is long enough
        let skip = raw.count > Int(inputRate * 0.35) ? Int(inputRate * 0.09) : 0
        let slice = Array(raw[skip...])
        guard slice.count > 64 else { return [] }

        // 1. Remove mean DC + gentle 85 Hz HPF + 4.6 kHz anti-alias LPF
        let mean = slice.reduce(0, +) / Float(slice.count)
        var hpf = Biquad.highPass(freq: 85.0, sr: inputRate)
        var lpf = Biquad.lowPass(freq: 4600.0, sr: inputRate)

        var clean = [Float](repeating: 0, count: slice.count)
        for i in 0..<slice.count {
            clean[i] = lpf.process(hpf.process(slice[i] - mean))
        }

        // 2. Measure 85th-percentile 25ms frame RMS for gentle speech-level normalization
        let frameLen = max(1, Int(inputRate * 0.025))
        let frameCount = max(1, clean.count / frameLen)
        var frameRms = [Float](repeating: 0, count: frameCount)
        for f in 0..<frameCount {
            let start = f * frameLen
            let end = min(clean.count, start + frameLen)
            var sumSq: Float = 0
            for i in start..<end { sumSq += clean[i] * clean[i] }
            frameRms[f] = sqrt(sumSq / Float(max(1, end - start)))
        }
        let sortedRms = frameRms.sorted()
        let speechRms = sortedRms[min(sortedRms.count - 1, max(0, Int(Double(sortedRms.count) * 0.85)))]

        // Gentle gain capped at 3.0x so background noise is never pumped up
        let targetRms: Float = 0.16
        let gain: Float = speechRms > 0.01 ? min(3.0, max(0.55, targetRms / speechRms)) : 1.0

        // 3. Cubic Hermite resample to 16 kHz Whisper/Parakeet native rate + smooth tanh limiter
        let ratio = inputRate / outputRate
        let outCount = max(1, Int(Double(clean.count) / ratio))
        var out = [Int16](repeating: 0, count: outCount)
        let n = clean.count
        for i in 0..<outCount {
            let pos = Double(i) * ratio
            let idx = Int(floor(pos))
            let t = Float(pos - Double(idx))
            let s0 = clean[max(0, idx - 1)]
            let s1 = clean[min(n - 1, idx)]
            let s2 = clean[min(n - 1, idx + 1)]
            let s3 = clean[min(n - 1, idx + 2)]
            let a0 = -0.5 * s0 + 1.5 * s1 - 1.5 * s2 + 0.5 * s3
            let a1 = s0 - 2.5 * s1 + 2.0 * s2 - 0.5 * s3
            let a2 = -0.5 * s0 + 0.5 * s2
            let interp = ((a0 * t + a1) * t + a2) * t + s1
            let limited = tanh(interp * gain) * 0.90
            out[i] = Int16(max(-32_767, min(32_767, Int(round(limited * 32_767.0)))))
        }

        // Gentle 8ms fade-in/out to prevent boundary click
        let fade = min(128, out.count / 4)
        for i in 0..<fade {
            let w = Float(i) / Float(max(1, fade))
            out[i] = Int16(Float(out[i]) * w)
            out[out.count - 1 - i] = Int16(Float(out[out.count - 1 - i]) * w)
        }
        remoteLog(String(format: "mic DSP: %.2fs -> %.2fs (16kHz) speechRMS=%.3f gain=%.2fx",
                         Double(raw.count) / inputRate, Double(out.count) / outputRate, speechRms, gain))
        return out
    }
}

private struct AudioIssue: LocalizedError {
    let message: String
    init(_ message: String) { self.message = message }
    var errorDescription: String? { message }
}

private struct VirtualMicRoute {
    let name: String
    let uid: String
    let gain: Float
}

private enum SystemAudioInput {
    static let routes = [
        VirtualMicRoute(name: "BlackHole 2ch", uid: "BlackHole2ch_UID", gain: 1.5),
        VirtualMicRoute(name: "Jump Desktop Microphone", uid: "com.p5sys.jump.audio.driver_mic_v001", gain: 2.4),
    ]

    static func defaultDeviceID() -> AudioDeviceID? {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDefaultInputDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var deviceID = AudioDeviceID(0)
        var size = UInt32(MemoryLayout<AudioDeviceID>.size)
        guard AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size, &deviceID) == noErr,
              deviceID != 0 else { return nil }
        return deviceID
    }

    @discardableResult
    static func setDefaultDeviceID(_ deviceID: AudioDeviceID) -> Bool {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDefaultInputDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var target = deviceID
        let size = UInt32(MemoryLayout<AudioDeviceID>.size)
        return AudioObjectSetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, size, &target) == noErr
    }

    static func findVirtualRoute() -> (route: VirtualMicRoute, deviceID: AudioDeviceID)? {
        for route in routes {
            if let deviceID = deviceID(forUID: route.uid) {
                return (route, deviceID)
            }
        }
        return nil
    }

    static func deviceID(forUID uid: String) -> AudioDeviceID? {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size) == noErr else {
            return nil
        }
        let count = Int(size) / MemoryLayout<AudioDeviceID>.size
        var devices = [AudioDeviceID](repeating: 0, count: count)
        guard AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size, &devices) == noErr else {
            return nil
        }
        for id in devices where deviceUID(id) == uid {
            return id
        }
        return nil
    }

    static func deviceUID(_ deviceID: AudioDeviceID) -> String? {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyDeviceUID,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var value: Unmanaged<CFString>?
        var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        guard AudioObjectGetPropertyData(deviceID, &address, 0, nil, &size, &value) == noErr else { return nil }
        return value?.takeRetainedValue() as String?
    }
}

private final class LiveMicrophone {
    private static let maxOutputFrames = 2400
    private static let outputBytesPerFrame = 8

    private let audioQueueDispatch = DispatchQueue(label: "dev.ndrt.psp-go-remote.audio", qos: .userInteractive)
    private let lock = NSLock()
    private var queue: AudioQueueRef?
    private var freeBuffers: [AudioQueueBufferRef] = []
    private var lastSample: Float = 0
    private var phase = 0.0
    private var started = false
    let route: VirtualMicRoute
    let deviceID: AudioDeviceID

    init() throws {
        guard let found = SystemAudioInput.findVirtualRoute() else {
            throw AudioIssue("Per il microfono live serve BlackHole 2ch o Jump Desktop Microphone.")
        }
        route = found.route
        deviceID = found.deviceID

        var format = AudioStreamBasicDescription(
            mSampleRate: liveSampleRate, mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
            mBytesPerPacket: UInt32(Self.outputBytesPerFrame), mFramesPerPacket: 1,
            mBytesPerFrame: UInt32(Self.outputBytesPerFrame),
            mChannelsPerFrame: 2, mBitsPerChannel: 32, mReserved: 0
        )
        var created: AudioQueueRef?
        let result = AudioQueueNewOutputWithDispatchQueue(&created, &format, 0, audioQueueDispatch) { [weak self] queue, buffer in
            guard let self else { return }
            self.lock.lock()
            if self.queue == queue {
                self.freeBuffers.append(buffer)
            }
            self.lock.unlock()
        }
        guard result == noErr, let created else {
            throw AudioIssue("Uscita audio non disponibile (\(result))")
        }
        queue = created
        do {
            let uidString = route.uid as CFString
            var value = Unmanaged.passUnretained(uidString)
            let setResult = AudioQueueSetProperty(
                created, kAudioQueueProperty_CurrentDevice, &value,
                UInt32(MemoryLayout.size(ofValue: value))
            )
            guard setResult == noErr else {
                throw AudioIssue("Impossibile aprire \(route.name) (\(setResult))")
            }
            let bufferBytes = UInt32(Self.maxOutputFrames * Self.outputBytesPerFrame)
            for _ in 0..<8 {
                var buffer: AudioQueueBufferRef?
                let allocResult = AudioQueueAllocateBuffer(created, bufferBytes, &buffer)
                guard allocResult == noErr, let buffer else {
                    throw AudioIssue("Buffer audio non disponibile (\(allocResult))")
                }
                freeBuffers.append(buffer)
            }
            enqueueSilence(frames: 1024)
            enqueueSilence(frames: 1024)
            let startResult = AudioQueueStart(created, nil)
            guard startResult == noErr else {
                throw AudioIssue("Avvio del microfono virtuale fallito (\(startResult))")
            }
            started = true
        } catch {
            close(immediately: true)
            throw error
        }
    }

    func append(_ pcm: Data) throws {
        guard pcm.count == 1024 else { return }
        lock.lock()
        guard let queue, let buffer = freeBuffers.popLast() else {
            lock.unlock()
            return
        }
        lock.unlock()

        let inputCount = 512
        let step = pspSampleRate / liveSampleRate
        let output = buffer.pointee.mAudioData.assumingMemoryBound(to: Float.self)
        var outFrames = 0
        var prev = lastSample
        var pos = phase
        let gain = route.gain

        pcm.withUnsafeBytes { bytes in
            let sampleAt: (Int) -> Float = { index in
                if index < 0 { return prev }
                let clamped = min(index, inputCount - 1)
                return Float(bytes.loadUnaligned(fromByteOffset: clamped * 2, as: Int16.self)) / 32_768.0
            }
            while pos < Double(inputCount) && outFrames < Self.maxOutputFrames {
                let base = Int(floor(pos))
                let frac = Float(pos - Double(base))
                let s0 = sampleAt(base - 1)
                let s1 = sampleAt(base)
                let interpolated = s0 + (s1 - s0) * frac
                let boosted = tanh(interpolated * gain)
                output[outFrames * 2] = boosted
                output[outFrames * 2 + 1] = boosted
                outFrames += 1
                pos += step
            }
            prev = sampleAt(inputCount - 1)
        }

        lastSample = prev
        phase = pos - Double(inputCount)
        buffer.pointee.mAudioDataByteSize = UInt32(outFrames * Self.outputBytesPerFrame)
        let result = AudioQueueEnqueueBuffer(queue, buffer, 0, nil)
        guard result == noErr else {
            throw AudioIssue("Invio al microfono virtuale fallito (\(result))")
        }
    }

    func enqueueSilence(frames: Int) {
        lock.lock()
        guard let queue, let buffer = freeBuffers.popLast() else {
            lock.unlock()
            return
        }
        lock.unlock()

        let clampedFrames = min(frames, Self.maxOutputFrames)
        let byteCount = clampedFrames * Self.outputBytesPerFrame
        memset(buffer.pointee.mAudioData, 0, byteCount)
        buffer.pointee.mAudioDataByteSize = UInt32(byteCount)
        AudioQueueEnqueueBuffer(queue, buffer, 0, nil)
    }

    func close(immediately: Bool) {
        lock.lock()
        guard let queue else {
            lock.unlock()
            return
        }
        self.queue = nil
        freeBuffers.removeAll()
        let wasStarted = started
        started = false
        lock.unlock()

        AudioQueueStop(queue, immediately || !wasStarted)
        AudioQueueDispose(queue, true)
    }
}

final class PSPMicrophone {
    private let status: (String) -> Void
    private let directory = FileManager.default.temporaryDirectory.appendingPathComponent("PSPGoRemote-Recordings", isDirectory: true)
    private var live: LiveMicrophone?
    private var rawSamples: [Float] = []
    private var recordingWav = false
    private var previousDefaultInput: AudioDeviceID?
    private var superwhisperLiveActive = false
    private var startWorkItem: DispatchWorkItem?
    private var stopWorkItem: DispatchWorkItem?
    private var restoreWorkItem: DispatchWorkItem?
    var liveSuperwhisper = false

    init(status: @escaping (String) -> Void = { NSLog("%@", $0) }) {
        self.status = status
        pruneOldRecordings()
    }

    private func pruneOldRecordings() {
        let files = (try? FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: [.contentModificationDateKey])) ?? []
        let cutoff = Date(timeIntervalSinceNow: -86_400)
        for file in files where file.pathExtension == "wav" && UUID(uuidString: file.deletingPathExtension().lastPathComponent) != nil {
            guard let modified = try? file.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate,
                  modified < cutoff else { continue }
            try? FileManager.default.removeItem(at: file)
        }
    }

    func begin() {
        clearTimers()
        if liveSuperwhisper && beginLiveSuperwhisper() {
            return
        }
        beginWavRecording()
    }

    func append(_ pcm: Data) {
        guard pcm.count == 1024 else { return }
        do {
            if let live {
                try live.append(pcm)
                return
            }
            guard recordingWav else { return }
            pcm.withUnsafeBytes { bytes in
                rawSamples.reserveCapacity(rawSamples.count + 512)
                for i in 0..<512 {
                    let s = bytes.loadUnaligned(fromByteOffset: i * 2, as: Int16.self)
                    rawSamples.append(Float(s) / 32_768.0)
                }
            }
        } catch {
            cancel()
            status(error.localizedDescription)
        }
    }

    func finish() {
        if let live {
            finishLiveSuperwhisper(live)
            return
        }
        finishWavRecording()
    }

    static func activeSuperwhisperModeName() -> String {
        let key = UserDefaults(suiteName: superwhisperID)?.string(forKey: "activeModeKey") ?? ""
        let modesDir = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Documents/superwhisper/modes")
        if !key.isEmpty, let files = try? FileManager.default.contentsOfDirectory(at: modesDir, includingPropertiesForKeys: nil) {
            for file in files where file.pathExtension == "json" {
                guard let data = try? Data(contentsOf: file),
                      let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                      let modeKey = json["key"] as? String, modeKey == key,
                      let name = json["name"] as? String else { continue }
                let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
                if !trimmed.isEmpty { return trimmed }
            }
        }
        return key.isEmpty ? "Superwhisper" : key.capitalized
    }

    func cancel() {
        clearTimers()
        if superwhisperLiveActive {
            superwhisperLiveActive = false
            triggerSuperwhisperRecord()
        }
        live?.close(immediately: true)
        live = nil
        restoreDefaultInput()
        recordingWav = false
        rawSamples.removeAll(keepingCapacity: false)
    }

    func cancelAndDismiss() {
        clearTimers()
        let wasActive = superwhisperLiveActive || recordingWav
        superwhisperLiveActive = false
        live?.close(immediately: true)
        live = nil
        restoreDefaultInput()
        recordingWav = false
        rawSamples.removeAll(keepingCapacity: false)
        if wasActive {
            status("△ Recording cancelled")
        }
    }

    private func beginLiveSuperwhisper() -> Bool {
        if let existing = live {
            existing.close(immediately: true)
            live = nil
        }
        do {
            let route = try LiveMicrophone()
            let currentDefault = SystemAudioInput.defaultDeviceID()
            if previousDefaultInput == nil, let currentDefault, currentDefault != route.deviceID {
                previousDefaultInput = currentDefault
            }
            guard SystemAudioInput.setDefaultDeviceID(route.deviceID) else {
                route.close(immediately: true)
                return false
            }
            live = route
            status("△ Live Superwhisper → " + route.route.name)
            let trigger = DispatchWorkItem { [weak self] in
                guard let self, self.live != nil else { return }
                self.superwhisperLiveActive = true
                self.triggerSuperwhisperRecord()
            }
            startWorkItem = trigger
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.12, execute: trigger)
            return true
        } catch {
            status(error.localizedDescription)
            return false
        }
    }

    private func finishLiveSuperwhisper(_ activeLive: LiveMicrophone) {
        startWorkItem?.cancel()
        startWorkItem = nil
        activeLive.enqueueSilence(frames: 2400)
        activeLive.enqueueSilence(frames: 2400)

        let wasTriggered = superwhisperLiveActive
        superwhisperLiveActive = false

        let stop = DispatchWorkItem { [weak self] in
            guard let self else { return }
            if wasTriggered {
                self.triggerSuperwhisperRecord()
            }
            self.status("△ Transcribing in Superwhisper…")
        }
        stopWorkItem = stop
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.22, execute: stop)

        let restore = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.live?.close(immediately: true)
            self.live = nil
            self.restoreDefaultInput()
            self.status("△ Live Superwhisper (virtual mic)")
        }
        restoreWorkItem = restore
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.65, execute: restore)
    }

    private func beginWavRecording() {
        cancel()
        rawSamples.removeAll(keepingCapacity: true)
        rawSamples.reserveCapacity(Int(pspSampleRate * 10))
        recordingWav = true
        status("△ Recording from PSP mic…")
    }

    private func finishWavRecording() {
        guard recordingWav else { return }
        recordingWav = false
        let captured = rawSamples
        rawSamples.removeAll(keepingCapacity: false)

        let processed = SpeechDSP.enhance(captured, inputRate: pspSampleRate, outputRate: whisperSampleRate)
        guard !processed.isEmpty else {
            status("No audio samples received")
            return
        }

        let path: URL
        do {
            pruneOldRecordings()
            try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true,
                                                    attributes: [.posixPermissions: 0o700])
            path = directory.appendingPathComponent(UUID().uuidString).appendingPathExtension("wav")
            let settings: [String: Any] = [
                AVFormatIDKey: kAudioFormatLinearPCM,
                AVSampleRateKey: whisperSampleRate,
                AVNumberOfChannelsKey: 1,
                AVLinearPCMBitDepthKey: 16,
                AVLinearPCMIsFloatKey: false,
                AVLinearPCMIsBigEndianKey: false,
            ]
            let file = try AVAudioFile(forWriting: path, settings: settings, commonFormat: .pcmFormatInt16, interleaved: true)
            guard let buffer = AVAudioPCMBuffer(pcmFormat: file.processingFormat, frameCapacity: AVAudioFrameCount(processed.count)),
                  let dst = buffer.int16ChannelData?[0] else {
                status("Audio buffer allocation failed")
                return
            }
            buffer.frameLength = AVAudioFrameCount(processed.count)
            processed.withUnsafeBufferPointer { src in
                if let base = src.baseAddress {
                    dst.update(from: base, count: processed.count)
                }
            }
            try file.write(from: buffer)
        } catch {
            status(error.localizedDescription)
            return
        }

        guard let app = NSWorkspace.shared.urlForApplication(withBundleIdentifier: superwhisperID) else {
            status("Superwhisper not found · " + path.path)
            return
        }
        let options = NSWorkspace.OpenConfiguration()
        options.activates = false
        NSWorkspace.shared.open([path], withApplicationAt: app, configuration: options) { [status] _, error in
            DispatchQueue.main.async {
                if let error { status(error.localizedDescription + " · " + path.path); return }
                status("△ Sent to Superwhisper")
            }
        }
    }

    private func restoreDefaultInput() {
        guard let saved = previousDefaultInput else { return }
        previousDefaultInput = nil
        SystemAudioInput.setDefaultDeviceID(saved)
    }

    private func clearTimers() {
        startWorkItem?.cancel()
        startWorkItem = nil
        stopWorkItem?.cancel()
        stopWorkItem = nil
        restoreWorkItem?.cancel()
        restoreWorkItem = nil
    }

    private func triggerSuperwhisperRecord() {
        guard let app = NSWorkspace.shared.urlForApplication(withBundleIdentifier: superwhisperID),
              let link = URL(string: "superwhisper://record") else {
            status("Superwhisper not found")
            return
        }
        let options = NSWorkspace.OpenConfiguration()
        options.activates = false
        NSWorkspace.shared.open([link], withApplicationAt: app, configuration: options) { [status] _, error in
            guard let error else { return }
            DispatchQueue.main.async { status(error.localizedDescription) }
        }
    }
}
