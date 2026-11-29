#include "AcceptanceSuite.hpp"
#include <CommonCrypto/CommonDigest.h>

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace codex {
thread_local std::function<void(bool)> compilerQueueHook;
void CompilerQueueTestHook(bool acquired) {
    if (compilerQueueHook) compilerQueueHook(acquired);
}
}

namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using namespace std::chrono_literals;

Bytes Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read " + path.string());
    Bytes bytes(std::istreambuf_iterator<char>{input}, {});
    if (input.bad() || bytes.empty()) throw std::runtime_error("Invalid resource " + path.string());
    return bytes;
}

std::string SHA256(const Bytes& bytes) {
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(bytes.data(), static_cast<CC_LONG>(bytes.size()), digest);
    std::ostringstream hex;
    for (auto byte : digest) hex << std::hex << std::setfill('0') << std::setw(2) << unsigned(byte);
    return hex.str();
}

struct Cancelled {};

struct BuildRoot {
    fs::path path;
    explicit BuildRoot(const fs::path& temporaryDirectory) {
        std::string pattern = (temporaryDirectory / "codex-build-XXXXXX").string();
        const char* created = mkdtemp(pattern.data());
        if (!created) throw std::system_error(errno, std::generic_category(), "mkdtemp");
        path = created;
    }
    ~BuildRoot() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    BuildRoot(const BuildRoot&) = delete;
    BuildRoot& operator=(const BuildRoot&) = delete;
};

bool Success(const codex::RunResult& result) {
    return (result.status == codex::RunStatus::Ok || result.status == codex::RunStatus::Exit)
        && result.exit_code == 0;
}

class Suite {
public:
    Suite(const fs::path& resources, const fs::path& temporaryDirectory,
          codex::CancelToken& cancel, const SuiteProgress& progress)
        : resources_(resources), temporaryDirectory_(temporaryDirectory),
          cancel_(cancel), progress_(progress) {}

    void Run() {
        LoadToolchain();
        auto original = Build("initial", "plugin_status.cpp");
        CheckPlugin(original, false, -1);
        CheckPlugin(original, true, 5);

        auto bug = Build("bug", "plugin_status_bug.cpp");
        CheckPlugin(bug, true, 4);
        auto restored = Build("restored", "plugin_status.cpp");
        CheckPlugin(restored, true, 5);
        Check(SHA256(bug) != SHA256(restored) && SHA256(original) == SHA256(restored),
              "bug and restored hashes differ; original and restored hashes match");

        TestCancellation();

        auto recovery = Build("recovery", "plugin_status.cpp");
        CheckPlugin(recovery, false, -1);
        CheckPlugin(recovery, true, 5);
        Check(SHA256(recovery) == SHA256(restored), "same-process recovery hash");
    }

    Bytes RunAuthored(const std::string& source) {
        Check(!source.empty() && source.size() <= 65536 && source.find('\0') == std::string::npos,
              "source is valid UTF-8 text within 64 KiB");
        LoadToolchain();
        auto artifact = Build("template", "plugin_status.cpp", &source);
        CheckPlugin(artifact, false, -1);
        CheckPlugin(artifact, true, 5);
        CheckInput(artifact, {}, true, 0);
        CheckInput(artifact, Bytes(64, 42), true, 64);
        TestCancellation();
        auto recovered = Build("template.recovery", "plugin_status.cpp", &source);
        CheckPlugin(recovered, true, 5);
        Check(artifact == recovered, "cancel recovery reproduced the tested artifact");
        return recovered;
    }

private:
    const fs::path& resources_;
    const fs::path& temporaryDirectory_;
    codex::CancelToken& cancel_;
    const SuiteProgress& progress_;
    Bytes llvm_;
    Bytes five_;

    void LoadToolchain() {
        Stage("加载工具链");
        llvm_ = Read(resources_ / "llvm.wasm");
        five_ = Read(resources_ / "five.txt");
        Check(five_.size() == 5, "5-byte fixture");
        Check(SHA256(llvm_) == "13acf8710b1f7b0cbf8fba75a455a4b023dd5ab3099736631d38e414216d19f7",
              "llvm.wasm SHA-256");
    }

