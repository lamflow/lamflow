// swift-tools-version: 5.9
//
// LamFlow Apple SDK (iOS arm64, iOS Simulator arm64, macOS arm64).
//
// Local build & test:
//   ./scripts/build_apple_xcframework.sh --install-package-xcframework
//   swift test --package-path lamflow/apple
//
// For release consumption from GitHub Releases, replace the local path target
// below with:
//   .binaryTarget(
//       name: "CLamFlow",
//       url: "https://github.com/lamflow/lamflow/releases/download/<tag>/CLamFlow-<tag>.xcframework.zip",
//       checksum: "<sha256-from-SHA256SUMS.txt>"
//   )

import PackageDescription

let package = Package(
    name: "LamFlow",
    platforms: [
        .iOS(.v15),
        .macOS(.v13),
    ],
    products: [
        .library(
            name: "LamFlow",
            targets: ["LamFlow"]
        ),
    ],
    targets: [
        .binaryTarget(
            name: "CLamFlow",
            path: "CLamFlow.xcframework"
        ),
        .target(
            name: "LamFlow",
            dependencies: ["CLamFlow"],
            path: "Sources/LamFlow"
        ),
        .testTarget(
            name: "LamFlowTests",
            dependencies: ["LamFlow"],
            path: "Tests/LamFlowTests"
        ),
    ]
)
