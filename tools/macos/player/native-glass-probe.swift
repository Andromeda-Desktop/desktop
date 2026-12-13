import AppKit
import Foundation
import CoreGraphics
import ImageIO
import Metal
import QuartzCore

struct SmokeError: Error, CustomStringConvertible {
    let description: String
    init(_ message: String) { description = message }
}

func fixtureLayer(_ container: NSView) throws -> (CAMetalLayer, any MTLCommandQueue, any MTLRenderPipelineState) {
    guard let device = MTLCreateSystemDefaultDevice(), let queue = device.makeCommandQueue() else {
        throw SmokeError("Metal device unavailable")
    }
    let layer = CAMetalLayer()
    layer.device = device
    layer.pixelFormat = .bgra8Unorm
    layer.framebufferOnly = true
    layer.isOpaque = true
    layer.frame = container.bounds
    layer.drawableSize = container.bounds.size
    container.layer = layer
    container.wantsLayer = true
    let code = """
    #include <metal_stdlib>
    using namespace metal;
    vertex float4 fullscreen(uint id [[vertex_id]]) {
      const float2 corners[3] = {float2(-1,-1),float2(3,-1),float2(-1,3)};
      return float4(corners[id],0,1);
    }
    fragment float4 stripes(float4 p [[position]]) {
      const float pitch = p.x < 400.0 ? 6.0 : 36.0;
      const float g = fmod(floor(p.x / pitch),2.0) == 0.0 ? 0.20 : 0.85;
      return float4(g,g,g,1);
    }
    """
    let library = try device.makeLibrary(source: code, options: nil)
    let descriptor = MTLRenderPipelineDescriptor()
    descriptor.vertexFunction = library.makeFunction(name: "fullscreen")
    descriptor.fragmentFunction = library.makeFunction(name: "stripes")
    descriptor.colorAttachments[0].pixelFormat = .bgra8Unorm
    return (layer, queue, try device.makeRenderPipelineState(descriptor: descriptor))
}

func draw(_ layer: CAMetalLayer, _ queue: any MTLCommandQueue, _ pipeline: any MTLRenderPipelineState) throws {
    guard let drawable = layer.nextDrawable(), let buffer = queue.makeCommandBuffer() else {
        throw SmokeError("The video-style Metal layer did not supply a drawable")
    }
    let pass = MTLRenderPassDescriptor()
    pass.colorAttachments[0].texture = drawable.texture
    pass.colorAttachments[0].loadAction = .clear
    pass.colorAttachments[0].storeAction = .store
    guard let encoder = buffer.makeRenderCommandEncoder(descriptor: pass) else {
        throw SmokeError("Could not encode video-style frame")
    }
    encoder.setRenderPipelineState(pipeline)
    encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
    encoder.endEncoding()
    buffer.present(drawable)
    buffer.commit()
    buffer.waitUntilCompleted()
    guard buffer.status == .completed else { throw SmokeError("Metal frame not completed") }
}

func capture(_ window: NSWindow, to file: URL) throws -> CGImage {
    let p = Process()
    p.executableURL = URL(fileURLWithPath: "/usr/sbin/screencapture")
    p.arguments = ["-x", "-o", "-l", String(window.windowNumber), file.path]
    try p.run()
    p.waitUntilExit()
    guard p.terminationStatus == 0,
          let input = CGImageSourceCreateWithURL(file as CFURL, nil),
          let image = CGImageSourceCreateImageAtIndex(input, 0, nil) else {
        throw SmokeError("Window-only capture unavailable; no permission settings changed")
    }
    return image
}

func contrast(_ image: CGImage, x0: Double, x1: Double, y0: Double, y1: Double) throws -> Double {
    let w = Double(image.width), h = Double(image.height)
    let rect = CGRect(x: x0*w, y: y0*h, width: (x1-x0)*w, height: (y1-y0)*h).integral
    guard let crop = image.cropping(to: rect) else { throw SmokeError("Invalid capture bounds") }
    var pixels = [UInt8](repeating: 0, count: crop.width*crop.height*4)
    let ok = pixels.withUnsafeMutableBytes { (storage: UnsafeMutableRawBufferPointer) -> Bool in
        guard let ctx = CGContext(data: storage.baseAddress, width: crop.width, height: crop.height,
                                  bitsPerComponent: 8, bytesPerRow: 4*crop.width,
                                  space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                  bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue |
                                  CGBitmapInfo.byteOrder32Big.rawValue) else { return false }
        ctx.draw(crop, in: CGRect(x: 0, y: 0, width: crop.width, height: crop.height))
        return true
    }
    guard ok else { throw SmokeError("Could not read sample") }
    let luma = stride(from: 0, to: pixels.count, by: 4).map {
        Double(pixels[$0]) * 0.2126 + Double(pixels[$0+1]) * 0.7152 + Double(pixels[$0+2]) * 0.0722
    }.sorted()
    return luma[luma.count*9/10] - luma[luma.count/10]
}

