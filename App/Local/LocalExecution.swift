import Foundation
import WasmRuntimeCore
import WasmWebViewRuntime

struct LocalWorkspace {
    let root: URL

    func access<T>(_ operation: () throws -> T) rethrows -> T {
        let scoped = root.startAccessingSecurityScopedResource()
        defer { if scoped { root.stopAccessingSecurityScopedResource() } }
        return try operation()
    }

    func file(_ path: String, directory: Bool = false) throws -> URL {
        let base = root.resolvingSymlinksInPath().standardizedFileURL
        if directory && path == "." { return base }
        let parts = path.split(separator: "/", omittingEmptySubsequences: false)
        guard path.utf8.count <= 512, !path.contains("\0"), !parts.isEmpty,
              parts.allSatisfy({ !$0.isEmpty && !$0.hasPrefix(".") && !$0.contains("\\") }) else {
            throw CocoaError(.fileReadNoPermission)
        }
        var url = base
        for part in parts {
            let name = part.lowercased()
            guard !name.hasSuffix(".key"), !name.hasSuffix(".pem"),
                  !name.contains("credential"), !name.contains("secret") else {
                throw CocoaError(.fileReadNoPermission)
            }
            url.appendPathComponent(String(part))
            if (try? url.resourceValues(forKeys: [.isSymbolicLinkKey]).isSymbolicLink) == true {
                throw CocoaError(.fileReadNoPermission)
            }
        }
        guard url.resolvingSymlinksInPath().path.hasPrefix(base.path + "/") else {
            throw CocoaError(.fileReadNoPermission)
        }
        return url
    }

    func read(_ url: URL, limit: Int) throws -> Data {
        guard try url.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true else {
            throw CocoaError(.fileReadNoPermission)
        }
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        var bytes = Data()
        while bytes.count <= limit {
            guard let chunk = try handle.read(upToCount: limit + 1 - bytes.count), !chunk.isEmpty else { return bytes }
            bytes.append(chunk)
        }
        throw CocoaError(.fileReadTooLarge)
    }
}

private final class LocalOutput: @unchecked Sendable {
    private let lock = NSLock()
    private var bytes = Data()
    func append(_ data: Data) {
        lock.lock()
        defer { lock.unlock() }
        bytes.append(contentsOf: data.prefix(max(0, 16_384 - bytes.count)))
    }
    var text: String {
        lock.lock()
        defer { lock.unlock() }
        return String(decoding: bytes, as: UTF8.self)
    }
}

@MainActor
final class LocalExecution {
    let host = WasmWebViewHost()
    private var executable: Data?

    func clearProgram() { executable = nil }

