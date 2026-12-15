@preconcurrency import AVFoundation
import CoreImage
import Foundation

/// Session state is confined to queue. Only the first frame is retained, in memory;
/// capture is then stopped. No file output, face detection or tracking is configured.
final class CameraWidthCapture: NSObject, AVCaptureVideoDataOutputSampleBufferDelegate, @unchecked Sendable {
    private let queue = DispatchQueue(label: "org.marathonspatial.camera-width")
    private var session: AVCaptureSession?
    private var completion: (@Sendable (CGImage?, String?) -> Void)?
    private var generation = 0

    func capture(completion: @escaping @Sendable (CGImage?, String?) -> Void) {
        queue.async { [self] in
            finish(image: nil, error: "Previous capture cancelled.")
            self.completion = completion
            generation += 1
            let current = generation
            do {
                guard AVCaptureDevice.authorizationStatus(for: .video) == .authorized else {
                    finish(image: nil, error: "Camera permission was not granted."); return
                }
                guard let device = AVCaptureDevice.default(for: .video) else {
                    finish(image: nil, error: "No camera is available."); return
                }
                let next = AVCaptureSession()
                next.sessionPreset = .high
                let input = try AVCaptureDeviceInput(device: device)
                let output = AVCaptureVideoDataOutput()
                output.alwaysDiscardsLateVideoFrames = true
                output.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA]
                guard next.canAddInput(input), next.canAddOutput(output) else {
                    finish(image: nil, error: "This camera cannot provide a frame."); return
                }
                next.addInput(input); next.addOutput(output)
                output.setSampleBufferDelegate(self, queue: queue)
                session = next
                next.startRunning()
                queue.asyncAfter(deadline: .now() + 8) { [self] in
                    guard generation == current, self.completion != nil else { return }
                    finish(image: nil, error: "Camera timed out. No image was saved.")
                }
            } catch { finish(image: nil, error: error.localizedDescription) }
        }
    }
    func cancel() { queue.async { [self] in generation += 1; finish(image: nil, error: nil) } }
    func captureOutput(_ output: AVCaptureOutput, didOutput sampleBuffer: CMSampleBuffer, from connection: AVCaptureConnection) {
        guard completion != nil, let pixels = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }
        let image = CIImage(cvPixelBuffer: pixels)
        let frame = CIContext(options: [.cacheIntermediates: false]).createCGImage(image, from: image.extent)
        finish(image: frame, error: frame == nil ? "Could not read the camera frame." : nil)
    }
    private func finish(image: CGImage?, error: String?) {
        session?.stopRunning()
        session = nil
        let callback = completion
        completion = nil
        callback?(image, error)
    }
}
