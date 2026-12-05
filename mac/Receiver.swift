import CryptoKit
import Foundation
import Network
import Security

func remoteLog(_ message: String) {
    let dir = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Logs/PSPGoRemote", isDirectory: true)
    try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    let file = dir.appendingPathComponent("app.log")
    let line = "\(ISO8601DateFormatter().string(from: Date())) \(message)\n"
    if let data = line.data(using: .utf8) {
        if FileManager.default.fileExists(atPath: file.path),
           let handle = try? FileHandle(forWritingTo: file) {
            _ = try? handle.seekToEnd()
            try? handle.write(contentsOf: data)
            try? handle.close()
        } else {
            try? data.write(to: file)
        }
    }
}

struct RemoteConfig {
    enum Invalid: LocalizedError {
        case key, port
        var errorDescription: String? {
            switch self {
            case .key: "Invalid pairing key in remote.cfg"
            case .port: "Invalid port in remote.cfg"
            }
        }
    }

    let key: SymmetricKey
    let port: NWEndpoint.Port
    let tunnelHost: String?

    init(url: URL) throws {
        let config = try String(contentsOf: url, encoding: .utf8)
        var fields: [String: String] = [:]
        for line in config.split(whereSeparator: \.isNewline) {
            let pair = line.split(separator: "=", maxSplits: 1)
            if pair.count == 2 {
                fields[pair[0].trimmingCharacters(in: .whitespaces)] = pair[1].trimmingCharacters(in: .whitespaces)
            }
        }
        let hex = Array((fields["key"] ?? "").utf8)
        guard hex.count == 32 || hex.count == 64 else { throw Invalid.key }
        var bytes = Data()
        for i in stride(from: 0, to: hex.count, by: 2) {
            let digits = String(decoding: hex[i...i + 1], as: UTF8.self)
            guard let byte = UInt8(digits, radix: 16) else { throw Invalid.key }
            bytes.append(byte)
        }
        key = SymmetricKey(data: bytes)
        guard let number = UInt16(fields["port"] ?? "45873"), number > 0,
              let parsed = NWEndpoint.Port(rawValue: number) else { throw Invalid.port }
        port = parsed
        let tunnel = fields["tunnel"] ?? ""
        tunnelHost = tunnel.isEmpty ? nil : tunnel
    }
}

private final class ClientLink {
    enum Phase {
        case prefix
        case lanHello(Data)
        case httpHeader
        case wsHello
        case challenge(nonces: Data)
        case streaming(key: SymmetricKey, counter: UInt64)
    }

    let connection: NWConnection
    var isWebSocket = false
    var rxBuffer = Data()
    var wsPayloadBuffer = Data()
    var phase: Phase = .prefix
    var closed = false

    init(_ connection: NWConnection) {
        self.connection = connection
    }

    var id: ObjectIdentifier { ObjectIdentifier(connection) }
}

final class Receiver {
    private static let wsGUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
    private static let watchdogTimeout: TimeInterval = 15.0

    private let listener: NWListener
    private let key: SymmetricKey
    private var sessions: [ObjectIdentifier: ClientLink] = [:]
    private var controller: ClientLink?
    private var lastFrame: TimeInterval = 0
    private var lastPing: TimeInterval = 0
    private var watchdog: Timer?
    var onStatus: (String) -> Void = { _ in }
    var onInput: (Data) -> Void = { _ in }
    var onAudio: (Data) -> Void = { _ in }
    var onDisconnect: () -> Void = {}

    init(config: RemoteConfig) throws {
        let tcp = NWProtocolTCP.Options()
        tcp.noDelay = true
        tcp.enableKeepalive = true
        tcp.keepaliveIdle = 10
        tcp.keepaliveInterval = 5
        tcp.keepaliveCount = 3
        listener = try NWListener(using: NWParameters(tls: nil, tcp: tcp), on: config.port)
        key = config.key
    }

    func start() {
        listener.stateUpdateHandler = { [weak self] state in
            switch state {
            case .ready:
                remoteLog("listener ready")
                self?.onStatus("Waiting for PSP Go")
            case .failed(let error):
                remoteLog("listener failed: \(error)")
                self?.onStatus("Network: " + error.localizedDescription)
            default: break
            }
        }
        listener.newConnectionHandler = { [weak self] connection in self?.accept(connection) }
        listener.start(queue: .main)
        watchdog = Timer.scheduledTimer(withTimeInterval: 1.0, repeats: true) { [weak self] _ in
            guard let self, let controller else { return }
            let now = ProcessInfo.processInfo.systemUptime
            if now - lastFrame > Self.watchdogTimeout {
                remoteLog("watchdog timeout (\(String(format: "%.1f", now - lastFrame))s without frames)")
                close(controller, reason: "watchdog")
                return
            }
            if controller.isWebSocket && now - lastPing >= 10.0 {
                lastPing = now
                // RFC 6455 Ping frame keeps Cloudflare Tunnel & NAT warm
                sendRaw(Data([0x89, 0x00]), to: controller)
            }
        }
        if let watchdog { RunLoop.main.add(watchdog, forMode: .common) }
    }

