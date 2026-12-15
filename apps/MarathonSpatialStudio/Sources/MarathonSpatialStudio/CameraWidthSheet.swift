import AVFoundation
import StudioKit
import SwiftUI

struct CameraWidthSheet: View {
    var apply: (Double) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var camera = CameraWidthCapture()
    @State private var image: CGImage?
    @State private var points: [CameraWidthCalibration.Point] = []
    @State private var referenceCm: Double?
    @State private var samePlane = false
    @State private var capturing = false
    @State private var captureGeneration = 0
    @State private var message: String?
    @State private var captureTask: Task<Void, Never>?
    private let labels = ["Reference left", "Reference right", "Head left (above ears)", "Head right (above ears)"]
    private var estimate: Result<Double, Error>? {
        guard let image, points.count == 4 else { return nil }
        return Result { try CameraWidthCalibration.widthMetres(referenceStart: points[0], referenceEnd: points[1], headStart: points[2], headEnd: points[3], referenceMetres: (referenceCm ?? .nan) / 100, imageWidth: Double(image.width), imageHeight: Double(image.height), samePlaneConfirmed: samePlane) }
    }
    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Calibrated head width").font(.title2.bold())
            Text("Face the camera squarely. Hold a measured horizontal ruler segment beside your head, at the same distance from the camera as the head-width points just above your ears. Keep both parallel to the image plane. A helper can improve alignment.")
            Text("One frame stays in memory while this sheet is open. The camera stops after capture. No image is saved and no head orientation is estimated.").font(.caption).foregroundStyle(.secondary)
            HStack {
                TextField("Reference length", value: $referenceCm, format: .number).frame(width: 160)
                Text("cm (2–30)")
                Button(capturing ? "Capturing…" : "Capture one frame") { capture() }.disabled(capturing)
                if capturing { Button("Cancel capture") { captureGeneration += 1; captureTask?.cancel(); camera.cancel(); capturing = false } }
            }
            if let image {
                Text(points.count < 4 ? "Click point \(points.count + 1): \(labels[points.count])" : "Review all four markers. Reset to correct them.")
                GeometryReader { geometry in
                    let scale = min(geometry.size.width / CGFloat(image.width), geometry.size.height / CGFloat(image.height))
                    let size = CGSize(width: CGFloat(image.width) * scale, height: CGFloat(image.height) * scale)
                    ZStack(alignment: .topLeading) {
                        Image(decorative: image, scale: 1).resizable().frame(width: size.width, height: size.height)
                        ForEach(Array(points.enumerated()), id: \.offset) { index, point in
                            Text("\(index + 1)").font(.caption.bold()).foregroundStyle(.white)
                                .padding(5).background(index < 2 ? Color.blue : Color.orange, in: Circle())
                                .position(x: point.x * scale, y: point.y * scale)
                        }
                    }
                    .frame(width: size.width, height: size.height)
                    .contentShape(Rectangle())
                    .gesture(SpatialTapGesture().onEnded { event in
                        guard points.count < 4 else { return }
                        points.append(.init(x: event.location.x / scale, y: event.location.y / scale))
                    })
                }.frame(height: 320)
                HStack {
                    Button("Reset markers") { points = []; samePlane = false }
                    if !points.isEmpty { Button("Undo last marker") { points.removeLast(); samePlane = false } }
                }
                Toggle("I confirm the reference and head-width points were in the same plane and equally far from the camera.", isOn: $samePlane)
                if let estimate {
                    switch estimate {
                    case .success(let width): Text("Estimated width: \(width * 100, specifier: "%.1f") cm. Perspective and manual placement affect accuracy; check with a tape measure.")
                    case .failure(let error): Text(error.localizedDescription).foregroundStyle(.orange)
                    }
                }
            }
            if let message { Text(message).foregroundStyle(.secondary) }
            HStack {
                Button("Close without applying") { dismiss() }
                Spacer()
                if case .success(let width) = estimate {
                    Button("Use this width") { apply(width); dismiss() }.buttonStyle(.borderedProminent)
                }
            }
        }
        .padding(24).frame(width: 720)
        .onDisappear { captureGeneration += 1; captureTask?.cancel(); camera.cancel(); capturing = false; image = nil; points = [] }
    }
    private func capture() {
        image = nil; points = []; samePlane = false; message = nil; capturing = true
        captureGeneration += 1
        let generation = captureGeneration
        captureTask = Task { @MainActor in
            let allowed = await AVCaptureDevice.requestAccess(for: .video)
            guard !Task.isCancelled else { capturing = false; return }
            guard allowed else { capturing = false; message = "Camera permission was declined. You can use a tape measurement in Listening Setup."; return }
            camera.capture { frame, error in
                Task { @MainActor in
                    guard generation == captureGeneration, capturing else { return }
                    image = frame; message = error; capturing = false
                }
            }
        }
    }
}
