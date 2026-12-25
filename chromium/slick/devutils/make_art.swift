// Prepares the shared Slick art for the desktop build: crops each transparent
// illustration to its painted area, scales it, and writes a clean PNG that
// carries no metadata from the source file.
// Usage: swift make_art.swift <Shared Art folder> <output folder>
import Foundation
import CoreGraphics
import ImageIO
import UniformTypeIdentifiers

let args = CommandLine.arguments
guard args.count == 3 else { print("usage: make_art.swift <in> <out>"); exit(1) }
let inDir = URL(fileURLWithPath: args[1]), outDir = URL(fileURLWithPath: args[2])
try! FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

// source file, output file, output size in pixels (square)
let jobs: [(String, String, Int)] = [
  ("private-helmet.png", "private_helmet.png", 360),
  ("empty-downloads.png", "no_downloads.png", 288),
  ("page-error-cone.png", "error_cone_100.png", 72),
  ("page-error-cone.png", "error_cone_200.png", 144),
]

func load(_ url: URL) -> CGImage {
  let src = CGImageSourceCreateWithURL(url as CFURL, nil)!
  return CGImageSourceCreateImageAtIndex(src, 0, nil)!
}

func bitmap(_ w: Int, _ h: Int) -> CGContext {
  CGContext(data: nil, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
}

for (inName, outName, size) in jobs {
  let img = load(inDir.appendingPathComponent(inName))
  let w = img.width, h = img.height
  let ctx = bitmap(w, h)
  ctx.draw(img, in: CGRect(x: 0, y: 0, width: w, height: h))
  let px = ctx.data!.bindMemory(to: UInt8.self, capacity: w * h * 4)
  var minX = w, minY = h, maxX = -1, maxY = -1
  for y in 0..<h { for x in 0..<w where px[(y * w + x) * 4 + 3] > 8 {
    if x < minX { minX = x }; if x > maxX { maxX = x }
    if y < minY { minY = y }; if y > maxY { maxY = y }
  } }
  if maxX < 0 { minX = 0; minY = 0; maxX = w - 1; maxY = h - 1 }
  // Square crop around the painted area with a 4% margin.
  let bw = maxX - minX + 1, bh = maxY - minY + 1
  let side = Int(Double(max(bw, bh)) * 1.08)
  let cx = (minX + maxX) / 2, cy = (minY + maxY) / 2
  let out = bitmap(size, size)
  out.interpolationQuality = .high
  let scale = Double(size) / Double(side)
  // Bitmap memory is top-down; CoreGraphics draws bottom-up.
  let originX = Double(side) / 2 - Double(cx)
  let originY = Double(side) / 2 - Double(h - 1 - cy)
  out.draw(img, in: CGRect(x: originX * scale, y: originY * scale,
                           width: Double(w) * scale, height: Double(h) * scale))
  let dest = CGImageDestinationCreateWithURL(outDir.appendingPathComponent(outName) as CFURL,
                                             UTType.png.identifier as CFString, 1, nil)!
  CGImageDestinationAddImage(dest, out.makeImage()!, nil)
  CGImageDestinationFinalize(dest)
  print("\(outName): \(size)px from \(bw)x\(bh) painted area")
}
