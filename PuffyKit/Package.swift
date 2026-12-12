// swift-tools-version: 5.10
import PackageDescription

let package = Package(
    name: "PuffyKit",
    platforms: [.iOS(.v17), .macOS(.v14)],
    products: [.library(name: "PuffyKit", targets: ["PuffyKit"])],
    targets: [
        .target(name: "PuffyKit"),
        .testTarget(name: "PuffyKitTests", dependencies: ["PuffyKit"]),
    ]
)
