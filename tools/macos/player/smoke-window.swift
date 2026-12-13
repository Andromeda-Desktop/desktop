import AppKit
import CoreGraphics
import Foundation
import ImageIO
import Vision

guard CommandLine.arguments.count >= 3 else { exit(2) }
let action = CommandLine.arguments[1]
let input = CommandLine.arguments[2]

if action == "key" {
    guard CommandLine.arguments.count == 4, let pid = Int32(input),
          NSRunningApplication(processIdentifier: pid) != nil,
          let key = UInt16(CommandLine.arguments[3]), CGPreflightPostEventAccess(),
          let down = CGEvent(keyboardEventSource: nil, virtualKey: key, keyDown: true),
          let up = CGEvent(keyboardEventSource: nil, virtualKey: key, keyDown: false) else { exit(2) }
    // The popup is an in-process key window; post only to the already verified Player PID.
    down.postToPid(pid)
    Thread.sleep(forTimeInterval: 0.06)
    up.postToPid(pid)
    exit(0)
}

if ["window", "hover", "leave", "at", "click", "drag"].contains(action) {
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
        if ["at", "click", "drag"].contains(action) {
            let dragging = action == "drag"
            guard CommandLine.arguments.count == (dragging ? 8 : 6),
                  UInt32(CommandLine.arguments[3]) == id,
                  let x = Double(CommandLine.arguments[4]), let y = Double(CommandLine.arguments[5]),
                  let originX = (bounds["X"] as? NSNumber)?.doubleValue,
                  let originY = (bounds["Y"] as? NSNumber)?.doubleValue,
                  CGPreflightPostEventAccess() else { exit(2) }
            func point(_ x: Double, _ y: Double) -> CGPoint {
                CGPoint(x: originX + Double(w) * x, y: originY + Double(h) * y)
            }
            func owned(_ p: CGPoint, allowPopup: Bool) -> Bool {
                for candidate in list {
                    // The same normal-window ownership filter used for first hover. Ignore
                    // WindowServer effects and system overlays that never receive these events.
                    guard (candidate[kCGWindowLayer as String] as? NSNumber)?.intValue == 0,
                          let box = candidate[kCGWindowBounds as String] as? [String: NSNumber],
                          let x = box["X"]?.doubleValue, let y = box["Y"]?.doubleValue,
                          let w = box["Width"]?.doubleValue, let h = box["Height"]?.doubleValue,
                          CGRect(x: x, y: y, width: w, height: h).contains(p) else { continue }
                    let same = (candidate[kCGWindowOwnerPID as String] as? NSNumber)?.intValue == pid
                    let main = (candidate[kCGWindowNumber as String] as? NSNumber)?.uint32Value == id
                    return same && (main || allowPopup)
                }
                return false
            }
            func emit(_ type: CGEventType, _ p: CGPoint) {
                guard let e = CGEvent(mouseEventSource: nil, mouseType: type,
                                      mouseCursorPosition: p, mouseButton: .left) else { exit(5) }
                if type == .leftMouseDown || type == .leftMouseUp { e.setIntegerValueField(.mouseEventClickState, value: 1) }
                e.post(tap: .cghidEventTap)
                Thread.sleep(forTimeInterval: 0.06)
            }
            let start = point(x, y)
            guard owned(start, allowPopup: action == "at") else { exit(4) }
            var last = start
            if dragging {
                guard let endX = Double(CommandLine.arguments[6]), let endY = Double(CommandLine.arguments[7]),
                      owned(point(endX, endY), allowPopup: false) else { exit(4) }
                // Check the entire drag segment before posting mouse down.
                for i in 1...6 {
                    let t = Double(i) / 6
                    guard owned(point(x + (endX - x) * t, y + (endY - y) * t), allowPopup: false) else { exit(4) }
                }
                emit(.mouseMoved, start)
                emit(.leftMouseDown, start)
                for i in 1...6 {
                    let t = Double(i) / 6
                    last = point(x + (endX - x) * t, y + (endY - y) * t)
                    emit(.leftMouseDragged, last)
                }
                emit(.leftMouseUp, last)
            } else {
                emit(.mouseMoved, start)
                if action == "click" {
                    emit(.leftMouseDown, start)
                    emit(.leftMouseUp, start)
                }
            }
        } else if action == "leave" {
            guard let box = entry[kCGWindowBounds as String] as? [String: NSNumber],
                  let x = box["X"]?.doubleValue, let y = box["Y"]?.doubleValue,
                  let width = box["Width"]?.doubleValue, let height = box["Height"]?.doubleValue,
                  let pointer = CGEvent(source: nil)?.location else { exit(2) }
            let frame = CGRect(x: x, y: y, width: width, height: height)
            if frame.contains(pointer) {
                let screen = CGDisplayBounds(CGMainDisplayID()).insetBy(dx: 3, dy: 3)
                let points = [CGPoint(x: screen.minX, y: screen.minY), CGPoint(x: screen.maxX, y: screen.maxY)]
                guard CGPreflightPostEventAccess(), let outside = points.first(where: { !frame.contains($0) }),
                      let move = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved,
                                         mouseCursorPosition: outside, mouseButton: .left) else { exit(3) }
                move.post(tap: .cghidEventTap)
                Thread.sleep(forTimeInterval: 0.12)
                guard let updated = CGEvent(source: nil)?.location, !frame.contains(updated) else { exit(4) }
            }
        } else if action == "hover" {
            guard CommandLine.arguments.count == 5, UInt32(CommandLine.arguments[3]) == id,
                  let sequence = Int(CommandLine.arguments[4]),
                  let originX = (bounds["X"] as? NSNumber)?.doubleValue,
                  let originY = (bounds["Y"] as? NSNumber)?.doubleValue else { exit(2) }
            guard CGPreflightPostEventAccess() else {
                FileHandle.standardError.write(Data("macOS denied synthetic pointer input\n".utf8))
                exit(3)
            }
            let point = CGPoint(x: originX + Double(w) * (sequence.isMultiple(of: 2) ? 0.47 : 0.57), y: originY + Double(h) * 0.55)
            // Use the real input path; only move if this Player window is the frontmost window at the point.
            for candidate in list {
                guard let box = candidate[kCGWindowBounds as String] as? [String: NSNumber],
                      let x = box["X"]?.doubleValue, let y = box["Y"]?.doubleValue,
                      let width = box["Width"]?.doubleValue, let height = box["Height"]?.doubleValue,
                      CGRect(x: x, y: y, width: width, height: height).contains(point),
                      (candidate[kCGWindowLayer as String] as? NSNumber)?.intValue == 0 else { continue }
                guard (candidate[kCGWindowNumber as String] as? NSNumber)?.uint32Value == id else { exit(4) }
                break
            }
            guard let move = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved,
                                     mouseCursorPosition: point, mouseButton: .left) else { exit(5) }
            move.post(tap: .cghidEventTap)
            Thread.sleep(forTimeInterval: 0.08)
            if let position = CGEvent(source: nil)?.location {
                print("requested \(point.x),\(point.y); cursor \(position.x),\(position.y)")
            }
        }
        print(id)
        exit(0)
    }
    exit(1)
}

