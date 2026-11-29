import Compression
import Foundation

enum PluginSourceZIP {
    static func source(in data: Data) throws -> String {
        let invalid = CocoaError(.fileReadCorruptFile)
        let bytes = Array(data)
        func u16(_ i: Int) -> Int {
            Int(bytes[i]) | Int(bytes[i + 1]) << 8
        }
        func u32(_ i: Int) -> Int {
            u16(i) | u16(i + 2) << 16
        }
        guard bytes.count >= 22, bytes.count <= 2_097_152,
              let end = stride(from: bytes.count - 22, through: max(0, bytes.count - 65_557), by: -1)
                .first(where: { u32($0) == 0x06054b50 && $0 + 22 + u16($0 + 20) == bytes.count }),
              u16(end + 4) == 0, u16(end + 6) == 0,
              u16(end + 8) == u16(end + 10), (1...128).contains(u16(end + 10)) else { throw invalid }
        var cursor = u32(end + 16)
        guard cursor <= end, cursor + u32(end + 12) == end else { throw invalid }
        var source: Data?
        for _ in 0..<u16(end + 10) {
            guard cursor + 46 <= end, u32(cursor) == 0x02014b50 else { throw invalid }
            let nameLength = u16(cursor + 28)
            let next = cursor + 46 + nameLength + u16(cursor + 30) + u16(cursor + 32)
            guard next <= end else { throw invalid }
            let entry = cursor
            cursor = next
            let name = String(decoding: bytes[(entry + 46)..<(entry + 46 + nameLength)], as: UTF8.self)
            let path = name.split(separator: "/")
            guard let file = path.last, !name.hasPrefix("/"), !name.contains("\\"),
                  !path.contains(".."), !path.contains("__MACOSX"),
                  ["cpp", "cxx", "cc"].contains((String(file) as NSString).pathExtension.lowercased()) else { continue }
            let local = u32(entry + 42), count = u32(entry + 24), size = u32(entry + 20)
            let method = u16(entry + 10)
            guard source == nil, (1...65_536).contains(count), size > 0, local + 30 <= end,
                  u32(local) == 0x04034b50, u16(entry + 8) & 1 == 0,
                  u16(local + 8) == method else { throw invalid }
            let start = local + 30 + u16(local + 26) + u16(local + 28)
            guard start + size <= end else { throw invalid }
            if method == 0, count == size {
                source = Data(bytes[start..<(start + size)])
            } else if method == 8 {
                var output = [UInt8](repeating: 0, count: count + 1)
                let written = bytes.withUnsafeBufferPointer { input in
                    output.withUnsafeMutableBufferPointer { target in
                        compression_decode_buffer(target.baseAddress!, target.count,
                                                  input.baseAddress! + start, size, nil, COMPRESSION_ZLIB)
                    }
                }
                guard written == count else { throw invalid }
                source = Data(output.prefix(written))
            } else { throw invalid }
            let crc = source?.reduce(UInt32.max) { checksum, byte in
                var value = checksum ^ UInt32(byte)
                for _ in 0..<8 { value = (value >> 1) ^ (value & 1 == 0 ? 0 : 0xEDB88320) }
                return value
            }
            guard crc.map({ ~$0 }) == UInt32(u32(entry + 16)) else { throw invalid }
        }
        guard cursor == end, let source, let text = String(data: source, encoding: .utf8),
              !text.contains("\0") else { throw invalid }
        return text
    }
}
