// swift-tools-version:5.9
import PackageDescription

// The Mac port. Its own code, start to finish: nothing here is part of the Windows app or changes it.
let package = Package(
  name: "LobbyTapes",
  platforms: [.macOS(.v13)],
  targets: [
    .target(name: "LobbyCore"),                                 // what has to match Windows and the server exactly
    .target(name: "LobbyRecorder", dependencies: ["LobbyCore"]),  // the screen, the sound and the files
    .executableTarget(name: "LobbyTapes", dependencies: ["LobbyCore", "LobbyRecorder"]),
    .testTarget(name: "LobbyTests", dependencies: ["LobbyCore", "LobbyRecorder"]),
  ]
)