@MainActor
func runProbe() throws {
    let app = NSApplication.shared
    app.setActivationPolicy(.regular)
    app.finishLaunching()
    let area = NSRect(x: 0, y: 0, width: 800, height: 440)
    let window = NSWindow(contentRect: area, styleMask: [.titled, .closable], backing: .buffered, defer: false)
    window.title = "Andromeda native material probe"
    let root = NSView(frame: area)
    window.contentView = root
    let video = NSView(frame: area)
    root.addSubview(video)
    let (layer, queue, pipeline) = try fixtureLayer(video)
    let glass = NSGlassEffectView(frame: NSRect(x: 160, y: 162, width: 480, height: 100))
    glass.cornerRadius = 18
    glass.style = .regular
    let controls = NSView(frame: glass.bounds)
    let button = NSButton(title: "Play", target: nil, action: nil)
    button.frame = NSRect(x: 210, y: 36, width: 60, height: 28)
    controls.addSubview(button)
    controls.translatesAutoresizingMaskIntoConstraints = false
    glass.contentView = controls
    NSLayoutConstraint.activate([
        controls.widthAnchor.constraint(equalToConstant: 480),
        controls.heightAnchor.constraint(equalToConstant: 100),
    ])
    root.addSubview(glass)
    glass.isHidden = true
    window.center()
    window.makeKeyAndOrderFront(nil)
    root.layoutSubtreeIfNeeded()
    app.activate(ignoringOtherApps: true)
    RunLoop.current.run(until: Date(timeIntervalSinceNow: 0.45))
    try draw(layer, queue, pipeline)
    RunLoop.current.run(until: Date(timeIntervalSinceNow: 0.45))
    let temp = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    try FileManager.default.createDirectory(at: temp, withIntermediateDirectories: false)
    defer { try? FileManager.default.removeItem(at: temp) }
    let before = try capture(window, to: temp.appendingPathComponent("baseline.png"))
    glass.isHidden = false
    RunLoop.current.run(until: Date(timeIntervalSinceNow: 0.55))
    let after = try capture(window, to: temp.appendingPathComponent("native.png"))
    guard before.width == after.width && before.height == after.height else { throw SmokeError("Capture size changed") }

    let fine = (0.25, 0.40)
    let coarse = (0.61, 0.75)
    let beforeFine = try contrast(before, x0: fine.0, x1: fine.1, y0: 0.46, y1: 0.53)
    let afterFine = try contrast(after, x0: fine.0, x1: fine.1, y0: 0.46, y1: 0.53)
    let beforeCoarse = try contrast(before, x0: coarse.0, x1: coarse.1, y0: 0.46, y1: 0.53)
    let afterCoarse = try contrast(after, x0: coarse.0, x1: coarse.1, y0: 0.46, y1: 0.53)
    let beforeOutside = try contrast(before, x0: fine.0, x1: fine.1, y0: 0.23, y1: 0.30)
    let afterOutside = try contrast(after, x0: fine.0, x1: fine.1, y0: 0.23, y1: 0.30)
    print("Window dimensions \(after.width)x\(after.height); NSGlassEffectView regular with embedded NSButton")
    print("Fine detail \(beforeFine) -> \(afterFine); coarse \(beforeCoarse) -> \(afterCoarse); outside \(beforeOutside) -> \(afterOutside)")
    guard min(beforeFine, beforeCoarse, beforeOutside) > 80 else { throw SmokeError("Fixture did not render sharply") }
    guard abs(beforeOutside-afterOutside) <= 12 else { throw SmokeError("Outside region changed") }
    guard afterFine / beforeFine < (afterCoarse / beforeCoarse) * 0.85 else {
        throw SmokeError("Could not distinguish fine-detail suppression from tint alone")
    }
    print("Native glass suppresses fine detail over the CAMetalLayer and leaves outside detail sharp.")
}

@main
struct NativeGlassProbe {
    @MainActor static func main() {
        do { try runProbe() }
        catch {
            FileHandle.standardError.write(Data("Native material probe: \(error)\n".utf8))
            exit(1)
        }
    }
}
