import AVFoundation
import Combine
import Foundation

private final class NotificationToken: @unchecked Sendable {
    private let token: NSObjectProtocol

    init(_ token: NSObjectProtocol) {
        self.token = token
    }

    deinit {
        NotificationCenter.default.removeObserver(token)
    }
}

/// Keeps a sideloaded build alive in the background by playing an endless
/// zero-amplitude buffer with the `.playback` audio category.
///
/// This is a keep-alive trick for sideloaded/development builds. App Store
/// review would reject an app that plays silence to stay resident, so the
/// feature is opt-in and can be switched off at any time. The `.mixWithOthers`
/// option (no ducking) means the user's music keeps playing normally.
@MainActor
final class BackgroundKeepAlive: ObservableObject {
    @Published private(set) var isActive = false
    @Published private(set) var errorText: String?

    private let engine = AVAudioEngine()
    private let player = AVAudioPlayerNode()
    private var buffer: AVAudioPCMBuffer?
    private var started = false
    private var sessionActive = false
    private var isConnected = false
    private var interruptionToken: NotificationToken?

    init() {
        engine.attach(player)
        let observer = NotificationCenter.default.addObserver(
            forName: AVAudioSession.interruptionNotification,
            object: AVAudioSession.sharedInstance(),
            queue: .main
        ) { [weak self] notification in
            let typeValue = notification.userInfo?[AVAudioSessionInterruptionTypeKey] as? UInt
            let optionsValue = notification.userInfo?[AVAudioSessionInterruptionOptionKey] as? UInt
            Task { @MainActor [weak self] in
                self?.handleInterruption(typeValue: typeValue, optionsValue: optionsValue)
            }
        }
        interruptionToken = NotificationToken(observer)
    }

    func start() {
        guard !isActive else { return }
        errorText = nil

        let session = AVAudioSession.sharedInstance()
        do {
            try session.setCategory(.playback, mode: .default, options: [.mixWithOthers])
            try session.setActive(true)
            sessionActive = true
        } catch {
            errorText = String(localized: "Audio session failed: \(error.localizedDescription)")
            cleanup()
            return
        }

        guard let format = AVAudioFormat(standardFormatWithSampleRate: 44_100, channels: 1) else {
            errorText = String(localized: "Could not create a 44.1 kHz mono format.")
            cleanup()
            return
        }
        if buffer == nil {
            guard let silent = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: 44_100) else {
                errorText = String(localized: "Could not allocate the silent buffer.")
                cleanup()
                return
            }
            silent.frameLength = 44_100
            if let channels = silent.floatChannelData {
                let byteCount = Int(silent.frameLength) * MemoryLayout<Float>.size
                for channel in 0..<Int(format.channelCount) {
                    memset(channels[channel], 0, byteCount)
                }
            }
            buffer = silent
        }

        guard let silent = buffer else {
            cleanup()
            return
        }

        if !isConnected {
            engine.connect(player, to: engine.mainMixerNode, format: format)
            isConnected = true
        }
        engine.prepare()
        do {
            try engine.start()
        } catch {
            errorText = String(localized: "Audio engine failed: \(error.localizedDescription)")
            cleanup()
            return
        }

        started = true
        player.stop()
        // Native `.loops` keeps the silent buffer looping in CoreAudio without
        // waking the main thread every second.
        player.scheduleBuffer(silent, at: nil, options: .loops, completionHandler: nil)
        player.play()
        isActive = true
    }

    /// Safe to call repeatedly.
    func stop() {
        cleanup()
        errorText = nil
        isActive = false
    }

    private func handleInterruption(typeValue: UInt?, optionsValue: UInt?) {
        guard started,
              let typeValue,
              let type = AVAudioSession.InterruptionType(rawValue: typeValue) else {
            return
        }

        switch type {
        case .began:
            player.pause()
            engine.pause()
            // Report inactive while interrupted: otherwise the UI claims
            // keep-alive is running, start() stays a no-op, and an
            // interruption without shouldResume can never recover.
            isActive = false
        case .ended:
            let options = AVAudioSession.InterruptionOptions(rawValue: optionsValue ?? 0)
            guard options.contains(.shouldResume) else {
                isActive = false
                return
            }
            do {
                try AVAudioSession.sharedInstance().setActive(true)
                sessionActive = true
                if !engine.isRunning {
                    try engine.start()
                }
                if let silent = buffer, !player.isPlaying {
                    player.stop()
                    player.scheduleBuffer(silent, at: nil, options: .loops, completionHandler: nil)
                    player.play()
                }
                isActive = true
                errorText = nil
            } catch {
                errorText = String(localized: "Audio resume failed: \(error.localizedDescription)")
                cleanup()
                isActive = false
            }
        @unknown default:
            break
        }
    }

    private func cleanup() {
        started = false
        isActive = false
        player.stop()
        engine.stop()
        if sessionActive {
            do {
                try AVAudioSession.sharedInstance().setActive(false, options: .notifyOthersOnDeactivation)
            } catch {
                if errorText == nil {
                    errorText = String(localized: "Could not release the audio session: \(error.localizedDescription)")
                }
            }
            sessionActive = false
        }
    }
}
