// Prints the macOS thermal state (nominal | fair | serious | critical) and whether Low Power Mode is on.
import Foundation
let s: String
switch ProcessInfo.processInfo.thermalState {
case .nominal: s = "nominal"
case .fair: s = "fair"
case .serious: s = "serious"
case .critical: s = "critical"
@unknown default: s = "unknown"
}
print(s, ProcessInfo.processInfo.isLowPowerModeEnabled ? "lowpower" : "-")