    func stop() {
        watchdog?.invalidate()
        listener.cancel()
        for link in Array(sessions.values) { close(link, reason: "stop") }
    }

    private func close(_ link: ClientLink, reason: String) {
        guard !link.closed else { return }
        link.closed = true
        sessions.removeValue(forKey: link.id)
        link.connection.stateUpdateHandler = nil
        link.connection.cancel()
        guard controller === link else { return }
        remoteLog("controller disconnected (\(link.isWebSocket ? "tunnel" : "lan"), reason=\(reason))")
        controller = nil
        onDisconnect()
        onStatus("Waiting for PSP Go")
    }

    private func accept(_ connection: NWConnection) {
        guard sessions.count < 8 else {
            connection.cancel()
            return
        }
        let link = ClientLink(connection)
        sessions[link.id] = link
        connection.stateUpdateHandler = { [weak self, weak link] state in
            guard let self, let link else { return }
            if case .failed(let err) = state { close(link, reason: "nw_failed:\(err)") }
        }
        connection.start(queue: .main)
        DispatchQueue.main.asyncAfter(deadline: .now() + 10) { [weak self, weak link] in
            guard let self, let link, !link.closed, controller !== link else { return }
            close(link, reason: "handshake_timeout")
        }
        receiveLoop(for: link)
    }

    private func receiveLoop(for link: ClientLink) {
        guard !link.closed, sessions[link.id] != nil else { return }
        link.connection.receive(minimumIncompleteLength: 1, maximumLength: 16_384) { [weak self, weak link] data, _, isComplete, error in
            guard let self, let link, !link.closed, sessions[link.id] != nil else { return }
            if let error {
                self.close(link, reason: "rx_error:\(error)")
                return
            }
            if let data, !data.isEmpty {
                link.rxBuffer.append(data)
                self.process(link)
            }
            if link.closed { return }
            if isComplete {
                self.close(link, reason: "rx_eof")
                return
            }
            self.receiveLoop(for: link)
        }
    }

