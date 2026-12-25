// Generates every Slick logo file from the master icon. Usage: swift make_icons.swift <master.png> <resources dir>
import AppKit
import CoreGraphics

let args = CommandLine.arguments
let master = NSImage(contentsOfFile: args[1])!
let out = URL(fileURLWithPath: args[2])
var rect = CGRect(origin: .zero, size: master.size)
let cg = master.cgImage(forProposedRect: &rect, context: nil, hints: nil)!

func ctx(_ w: Int, _ h: Int) -> CGContext {
  let c = CGContext(data: nil, width: w, height: h, bitsPerComponent: 8, bytesPerRow: 0, space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
  c.interpolationQuality = .high
  return c
}
func save(_ c: CGContext, _ path: String) {
  let url = out.appendingPathComponent(path)
  try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
  let rep = NSBitmapImageRep(cgImage: c.makeImage()!)
  try! rep.representation(using: .png, properties: [:])!.write(to: url)
}

// Bounding box of the artwork (non-transparent pixels) in the master.
func artBounds() -> CGRect {
  let w = cg.width, h = cg.height
  let c = ctx(w, h)
  c.draw(cg, in: CGRect(x: 0, y: 0, width: w, height: h))
  let p = c.data!.bindMemory(to: UInt8.self, capacity: w * h * 4)
  let bpr = c.bytesPerRow
  var minX = w, minY = h, maxX = 0, maxY = 0
  for y in stride(from: 0, to: h, by: 2) { for x in stride(from: 0, to: w, by: 2) where p[y * bpr + x * 4 + 3] > 40 {
    minX = min(minX, x); maxX = max(maxX, x); minY = min(minY, y); maxY = max(maxY, y) } }
  // CG rows are top-down in memory; flip to CG's bottom-left origin.
  return CGRect(x: minX, y: h - 1 - maxY, width: maxX - minX + 1, height: maxY - minY + 1)
}
let art = artBounds()
print("artwork bounds", art, "of", cg.width, cg.height)
let cropped = cg.cropping(to: CGRect(x: art.minX, y: CGFloat(cg.height) - art.maxY, width: art.width, height: art.height))!

// size: canvas; fill: how much of the canvas the artwork covers (Apple's grid is 824/1024).
func icon(_ size: Int, fill: CGFloat) -> CGContext {
  let c = ctx(size, size)
  let s = CGFloat(size) * fill
  let scale = s / max(art.width, art.height)
  let w = art.width * scale, h = art.height * scale
  c.draw(cropped, in: CGRect(x: (CGFloat(size) - w) / 2, y: (CGFloat(size) - h) / 2, width: w, height: h))
  return c
}

// The simple compass mark used where a flat, single-colour logo is needed.
func mark(_ c: CGContext, in r: CGRect, color: CGColor) {
  let u = r.width / 56
  c.saveGState()
  c.translateBy(x: r.minX, y: r.minY)
  c.setStrokeColor(color); c.setFillColor(color)
  c.setLineWidth(4 * u)
  c.strokeEllipse(in: CGRect(x: 6 * u, y: 6 * u, width: 44 * u, height: 44 * u))
  c.move(to: CGPoint(x: 40 * u, y: 40 * u)); c.addLine(to: CGPoint(x: 32 * u, y: 24 * u))
  c.addLine(to: CGPoint(x: 16 * u, y: 16 * u)); c.addLine(to: CGPoint(x: 24 * u, y: 32 * u)); c.closePath(); c.fillPath()
  c.restoreGState()
}

func wordmark(scale: CGFloat, text: NSColor) -> CGContext {
  let w = Int(140 * scale), h = Int(32 * scale)
  let c = ctx(w, h)
  let ic = icon(Int(32 * scale), fill: 1.0).makeImage()!
  c.draw(ic, in: CGRect(x: 0, y: 0, width: 32 * scale, height: 32 * scale))
  let font = NSFont.systemFont(ofSize: 22 * scale, weight: .semibold)
  let str = NSAttributedString(string: "Slick", attributes: [.font: font, .foregroundColor: text, .kern: 0.2 * scale])
  let g = NSGraphicsContext(cgContext: c, flipped: false)
  NSGraphicsContext.saveGraphicsState(); NSGraphicsContext.current = g
  let sz = str.size()
  str.draw(at: CGPoint(x: 40 * scale, y: (CGFloat(h) - sz.height) / 2))
  NSGraphicsContext.restoreGraphicsState()
  return c
}

save(icon(1024, fill: 1.0), "branding/app_icon/raw.png")
save(icon(512, fill: 1.0), "branding/app_icon/file.png")
let dark = NSColor(srgbRed: 0x1C / 255, green: 0x1A / 255, blue: 0x19 / 255, alpha: 1)
let light = NSColor(srgbRed: 0xF3 / 255, green: 0xF4 / 255, blue: 0xF6 / 255, alpha: 1)
save(wordmark(scale: 1, text: dark), "branding/product_logo.png")
save(wordmark(scale: 2, text: dark), "branding/product_logo_200.png")
save(wordmark(scale: 1, text: light), "branding/product_logo_white.png")
save(wordmark(scale: 2, text: light), "branding/product_logo_white_200.png")
let mono = ctx(22, 22)
mark(mono, in: CGRect(x: 0, y: 0, width: 22, height: 22), color: CGColor(gray: 0, alpha: 1))
save(mono, "branding/product_logo_22_mono.png")

// macOS app icon: artwork on Apple's 824/1024 grid.
save(icon(1024, fill: 824.0 / 1024.0), "macos/legacy.png")
save(icon(512, fill: 0.94), "macos/legacy_crop.png")
for s in [16, 32, 64, 128, 256, 512, 1024] {
  save(icon(s, fill: s <= 32 ? 0.94 : 824.0 / 1024.0), "macos/Assets.xcassets/AppIcon.appiconset/appicon_\(s).png")
}
print("done")