func pixelImage(_ path: String) -> CGImage? {
    guard let source = CGImageSourceCreateWithURL(URL(fileURLWithPath: path) as CFURL, nil) else { return nil }
    return CGImageSourceCreateImageAtIndex(source, 0, nil)
}

func patch(_ image: CGImage, _ relative: CGRect) -> [UInt8]? {
    let size = CGSize(width: image.width, height: image.height)
    let rect = CGRect(x: relative.minX * size.width, y: relative.minY * size.height,
                      width: relative.width * size.width, height: relative.height * size.height).integral
    guard let crop = image.cropping(to: rect) else { return nil }
    let w = 96, h = 28
    var pixels = [UInt8](repeating: 0, count: w * h * 4)
    let ok = pixels.withUnsafeMutableBytes { buffer -> Bool in
        guard let ctx = CGContext(data: buffer.baseAddress, width: w, height: h, bitsPerComponent: 8,
                                  bytesPerRow: w * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                  bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue |
                                              CGBitmapInfo.byteOrder32Big.rawValue) else { return false }
        ctx.draw(crop, in: CGRect(x: 0, y: 0, width: w, height: h))
        return true
    }
    return ok ? pixels : nil
}

if action == "progress" {
    guard CommandLine.arguments.count == 5,
          let expectedFraction = Double(CommandLine.arguments[3]),
          let expectedSeconds = Int(CommandLine.arguments[4]),
          let frame = pixelImage(input),
          let track = patch(frame, CGRect(x: 0.135, y: 0.864, width: 0.729, height: 0.018)) else { exit(1) }
    func white(_ p: Int) -> Bool {
        let channels = (0..<3).map { Int(track[p + $0]) }
        return channels.min()! >= 150 && channels.max()! - channels.min()! <= 55
    }
    // The thumb spans most of this small band; the filled track is only a thin horizontal line.
    let peaks = (2..<94).filter { x in
        (0..<28).filter { white(($0 * 96 + x) * 4) }.count >= 12
    }
    guard !peaks.isEmpty, peaks.count <= 5 else {
        print("Could not isolate seek thumb columns: \(peaks)")
        exit(1)
    }
    let fraction = Double(peaks.reduce(0, +)) / Double(peaks.count * 95)
    let elapsed = CGRect(x: 0.251 * Double(frame.width), y: 0.899 * Double(frame.height),
                         width: 0.042 * Double(frame.width), height: 0.043 * Double(frame.height)).integral
    guard let text = frame.cropping(to: elapsed),
          let scaled = CGContext(data: nil, width: text.width * 6, height: text.height * 6,
                                 bitsPerComponent: 8, bytesPerRow: 0, space: CGColorSpaceCreateDeviceRGB(),
                                 bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else { exit(1) }
    scaled.interpolationQuality = .high
    scaled.draw(text, in: CGRect(x: 0, y: 0, width: scaled.width, height: scaled.height))
    guard let enlarged = scaled.makeImage() else { exit(1) }
    let request = VNRecognizeTextRequest()
    request.recognitionLevel = .accurate
    request.usesLanguageCorrection = false
    do {
        try VNImageRequestHandler(cgImage: enlarged).perform([request])
    } catch { print("Elapsed-time OCR failed: \(error)"); exit(1) }
    let labels = (request.results ?? []).flatMap { $0.topCandidates(2).map(\.string) }
    let clockPattern = try! NSRegularExpression(pattern: "[0-9]+:[0-9]{2}")
    let timestamps = labels.flatMap { label in
        clockPattern.matches(in: label, range: NSRange(label.startIndex..., in: label)).compactMap { match -> Int? in
            guard let range = Range(match.range, in: label) else { return nil }
            let parts = label[range].split(separator: ":").compactMap { Int($0) }
            return parts.count == 2 ? parts[0] * 60 + parts[1] : nil
        }
    }
    print("seek fraction \(fraction) expected \(expectedFraction); elapsed labels \(labels) expected ~\(expectedSeconds)s")
    exit(abs(fraction - expectedFraction) < 0.044 && timestamps.contains { abs($0 - expectedSeconds) <= 1 } ? 0 : 1)
}

if ["controls", "present", "hidden"].contains(action) {
    guard CommandLine.arguments.count == 4, let before = pixelImage(input),
          let after = pixelImage(CommandLine.arguments[3]), before.width == after.width,
          before.height == after.height else { exit(1) }
    let bar = CGRect(x: 0.20, y: 0.78, width: 0.60, height: 0.17)
    let mid = CGRect(x: 0.20, y: 0.38, width: 0.60, height: 0.17)
    func changes(_ rect: CGRect) -> (Int, Int)? {
        guard let a = patch(before, rect), let b = patch(after, rect) else { return nil }
        var changed = 0, light = 0
        for i in stride(from: 0, to: a.count, by: 4) {
            let d = (0..<3).map { abs(Int(a[i + $0]) - Int(b[i + $0])) }.max()!
            if d > 35 {
                changed += 1
                let channels = (0..<3).map { Int(b[i + $0]) }
                if channels.min()! >= 155 && channels.max()! - channels.min()! < 65 { light += 1 }
            }
        }
        return (changed, light)
    }
    // The 720-point capsule in this fixed 960 x 600 test window leaves visible video on either
    // side and above it. A layer larger than its controls must not pass the screenshot check.
    let above = CGRect(x: 0.28, y: 0.755, width: 0.44, height: 0.045)
    let left = CGRect(x: 0.025, y: 0.855, width: 0.06, height: 0.065)
    let right = CGRect(x: 0.915, y: 0.855, width: 0.06, height: 0.065)
    guard let (bottom, glyphs) = changes(bar), let (middle, _) = changes(mid),
          let (upperSpill, _) = changes(above), let (leftSpill, _) = changes(left),
          let (rightSpill, _) = changes(right) else { exit(1) }
    print("bottom changed: \(bottom), new light details: \(glyphs), middle changed: \(middle), spill top/left/right: \(upperSpill)/\(leftSpill)/\(rightSpill)")
    if action == "hidden" { exit(bottom < 100 && middle < 100 ? 0 : 1) }
    // A hover tooltip is allowed outside the capsule on interaction captures, unlike glass spill on first reveal.
    let withinBounds = action == "present" || max(upperSpill, leftSpill, rightSpill) < 65
    exit(bottom >= 260 && glyphs >= 6 && middle < 100 && withinBounds ? 0 : 1)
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