    void TestCancellation() {
        TestQueue();
        Stage("验证编译取消");
        BuildRoot root(temporaryDirectory_);
        Prepare(root, "plugin_status.cpp");
        auto clang = Clang(root);
        clang.control.cancel_after_ms = 20;
        auto interrupted = codex::RunCompiler(clang);
        Report("clang_cancel", interrupted);
        Check(interrupted.status == codex::RunStatus::Cancelled &&
              interrupted.metrics.entered_interpreter && interrupted.metrics.instructions > 0,
              "Clang cancelled after interpreter entry");

        Stage("验证死循环插件取消");
        auto spin = Read(resources_ / "spin.wasm");
        codex::PluginRequest request;
        request.wasm = &spin;
        request.entry = "spin";
        request.control = {1000000000ULL, 20, &cancel_};
        auto stopped = codex::RunPlugin(request);
        Report("spin_cancel", stopped.run);
        Check(stopped.run.status == codex::RunStatus::Cancelled &&
              stopped.run.metrics.entered_interpreter && stopped.run.metrics.instructions > 0 &&
              stopped.read_count == 0, "non-cooperative spin cancelled after interpreter entry");
    }

    void Poll() {
        if (cancel_.is_requested()) throw Cancelled{};
    }

    void Stage(const std::string& stage) {
        Poll();
        progress_(stage, "");
    }

    void Log(const std::string& line) {
        progress_("", line);
    }

    void Report(const std::string& name, const codex::RunResult& result) {
        Log(name + " " + result.to_json());
        if (!result.stderr_text.empty()) Log(result.stderr_text);
        Poll();
    }

    void Check(bool passed, const std::string& label) {
        Poll();
        if (!passed) throw std::runtime_error(label);
        Log("PASS " + label);
    }

    void Prepare(const BuildRoot& root, const char* source, const std::string* edited = nullptr) {
        fs::create_directory(root.path / "plugin");
        fs::create_directory(root.path / "work");
        const auto path = root.path / "plugin/plugin_status.cpp";
        if (edited) {
            std::ofstream output(path, std::ios::binary);
            output.write(edited->data(), edited->size());
            output.close();
            if (!output) throw std::runtime_error("Cannot write plugin source");
        } else {
            fs::copy_file(resources_ / source, path);
        }
        fs::copy_file(resources_ / "plugin_abi.h", root.path / "plugin/plugin_abi.h");
    }

    codex::CompilerRequest Clang(const BuildRoot& root) {
        return {&llvm_, root.path.string(),
                {"clang", "-cc1", "-triple", "wasm32-unknown-wasip1", "-std=c++17",
                 "-emit-obj", "-o", "/work/plugin_status.o", "/plugin/plugin_status.cpp"},
                {1000000000ULL, 0, &cancel_}};
    }

    Bytes Build(const std::string& label, const char* source, const std::string* edited = nullptr) {
        Stage(label + " · Clang");
        BuildRoot root(temporaryDirectory_);
        Prepare(root, source, edited);
        auto compile = codex::RunCompiler(Clang(root));
        Report(label + ".clang", compile);
        Check(Success(compile), label + " Clang");
        Stage(label + " · LLD");
        codex::CompilerRequest lld{
            &llvm_, root.path.string(),
            {"wasm-ld", "--no-entry", "--allow-undefined", "-o",
             "/work/plugin_status.wasm", "/work/plugin_status.o"},
            {1000000000ULL, 0, &cancel_}
        };
        if (edited) lld.args.insert(lld.args.begin() + 1, "--max-memory=1048576");
        auto link = codex::RunCompiler(lld);
        Report(label + ".lld", link);
        Check(Success(link), label + " LLD");
        const auto output = root.path / "work/plugin_status.wasm";
        if (edited) Check(fs::file_size(output) <= 1048576, "plugin artifact is within 1 MiB");
        auto bytes = Read(output);
        Log(label + " plugin_status.wasm sha256=" + SHA256(bytes));
        return bytes;
    }

    void CheckPlugin(const Bytes& bytes, bool grant, int expected) {
        CheckInput(bytes, five_, grant, expected);
    }

