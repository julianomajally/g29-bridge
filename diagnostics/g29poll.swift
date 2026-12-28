// g29poll: read the CURRENT value of every HID input element of the G29 (no movement needed, read-only).
import Foundation
import IOKit.hid
let mgr = IOHIDManagerCreate(kCFAllocatorDefault, 0)
IOHIDManagerSetDeviceMatching(mgr, [kIOHIDVendorIDKey: 0x046d, kIOHIDPrimaryUsagePageKey: 1, kIOHIDPrimaryUsageKey: 4] as CFDictionary)
print("open rc=\(IOHIDManagerOpen(mgr, 0))")
guard let devs = IOHIDManagerCopyDevices(mgr) as? Set<IOHIDDevice>, let dev = devs.first else { print("no device"); exit(1) }
let els = IOHIDDeviceCopyMatchingElements(dev, nil, 0) as! [IOHIDElement]
var pressed: [Int] = []
for e in els {
    let t = IOHIDElementGetType(e)
    guard t == kIOHIDElementTypeInput_Misc || t == kIOHIDElementTypeInput_Button || t == kIOHIDElementTypeInput_Axis else { continue }
    var v: Unmanaged<IOHIDValue> = Unmanaged.passUnretained(IOHIDValueCreateWithIntegerValue(nil, e, 0, 0))
    let rc = IOHIDDeviceGetValue(dev, e, &v)
    let page = IOHIDElementGetUsagePage(e), usage = IOHIDElementGetUsage(e)
    let val = rc == 0 ? IOHIDValueGetIntegerValue(v.takeUnretainedValue()) : -999
    if page == 9 { if val != 0 { pressed.append(Int(usage)) }; continue }
    print(String(format: "page=0x%04x usage=0x%02x min=%d max=%d value=%d rc=0x%x", page, usage,
                 IOHIDElementGetLogicalMin(e), IOHIDElementGetLogicalMax(e), val, UInt32(bitPattern: rc)))
}
print("buttons pressed: \(pressed)")