    private func process(_ link: ClientLink) {
        while !link.closed {
            switch link.phase {
            case .prefix:
                guard link.rxBuffer.count >= 4 else { return }
                let prefix = Data(link.rxBuffer.prefix(4))
                if prefix == Data("PG02".utf8) {
                    link.rxBuffer.removeFirst(4)
                    link.isWebSocket = false
                    link.phase = .lanHello(prefix)
                } else if prefix == Data("GET ".utf8) {
                    link.isWebSocket = true
                    link.phase = .httpHeader
                } else {
                    close(link, reason: "bad_prefix")
                    return
                }

            case .lanHello(let prefix):
                guard link.rxBuffer.count >= 16 else { return }
                let rest = Data(link.rxBuffer.prefix(16))
                link.rxBuffer.removeFirst(16)
                beginChallenge(hello: prefix + rest, link: link)

            case .httpHeader:
                let delimiter = Data("\r\n\r\n".utf8)
                guard let range = link.rxBuffer.range(of: delimiter) else {
                    if link.rxBuffer.count > 4096 { close(link, reason: "http_too_large") }
                    return
                }
                let headerData = Data(link.rxBuffer[link.rxBuffer.startIndex..<range.upperBound])
                link.rxBuffer.removeSubrange(link.rxBuffer.startIndex..<range.upperBound)
                guard handleWebSocketUpgrade(headerData: headerData, link: link) else { return }
                link.phase = .wsHello

            case .wsHello:
                drainWebSocketFrames(link)
                guard !link.closed, link.wsPayloadBuffer.count >= 20 else { return }
                let hello = Data(link.wsPayloadBuffer.prefix(20))
                link.wsPayloadBuffer.removeFirst(20)
                beginChallenge(hello: hello, link: link)

            case .challenge(let nonces):
                if link.isWebSocket { drainWebSocketFrames(link) }
                guard !link.closed else { return }
                guard let clientProof = popLogical(32, from: link) else { return }
                let valid = HMAC<SHA256>.isValidAuthenticationCode(
                    clientProof, authenticating: Data("client".utf8) + nonces, using: key
                )
                guard valid else {
                    close(link, reason: "bad_client_mac")
                    return
                }
                if let existing = controller, existing !== link {
                    close(existing, reason: "replaced")
                }
                controller = link
                let now = ProcessInfo.processInfo.systemUptime
                lastFrame = now
                lastPing = now
                remoteLog("controller connected (\(link.isWebSocket ? "tunnel" : "lan"))")
                onStatus(link.isWebSocket ? "PSP Go connected · Tunnel" : "PSP Go connected · LAN")
                var ack = Data("OK".utf8)
                var modeBytes = Data(PSPMicrophone.activeSuperwhisperModeName().utf8.prefix(31))
                modeBytes.append(Data(repeating: 0, count: 32 - modeBytes.count))
                ack.append(modeBytes)
                sendLogical(ack, to: link)
                let streamKey = HMAC<SHA256>.authenticationCode(for: Data("stream".utf8) + nonces, using: key)
                link.phase = .streaming(key: SymmetricKey(data: Data(streamKey)), counter: 0)

            case .streaming(let streamKey, var counter):
                if link.isWebSocket { drainWebSocketFrames(link) }
                guard !link.closed else { return }
                var progressed = false
                while !link.closed {
                    let available = logicalAvailable(in: link)
                    guard available >= 3 else { break }
                    let header = peekLogical(3, from: link)
                    let type = header[0]
                    let count = Int(header[1]) | (Int(header[2]) << 8)
                    guard (type == 1 && count == 7) || (type == 2 && count == 1024) else {
                        close(link, reason: "bad_frame_hdr:\(type):\(count)")
                        return
                    }
                    let total = 3 + count + 16
                    guard available >= total else { break }
                    guard let frame = popLogical(total, from: link) else { break }
                    let sealed = frame.dropFirst(3)
                    let nonceBytes = withUnsafeBytes(of: counter.bigEndian) { Data(repeating: 0, count: 4) + $0 }
                    guard let nonce = try? AES.GCM.Nonce(data: nonceBytes),
                          let box = try? AES.GCM.SealedBox(nonce: nonce, ciphertext: sealed.prefix(count), tag: sealed.suffix(16)),
                          let payload = try? AES.GCM.open(box, using: streamKey, authenticating: header) else {
                        close(link, reason: "aes_gcm_fail")
                        return
                    }
                    counter += 1
                    progressed = true
                    lastFrame = ProcessInfo.processInfo.systemUptime
                    if type == 1 {
                        onInput(payload)
                    } else {
                        onAudio(payload)
                    }
                }
                link.phase = .streaming(key: streamKey, counter: counter)
                if !progressed { return }
            }
        }
    }

    private func handleWebSocketUpgrade(headerData: Data, link: ClientLink) -> Bool {
        guard let text = String(data: headerData, encoding: .utf8) else {
            sendNotFoundAndClose(link)
            return false
        }
        var wsKey: String?
        var hasUpgrade = false
        for line in text.split(separator: "\r\n").dropFirst() {
            let parts = line.split(separator: ":", maxSplits: 1)
            guard parts.count == 2 else { continue }
            let name = parts[0].trimmingCharacters(in: .whitespaces).lowercased()
            let value = parts[1].trimmingCharacters(in: .whitespaces)
            if name == "sec-websocket-key" { wsKey = value }
            if name == "upgrade" && value.lowercased() == "websocket" { hasUpgrade = true }
        }
        guard hasUpgrade, let wsKey, !wsKey.isEmpty else {
            sendNotFoundAndClose(link)
            return false
        }
        let acceptDigest = Insecure.SHA1.hash(data: Data((wsKey + Self.wsGUID).utf8))
        let acceptValue = Data(acceptDigest).base64EncodedString()
        let response = "HTTP/1.1 101 Switching Protocols\r\n" +
            "Upgrade: websocket\r\n" +
            "Connection: Upgrade\r\n" +
            "Sec-WebSocket-Accept: \(acceptValue)\r\n\r\n"
        sendRaw(Data(response.utf8), to: link)
        return true
    }

    private func sendNotFoundAndClose(_ link: ClientLink) {
        let reply = Data("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n".utf8)
        link.connection.send(content: reply, completion: .contentProcessed { [weak self, weak link] _ in
            guard let self, let link else { return }
            self.close(link, reason: "http_404")
        })
    }

    private func beginChallenge(hello: Data, link: ClientLink) {
        guard hello.prefix(4) == Data("PG02".utf8), hello.count == 20 else {
            close(link, reason: "bad_hello")
            return
        }
        var serverNonce = [UInt8](repeating: 0, count: 16)
        guard SecRandomCopyBytes(kSecRandomDefault, serverNonce.count, &serverNonce) == errSecSuccess else {
            close(link, reason: "rng_fail")
            return
        }
        let nonces = Data(hello.dropFirst(4)) + serverNonce
        let proof = HMAC<SHA256>.authenticationCode(for: Data("server".utf8) + nonces, using: key)
        sendLogical(Data(serverNonce) + proof, to: link)
        link.phase = .challenge(nonces: nonces)
    }

