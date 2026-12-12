import Foundation

public protocol Link: Sendable {
    /// The stream carries reply frames and finishes when the link drops.
    func open() async throws -> AsyncStream<Data>
    func send(_ frame: Data) async throws
    func close() async
}
