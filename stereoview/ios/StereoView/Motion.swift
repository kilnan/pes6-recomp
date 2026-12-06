// Head pose from Core Motion at 100 Hz, in the protocol's convention (x right, y up, -z forward; yaw 0 at the last
// recentre). The simulator has no gyroscope: there a slow fake head sweep stands in.
import CoreMotion
import Foundation
import simd
import UIKit

final class Motion {
    private let mm = CMMotionManager()
    private let queue = OperationQueue()
    private var recentreYaw: Float?
    private var seq: UInt32 = 0
    private var timer: DispatchSourceTimer?
    /// true when the device top points left (interface landscapeRight), set from the main thread
    var topLeft = true
    private(set) var latest = simd_quatf(ix: 0, iy: 0, iz: 0, r: 1)
    var onPose: ((UInt64, simd_quatf, UInt32) -> Void)?

    func start() {
        queue.maxConcurrentOperationCount = 1
        queue.qualityOfService = .userInteractive
        if mm.isDeviceMotionAvailable {
            mm.deviceMotionUpdateInterval = 0.01
            mm.startDeviceMotionUpdates(using: .xArbitraryZVertical, to: queue) { [weak self] m, _ in
                guard let self, let m else { return }
                let q = m.attitude.quaternion
                self.publish(self.headPose(simd_quatf(ix: Float(q.x), iy: Float(q.y), iz: Float(q.z), r: Float(q.w))))
            }
        } else {
            // simulator / no gyroscope: yaw +-20 degrees and a little pitch, slowly
            let t0 = Date()
            let tm = DispatchSource.makeTimerSource(queue: DispatchQueue(label: "sv.fakepose"))
            tm.schedule(deadline: .now(), repeating: 0.01)
            tm.setEventHandler { [weak self] in
                let t = Float(Date().timeIntervalSince(t0))
                let yaw = 20 * Float.pi / 180 * sin(t * 0.6), pitch = 8 * Float.pi / 180 * sin(t * 0.37)
                self?.publish(simd_quatf(angle: yaw, axis: [0, 1, 0]) * simd_quatf(angle: pitch, axis: [1, 0, 0]))
            }
            tm.resume()
            timer = tm
        }
    }

    func recentre() { recentreYaw = nil }

    private func publish(_ q: simd_quatf) {
        latest = q
        seq &+= 1
        onPose?(svNowUs(), q, seq)
    }

    /// Core Motion's device-to-reference rotation -> head-to-world in our convention, recentred in yaw.
    private func headPose(_ qd: simd_quatf) -> simd_quatf {
        // head axes in device coordinates (screen facing the eyes, landscape)
        let B = topLeft ? simd_float3x3(columns: ([0, -1, 0], [1, 0, 0], [0, 0, 1]))
                        : simd_float3x3(columns: ([0, 1, 0], [-1, 0, 0], [0, 0, 1]))
        // Core Motion reference (Z up) -> world (y up, z towards the viewer): (X, Z, -Y)
        let A = simd_float3x3(rows: [[1, 0, 0], [0, 0, 1], [0, -1, 0]])
        var q = simd_quatf(A * simd_float3x3(qd) * B)
        let f = q.act([0, 0, -1])
        let yaw = atan2(-f.x, -f.z)
        if recentreYaw == nil { recentreYaw = yaw }
        q = simd_quatf(angle: -(recentreYaw ?? 0), axis: [0, 1, 0]) * q
        return q.normalized
    }
}
