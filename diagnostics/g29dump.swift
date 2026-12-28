// g29dump: read raw HID input reports from a Logitech G29 (046d:c24f / c260) with IOHIDManager.
// Usage: g29dump [seconds] [--raw]   (read-only: sends nothing to the wheel)
import Foundation
import IOKit.hid

let seconds = Double(CommandLine.arguments.dropFirst().first(where: { Double($0) != nil }) ?? "5") ?? 5
let rawMode = CommandLine.arguments.contains("--raw")
setvbuf(stdout, nil, _IOLBF, 0)

let mgr = IOHIDManagerCreate(kCFAllocatorDefault, IOOptionBits(kIOHIDOptionsTypeNone))
let match: [[String: Any]] = [0xc24f, 0xc260].map {
    [kIOHIDVendorIDKey: 0x046d, kIOHIDProductIDKey: $0, kIOHIDPrimaryUsagePageKey: 1, kIOHIDPrimaryUsageKey: 4]
}
IOHIDManagerSetDeviceMatchingMultiple(mgr, match as CFArray)

var last = [UInt8](repeating: 0, count: 12)
var count = 0
var minv = [Int](repeating: Int.max, count: 4), maxv = [Int](repeating: Int.min, count: 4)
var buf = UnsafeMutablePointer<UInt8>.allocate(capacity: 64)

func decode(_ r: [UInt8]) -> String {
    let bits = UInt32(r[0]) | UInt32(r[1]) << 8 | UInt32(r[2]) << 16 | UInt32(r[3]) << 24
    let hat = Int(bits & 0xf)
    var btn: [Int] = []
    for i in 0..<25 where (bits >> UInt32(4 + i)) & 1 == 1 { btn.append(i + 1) }
    let wheel = Int(r[4]) | Int(r[5]) << 8
    let vals = [wheel, Int(r[6]), Int(r[7]), Int(r[8])]
    for i in 0..<4 { minv[i] = min(minv[i], vals[i]); maxv[i] = max(maxv[i], vals[i]) }
    return String(format: "hat=%d wheel=%5d accel=%3d brake=%3d clutch=%3d v=%02x %02x %02x btn=%@",
                  hat, wheel, r[6], r[7], r[8], r[9], r[10], r[11], btn.description)
}

let cb: IOHIDReportCallback = { _, result, _, _, reportID, report, length in
    let r = Array(UnsafeBufferPointer(start: report, count: length))
    count += 1
    if r.count >= 12 && (r != last || count == 1) {
        if rawMode { print(r.map { String(format: "%02x", $0) }.joined(separator: " ")) }
        print(decode(r))
        last = r
    } else if r.count >= 12 { _ = decode(r) }
}
IOHIDManagerRegisterDeviceMatchingCallback(mgr, { _, _, _, dev in
    let p = IOHIDDeviceGetProperty(dev, kIOHIDProductKey as CFString) as? String ?? "?"
    let pid = IOHIDDeviceGetProperty(dev, kIOHIDProductIDKey as CFString) as? Int ?? 0
    print("ATTACHED: \(p) pid=0x\(String(pid, radix: 16))")
    IOHIDDeviceRegisterInputReportCallback(dev, buf, 64, cb, nil)
}, nil)
IOHIDManagerRegisterDeviceRemovalCallback(mgr, { _, _, _, _ in print("REMOVED") }, nil)
IOHIDManagerScheduleWithRunLoop(mgr, CFRunLoopGetCurrent(), CFRunLoopMode.defaultMode.rawValue)
let rc = IOHIDManagerOpen(mgr, IOOptionBits(kIOHIDOptionsTypeNone))
print("IOHIDManagerOpen rc=0x\(String(UInt32(bitPattern: rc), radix: 16)) (0 = ok)")
CFRunLoopRunInMode(.defaultMode, seconds, false)
print("reports=\(count) rate=\(String(format: "%.0f", Double(count) / seconds)) Hz")
if count > 0 {
    let n = ["wheel", "accel", "brake", "clutch"]
    for i in 0..<4 { print("  \(n[i]): min=\(minv[i]) max=\(maxv[i])") }
}
