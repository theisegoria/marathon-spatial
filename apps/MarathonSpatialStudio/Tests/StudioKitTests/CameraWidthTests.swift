import Testing
@testable import StudioKit

struct CameraWidthTests {
    private typealias Point = CameraWidthCalibration.Point
    private func width(reference: Double = 0.1, headEnd: Point = .init(x: 400, y: 240), confirmed: Bool = true) throws -> Double {
        try CameraWidthCalibration.widthMetres(referenceStart: .init(x: 100, y: 100), referenceEnd: .init(x: 300, y: 100),
                                               headStart: .init(x: 100, y: 240), headEnd: headEnd,
                                               referenceMetres: reference, imageWidth: 640, imageHeight: 480, samePlaneConfirmed: confirmed)
    }
    @Test func calibratedRatioReturnsFifteenCentimetres() throws {
        #expect(abs(try width() - 0.15) < 1e-12)
    }
    @Test func scalingImageAndMarkersDoesNotChangeWidth() throws {
        let measured = try CameraWidthCalibration.widthMetres(referenceStart: .init(x: 200, y: 200), referenceEnd: .init(x: 600, y: 200), headStart: .init(x: 200, y: 480), headEnd: .init(x: 800, y: 480), referenceMetres: 0.1, imageWidth: 1280, imageHeight: 960, samePlaneConfirmed: true)
        #expect(abs(measured - (try width())) < 1e-12)
    }
    @Test func rejectsMissingCalibrationAndPerspectiveConsent() {
        #expect(throws: CameraWidthCalibration.Failure.invalidReference) { try width(reference: .nan) }
        #expect(throws: CameraWidthCalibration.Failure.planeNotConfirmed) { try width(confirmed: false) }
        #expect(throws: CameraWidthCalibration.Failure.invalidReference) { try width(reference: 0) }
    }
    @Test func rejectsBadMarkersAndImplausibleWidths() {
        #expect(throws: CameraWidthCalibration.Failure.markersOutsideImage) { try width(headEnd: .init(x: 900, y: 240)) }
        #expect(throws: CameraWidthCalibration.Failure.markersTooClose) { try width(headEnd: .init(x: 110, y: 240)) }
        #expect(throws: CameraWidthCalibration.Failure.unalignedMarkers) { try width(headEnd: .init(x: 400, y: 340)) }
        #expect(throws: CameraWidthCalibration.Failure.implausibleWidth) { try width(reference: 0.2) }
    }
}
