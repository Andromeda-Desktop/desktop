import CoreGraphics
import Foundation
import ImageIO

guard CommandLine.arguments.count == 3 else { exit(2) }
let action = CommandLine.arguments[1]
let input = CommandLine.arguments[2]

if action == "window" {
    guard let pid = Int(input),
          let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements],
                                               kCGNullWindowID) as? [[String: Any]] else { exit(1) }
    for entry in list {
        guard (entry[kCGWindowOwnerPID as String] as? NSNumber)?.intValue == pid,
              (entry[kCGWindowLayer as String] as? NSNumber)?.intValue == 0,
              let id = (entry[kCGWindowNumber as String] as? NSNumber)?.uint32Value,
              let bounds = entry[kCGWindowBounds as String] as? [String: Any],
              let w = (bounds["Width"] as? NSNumber)?.intValue, w >= 240,
              let h = (bounds["Height"] as? NSNumber)?.intValue, h >= 135 else { continue }
        print(id)
        exit(0)
    }
    exit(1)
}

guard action == "color",
      let source = CGImageSourceCreateWithURL(URL(fileURLWithPath: input) as CFURL, nil),
      let image = CGImageSourceCreateImageAtIndex(source, 0, nil),
      image.width >= 240, image.height >= 135 else { exit(1) }
let w = 64
let h = 36
var rgba = [UInt8](repeating: 0, count: w * h * 4)
var green = 0
var magenta = 0
let ok = rgba.withUnsafeMutableBytes { data -> Bool in
    guard let context = CGContext(data: data.baseAddress, width: w, height: h, bitsPerComponent: 8,
                                  bytesPerRow: w * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                  bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue |
                                              CGBitmapInfo.byteOrder32Big.rawValue) else { return false }
    context.draw(image, in: CGRect(x: 0, y: 0, width: w, height: h))
    for y in 10..<26 {
        for x in 16..<48 {
            let p = (y * w + x) * 4
            let r = Int(data[p]), g = Int(data[p + 1]), b = Int(data[p + 2])
            guard data[p + 3] > 240 else { continue }
            if g > 150 && g > r + 65 && g > b + 60 { green += 1 }
            if r > 140 && b > 145 && r > g + 60 && b > g + 60 { magenta += 1 }
        }
    }
    return true
}
guard ok else { exit(1) }
if green > 220 && magenta < 32 { print("green"); exit(0) }
if magenta > 220 && green < 32 { print("magenta"); exit(0) }
exit(1)