    // MARK: - Transport helpers (iterative, zero stack recursion)

    private func drainWebSocketFrames(_ link: ClientLink) {
        while !link.closed {
            guard link.rxBuffer.count >= 2 else { return }
            let b0 = link.rxBuffer[link.rxBuffer.startIndex]
            let b1 = link.rxBuffer[link.rxBuffer.startIndex + 1]
            let opcode = b0 & 0x0f
            let masked = (b1 & 0x80) != 0
            let lengthCode = Int(b1 & 0x7f)

            var headerLen = 2
            var payloadLen = lengthCode
            if lengthCode == 126 {
                guard link.rxBuffer.count >= 4 else { return }
                let hi = Int(link.rxBuffer[link.rxBuffer.startIndex + 2])
                let lo = Int(link.rxBuffer[link.rxBuffer.startIndex + 3])
                payloadLen = (hi << 8) | lo
                headerLen = 4
            } else if lengthCode == 127 {
                close(link, reason: "ws_len_127")
                return
            }

            guard payloadLen <= 65_536 else {
                close(link, reason: "ws_oversize")
                return
            }
            let maskLen = masked ? 4 : 0
            let totalLen = headerLen + maskLen + payloadLen
            guard link.rxBuffer.count >= totalLen else { return }

            let start = link.rxBuffer.startIndex
            var payload: Data
            if masked {
                let maskStart = start + headerLen
                let mask = [
                    link.rxBuffer[maskStart],
                    link.rxBuffer[maskStart + 1],
                    link.rxBuffer[maskStart + 2],
                    link.rxBuffer[maskStart + 3],
                ]
                var unmasked = [UInt8](link.rxBuffer[(maskStart + 4)..<(start + totalLen)])
                for i in 0..<unmasked.count {
                    unmasked[i] ^= mask[i & 3]
                }
                payload = Data(unmasked)
            } else {
                payload = Data(link.rxBuffer[(start + headerLen)..<(start + totalLen)])
            }
            link.rxBuffer.removeFirst(totalLen)

            switch opcode {
            case 0x8:
                close(link, reason: "ws_close")
                return
            case 0x9:
                lastFrame = ProcessInfo.processInfo.systemUptime
                var pong = Data([0x8a, UInt8(min(payload.count, 125))])
                pong.append(payload.prefix(125))
                sendRaw(pong, to: link)
            case 0xa:
                lastFrame = ProcessInfo.processInfo.systemUptime
            default:
                link.wsPayloadBuffer.append(payload)
            }
        }
    }

    private func logicalAvailable(in link: ClientLink) -> Int {
        link.isWebSocket ? link.wsPayloadBuffer.count : link.rxBuffer.count
    }

    private func peekLogical(_ count: Int, from link: ClientLink) -> Data {
        if link.isWebSocket {
            return Data(Array(link.wsPayloadBuffer.prefix(count)))
        }
        return Data(Array(link.rxBuffer.prefix(count)))
    }

    private func popLogical(_ count: Int, from link: ClientLink) -> Data? {
        if link.isWebSocket {
            guard link.wsPayloadBuffer.count >= count else { return nil }
            let out = Data(Array(link.wsPayloadBuffer.prefix(count)))
            link.wsPayloadBuffer.removeFirst(count)
            return out
        }
        guard link.rxBuffer.count >= count else { return nil }
        let out = Data(Array(link.rxBuffer.prefix(count)))
        link.rxBuffer.removeFirst(count)
        return out
    }

    private func sendRaw(_ data: Data, to link: ClientLink) {
        link.connection.send(content: data, completion: .contentProcessed { [weak self, weak link] error in
            guard let self, let link, let error else { return }
            self.close(link, reason: "tx_error:\(error)")
        })
    }

    private func sendLogical(_ payload: Data, to link: ClientLink) {
        guard link.isWebSocket else {
            sendRaw(payload, to: link)
            return
        }
        var frame = Data()
        frame.append(0x82)
        if payload.count < 126 {
            frame.append(UInt8(payload.count))
        } else if payload.count <= 0xffff {
            frame.append(126)
            frame.append(UInt8((payload.count >> 8) & 0xff))
            frame.append(UInt8(payload.count & 0xff))
        } else {
            close(link, reason: "tx_oversize")
            return
        }
        frame.append(payload)
        sendRaw(frame, to: link)
    }
}
