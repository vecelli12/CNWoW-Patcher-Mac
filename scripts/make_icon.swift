import Cocoa

let args = CommandLine.arguments
guard args.count >= 2 else {
    fputs("Usage: swift make_icon.swift <output_png_path>\n", stderr)
    exit(1)
}
let outPath = args[1]
let size: CGFloat = 1024

guard let rep = NSBitmapImageRep(
    bitmapDataPlanes: nil,
    pixelsWide: Int(size),
    pixelsHigh: Int(size),
    bitsPerSample: 8,
    samplesPerPixel: 4,
    hasAlpha: true,
    isPlanar: false,
    colorSpaceName: .deviceRGB,
    bytesPerRow: 0,
    bitsPerPixel: 0
) else {
    fputs("Failed to allocate bitmap\n", stderr)
    exit(1)
}

NSGraphicsContext.saveGraphicsState()
NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)

// Clear background
NSColor.clear.setFill()
NSRect(x: 0, y: 0, width: size, height: size).fill()

// macOS-style padded squircle card
let pad: CGFloat = 88
let cardRect = NSRect(x: pad, y: pad, width: size - pad * 2, height: size - pad * 2)
let cardPath = NSBezierPath(roundedRect: cardRect, xRadius: 196, yRadius: 196)

// Deep Blizzard-blue metallic gradient
let bgGrad = NSGradient(colors: [
    NSColor(srgbRed: 0x0B/255.0, green: 0x1D/255.0, blue: 0x3A/255.0, alpha: 1.0),
    NSColor(srgbRed: 0x00/255.0, green: 0x5B/255.0, blue: 0xB5/255.0, alpha: 1.0),
    NSColor(srgbRed: 0x00/255.0, green: 0x74/255.0, blue: 0xE0/255.0, alpha: 1.0)
])!
bgGrad.draw(in: cardPath, angle: 65)

// Subtle warm gold inner border
let borderRect = cardRect.insetBy(dx: 14, dy: 14)
let borderPath = NSBezierPath(roundedRect: borderRect, xRadius: 184, yRadius: 184)
NSColor(srgbRed: 0xF5/255.0, green: 0xC4/255.0, blue: 0x51/255.0, alpha: 0.85).setStroke()
borderPath.lineWidth = 14
borderPath.stroke()

// Center emblem letter "W" + subtle "CN-WOW" tag
let shadow = NSShadow()
shadow.shadowColor = NSColor.black.withAlphaComponent(0.45)
shadow.shadowBlurRadius = 24
shadow.shadowOffset = NSSize(width: 0, height: -10)

let mainAttrs: [NSAttributedString.Key: Any] = [
    .font: NSFont.systemFont(ofSize: 450, weight: .heavy),
    .foregroundColor: NSColor.white,
    .shadow: shadow
]
let mainStr = NSAttributedString(string: "W", attributes: mainAttrs)
let mainSize = mainStr.size()
mainStr.draw(at: NSPoint(
    x: (size - mainSize.width) / 2,
    y: (size - mainSize.height) / 2 + 44
))

let subAttrs: [NSAttributedString.Key: Any] = [
    .font: NSFont.systemFont(ofSize: 96, weight: .bold),
    .foregroundColor: NSColor(srgbRed: 0xFF/255.0, green: 0xD7/255.0, blue: 0x6A/255.0, alpha: 1.0),
    .kern: 14
]
let subStr = NSAttributedString(string: "CN-WOW", attributes: subAttrs)
let subSize = subStr.size()
subStr.draw(at: NSPoint(
    x: (size - subSize.width) / 2,
    y: pad + 92
))

NSGraphicsContext.restoreGraphicsState()

guard let png = rep.representation(using: .png, properties: [:]) else {
    fputs("Failed to encode PNG\n", stderr)
    exit(1)
}
try png.write(to: URL(fileURLWithPath: outPath))