    private func temporaryFolder() throws -> URL {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: false)
        return directory
    }

    func build(workspace: LocalWorkspace, sources: [String], headers: [String]) async throws -> String {
        executable = nil
        let paths = sources + headers
        guard (1...8).contains(sources.count), paths.count <= 32, Set(paths).count == paths.count,
              sources.allSatisfy({ ["cpp", "cc", "cxx"].contains(URL(fileURLWithPath: $0).pathExtension.lowercased()) }),
              headers.allSatisfy({ ["h", "hpp", "hh"].contains(URL(fileURLWithPath: $0).pathExtension.lowercased()) }) else {
            throw ToolError.message("Select 1–8 C++ files and up to 32 total source and header files.")
        }
        guard let bundle = Bundle.main.resourceURL?.appendingPathComponent("LocalToolchain") else {
            throw ToolError.message("The local C++ toolchain is missing.")
        }
        let root = try temporaryFolder()
        defer { try? FileManager.default.removeItem(at: root) }
        let inputs = root.appendingPathComponent("inputs")
        try workspace.access {
            for path in paths {
                let bytes = try workspace.read(workspace.file(path), limit: 262_144)
                let target = inputs.appendingPathComponent(path)
                try FileManager.default.createDirectory(at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
                try bytes.write(to: target)
            }
        }
        let mount = WasmMount(guestPath: "/sysroot", hostURL: bundle.appendingPathComponent("sysroot"), readOnly: true)
        let llvm = bundle.appendingPathComponent("llvm-box.wasm")
        var objects: [String] = []
        var diagnostics = ""
        for (index, source) in sources.enumerated() {
            try Task.checkCancellation()
            let object = "/module-\(index).o"
            let args = ["-cc1", "-triple", "wasm32-unknown-wasi", "-emit-obj", "-disable-free",
                        "-isysroot", "/sysroot", "-internal-isystem", "/sysroot/include/wasm32-wasip1/c++/v1",
                        "-internal-isystem", "/sysroot/include", "-internal-isystem", "/sysroot/include/wasm32-wasip1",
                        "-internal-isystem", "/sysroot/lib/clang/19/include",
                        "-std=c++17", "-x", "c++", "-I", "/inputs", "-D_WASI_EMULATED_PROCESS_CLOCKS",
                        "-o", object, "/inputs/" + source]
            let (code, output) = try await stage(llvm, "clang++", args, root, [mount])
            diagnostics += output
            guard code == 0 else { return "Clang exit \(code)\n\(diagnostics)" }
            objects.append(object)
        }
        let arguments = ["-flavor", "wasm", "-z", "stack-size=1048576", "--max-memory=67108864",
                         "-L/sysroot/lib/wasm32-wasip1", "-L/sysroot/lib/clang/19/lib/wasm32-unknown-wasip1",
                         "/sysroot/lib/wasm32-wasip1/crt1.o"] + objects +
                        ["-lc++", "-lc++abi", "-lc", "-lclang_rt.builtins", "-lwasi-emulated-process-clocks", "-o", "/program.wasm"]
        let (code, output) = try await stage(llvm, "wasm-ld", arguments, root, [mount])
        guard code == 0 else { return "LLD exit \(code)\n\(diagnostics)\(output)" }
        try Task.checkCancellation()
        let module = try workspace.read(root.appendingPathComponent("program.wasm"), limit: 8_388_608)
        guard module.starts(with: [0, 97, 115, 109]) else { throw ToolError.message("Invalid linker output.") }
        executable = module
        return "Built a WASI program (\(module.count) bytes).\n\(diagnostics)\(output)"
    }

    func run() async throws -> String {
        guard let executable else { throw ToolError.message("Build the program first.") }
        let process = try temporaryFolder()
        defer { try? FileManager.default.removeItem(at: process) }
        let module = process.appendingPathComponent("program.wasm")
        let root = process.appendingPathComponent("work")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: false)
        try executable.write(to: module)
        let (code, output) = try await stage(module, "program", [], root, [])
        return "Exit \(code)\n\(output)"
    }

    private func stage(_ module: URL, _ name: String, _ args: [String], _ root: URL,
                       _ mounts: [WasmMount]) async throws -> (Int32, String) {
        let out = LocalOutput()
        let input = AsyncStream<UInt8> { $0.finish() }
        let stdio = WasmStdio(onOutput: { out.append($0) }, input: input, onError: { out.append($0) })
        let program = WasmProgram(moduleURL: module, argv0: name, arguments: args, root: root,
                                  mounts: mounts, environment: ["HOME": "/", "TMPDIR": "/"])
        let result = try await withThrowingTaskGroup(of: Int32.self) { group in
            group.addTask { [host] in try await host.run(program, stdio: stdio) }
            group.addTask {
                try await Task.sleep(for: .seconds(60))
                throw ToolError.message("Local command timed out.")
            }
            defer { group.cancelAll() }
            guard let result = try await group.next() else { throw CancellationError() }
            return result
        }
        return (result, out.text)
    }
}

enum ToolError: LocalizedError {
    case message(String)

    var errorDescription: String? {
        switch self { case .message(let text): return text }
    }
}
