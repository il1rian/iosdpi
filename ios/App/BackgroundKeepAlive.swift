import AVFoundation
import Combine
import Foundation

/// Keeps a sideloaded build alive in the background by playing an endless
/// zero-amplitude buffer with the `.playback` audio category.
///
/// This is a keep-alive trick for sideloaded/development builds. App Store
/// review would reject an app that plays silence to stay resident, so the
/// feature is opt-in and can be switched off at any time. The `.mixWithOthers`
/// option (no ducking) means the user's music keeps playing normally.
final class BackgroundKeepAlive: ObservableObject {
    @Published private(set) var isActive = false
    @Published private(set) var errorText: String?

    private let engine = AVAudioEngine()
    private let player = AVAudioPlayerNode()
    private var buffer: AVAudioPCMBuffer?
    private var started = false
    private var sessionActive = false

    init() {
        engine.attach(player)
    }

    /// Must be called on the main thread.
    func start() {
        guard !isActive else { return }
        errorText = nil

        let session = AVAudioSession.sharedInstance()
        do {
            try session.setCategory(.playback, mode: .default, options: [.mixWithOthers])
            try session.setActive(true)
            sessionActive = true
        } catch {
            errorText = "Audio session failed: \(error.localizedDescription)"
            cleanup()
            return
        }

        guard let format = AVAudioFormat(standardFormatWithSampleRate: 44_100, channels: 1) else {
            errorText = "Could not create a 44.1 kHz mono format."
            cleanup()
            return
        }
        guard let silent = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: 44_100) else {
            errorText = "Could not allocate the silent buffer."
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

        engine.connect(player, to: engine.mainMixerNode, format: format)
        engine.prepare()
        do {
            try engine.start()
        } catch {
            errorText = "Audio engine failed: \(error.localizedDescription)"
            cleanup()
            return
        }

        started = true
        player.play()
        // Keep a small queue of silent buffers so there is never a gap where
        // iOS could consider the app idle.
        enqueueBuffer()
        enqueueBuffer()
        enqueueBuffer()
        isActive = true
    }

    /// Must be called on the main thread. Safe to call repeatedly.
    func stop() {
        started = false
        player.stop()
        engine.stop()
        cleanup()
        isActive = false
    }

    private func enqueueBuffer() {
        guard started, let buffer = buffer else { return }
        player.scheduleBuffer(buffer, at: nil, options: []) { [weak self] in
            DispatchQueue.main.async {
                self?.enqueueBuffer()
            }
        }
    }

    private func cleanup() {
        started = false
        player.stop()
        engine.stop()
        if sessionActive {
            do {
                try AVAudioSession.sharedInstance().setActive(false, options: .notifyOthersOnDeactivation)
            } catch {
                errorText = "Could not release the audio session: \(error.localizedDescription)"
            }
            sessionActive = false
        }
    }
}