    void CheckInput(const Bytes& bytes, const Bytes& input, bool grant, int expected) {
        Stage(grant ? "测试一次性授权" : "测试默认拒绝");
        codex::PluginRequest request;
        request.wasm = &bytes;
        request.input = input.data();
        request.input_size = input.size();
        request.grant = grant;
        request.control = {10000000ULL, 0, &cancel_};
        auto result = codex::RunPlugin(request);
        Report(grant ? "plugin.grant_once" : "plugin.default_deny", result.run);
        const auto assertion = "expected " + std::to_string(expected == 4 ? 5 : expected)
            + ", got " + std::to_string(result.plugin_status)
            + ", reads=" + std::to_string(result.read_count);
        Log(assertion);
        Check(Success(result.run) && result.plugin_status == expected &&
              result.read_count == (grant ? 1u : 0u), expected == 4
                  ? "seeded mismatch detected" : assertion);
    }

    void TestQueue() {
        Stage("验证排队取消");
        BuildRoot holderRoot(temporaryDirectory_);
        BuildRoot waiterRoot(temporaryDirectory_);
        Prepare(holderRoot, "plugin_status.cpp");
        Prepare(waiterRoot, "plugin_status.cpp");
        auto holder = Clang(holderRoot);
        auto waiter = Clang(waiterRoot);
        codex::CancelToken queueCancel;
        waiter.control.cancel_token = &queueCancel;
        std::promise<void> acquired, release, waiting;
        auto locked = acquired.get_future();
        auto released = release.get_future();
        auto queued = waiting.get_future();

        auto first = std::async(std::launch::async, [&] {
            codex::compilerQueueHook = [&](bool ownsLock) {
                if (ownsLock) {
                    acquired.set_value();
                    released.wait_for(8s);
                }
            };
            return codex::RunCompiler(holder);
        });

        if (locked.wait_for(2s) != std::future_status::ready) {
            release.set_value();
            first.get();
            Check(false, "compiler lock holder did not acquire the lock");
        }

        auto second = std::async(std::launch::async, [&] {
            bool signalled = false;
            codex::compilerQueueHook = [&](bool ownsLock) {
                if (!ownsLock && !signalled) {
                    signalled = true;
                    waiting.set_value();
                }
            };
            return codex::RunCompiler(waiter);
        });
        const bool observedQueue = queued.wait_for(2s) == std::future_status::ready;
        queueCancel.request();
        const bool returnedWhileLocked = second.wait_for(2s) == std::future_status::ready;
        release.set_value();
        auto secondResult = second.get();
        auto firstResult = first.get();
        Report("compiler_queue_cancel", secondResult);
        Report("compiler_queue_holder", firstResult);
        Check(observedQueue && returnedWhileLocked &&
              secondResult.status == codex::RunStatus::Cancelled &&
              !secondResult.metrics.entered_interpreter && secondResult.metrics.load_ms == 0 &&
              secondResult.metrics.instructions == 0, "queued compiler cancelled before module load");
        Check(Success(firstResult), "compiler lock holder completed");
    }
};
}

std::string RunAcceptance(const fs::path& resources, const fs::path& temporaryDirectory,
                          codex::CancelToken& cancel, const SuiteProgress& progress) {
    const auto start = std::chrono::steady_clock::now();
    std::string outcome;
    try {
        Suite(resources, temporaryDirectory, cancel, progress).Run();
        outcome = "PASS";
    } catch (const Cancelled&) {
        outcome = "CANCELLED";
    } catch (const std::exception& error) {
        progress("", std::string("ERROR ") + error.what());
        outcome = "FAIL";
    }
    const double elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    std::ostringstream timing;
    timing << "suite_elapsed_ms=" << std::fixed << std::setprecision(3) << elapsed;
    progress("", timing.str());
    return outcome;
}

std::vector<uint8_t> RunAuthoredPlugin(const std::filesystem::path& resources,
                                       const std::filesystem::path& temporaryDirectory,
                                       const std::string& source, codex::CancelToken& cancel,
                                       const SuiteProgress& progress) {
    try {
        return Suite(resources, temporaryDirectory, cancel, progress).RunAuthored(source);
    } catch (const Cancelled&) {
        progress("已取消", "");
    } catch (const std::exception& error) {
        progress("测试失败", std::string("ERROR ") + error.what());
    }
    return {};
}
