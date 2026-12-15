import Foundation

/// Manual image-plane geometry only; no camera, face detection or orientation estimation.
public enum CameraWidthCalibration {
    public struct Point: Equatable, Sendable {
        public var x: Double
        public var y: Double
        public init(x: Double, y: Double) { self.x = x; self.y = y }
    }
    public enum Failure: Error, Equatable, LocalizedError {
        case invalidImage, invalidReference, markersOutsideImage, markersTooClose, unalignedMarkers, planeNotConfirmed, implausibleWidth
        public var errorDescription: String? {
            switch self {
            case .invalidImage: "The captured image dimensions are invalid."
            case .invalidReference: "Enter the measured reference length between 2 and 30 cm."
            case .markersOutsideImage: "Place all four markers inside the captured image."
            case .markersTooClose: "The markers are too close. Move closer and capture again."
            case .unalignedMarkers: "Align the reference and head-width markers horizontally. Hold the reference parallel to the image plane."
            case .planeNotConfirmed: "Confirm that the reference and head-width points were in the same plane, equally far from the camera."
            case .implausibleWidth: "The estimate is outside 12–18 cm. Check the reference length, plane and markers; use a tape measure if needed."
            }
        }
    }
    public static func widthMetres(referenceStart: Point, referenceEnd: Point, headStart: Point, headEnd: Point,
                                   referenceMetres: Double, imageWidth: Double, imageHeight: Double,
                                   samePlaneConfirmed: Bool) throws -> Double {
        guard imageWidth.isFinite, imageHeight.isFinite, imageWidth >= 80, imageHeight >= 80,
              imageWidth <= 32768, imageHeight <= 32768 else { throw Failure.invalidImage }
        guard referenceMetres.isFinite, (0.02...0.30).contains(referenceMetres) else { throw Failure.invalidReference }
        guard samePlaneConfirmed else { throw Failure.planeNotConfirmed }
        for point in [referenceStart, referenceEnd, headStart, headEnd] {
            guard point.x.isFinite, point.y.isFinite, (0...imageWidth).contains(point.x), (0...imageHeight).contains(point.y)
            else { throw Failure.markersOutsideImage }
        }
        let referenceSpan = abs(referenceEnd.x - referenceStart.x)
        let headSpan = abs(headEnd.x - headStart.x)
        guard referenceSpan >= 20, headSpan >= 40 else { throw Failure.markersTooClose }
        guard abs(referenceEnd.y - referenceStart.y) <= referenceSpan * 0.10,
              abs(headEnd.y - headStart.y) <= headSpan * 0.10 else { throw Failure.unalignedMarkers }
        let width = referenceMetres * headSpan / referenceSpan
        guard (0.12...0.18).contains(width) else { throw Failure.implausibleWidth }
        return width
    }
}
