#include "core/cg_runtime.h"
#include "core/signal.h"
// Not used here. Generated orderings are compiled from these headers, so
// including them makes every one a build dependency of the executable:
// editing any of them relinks it. check_sources_current() relies on that.
#include "gen/cg_chips.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <spdlog/spdlog.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace bench {

namespace fs = std::filesystem;

namespace {

uint64_t fnv(uint64_t h, const std::string& s) {
    for (unsigned char ch : s) { h ^= ch; h *= 1099511628211ull; }
    return h;
}

std::string hex(uint64_t v) {
    char buf[20];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

// Contents of a file; empty if it cannot be read.
std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string native(fs::path p) { return p.make_preferred().string(); }

// The compiled DAG is how this build runs. If an ordering cannot be
// compiled or loaded, stop: say why and end the process.
[[noreturn]] void fatal(const std::string& what) {
    spdlog::critical("[CG] FATAL: {}", what);
    spdlog::shutdown();
    std::fprintf(stderr, "[CG] FATAL: %s\n", what.c_str());
    std::fflush(nullptr);
    std::_Exit(3);
}

// A compiled ordering inlines chip logic and reads chip objects that this
// executable laid out. If a header it was compiled from has been edited
// since the executable was built, the two disagree -- silently. So stop
// if any of the given files is newer than the executable.
void require_not_newer_than_exe(const std::vector<std::string>& files) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::error_code ec;
    const auto built = fs::last_write_time(exe, ec);
    std::string stale;
    int count = 0;
    for (auto& f : files) {
        const auto t = fs::last_write_time(f, ec);
        if (ec || t <= built) continue;
        if (++count <= 8) stale += "\n  " + f;
    }
    if (count)
        fatal(fmt::format("{} source file(s) were edited after this executable was built, so "
                          "compiled orderings would not match it. Rebuild, then run again.{}",
                          count, stale));
}

// The exact list of files the compiler read for one generated source
// (cl /sourceDependencies).
std::vector<std::string> read_deps(const fs::path& deps_json) {
    const std::string j = slurp(deps_json);
    std::vector<std::string> files;
    size_t p = j.find("\"Includes\"");
    if (p != std::string::npos) p = j.find('[', p);
    if (p != std::string::npos) {
        for (++p; p < j.size() && j[p] != ']'; ++p) {
            if (j[p] != '"') continue;
            std::string f;
            for (++p; p < j.size() && j[p] != '"'; ++p) {
                if (j[p] == '\\' && p + 1 < j.size()) ++p;
                f += j[p];
            }
            files.push_back(f);
        }
    }
    if (files.empty())
        fatal("no include list in " + native(deps_json) +
              "; cannot tell whether the sources match this executable");
    return files;
}

// The cache's manifest: every file the generated code was compiled from,
// with a hash of its contents. The cache is valid for any executable built
// from files with exactly these contents, so a rebuild that leaves the
// chip headers alone (a UI change, say) keeps its compiled orderings.
void write_manifest(const fs::path& manifest, const std::vector<std::string>& files) {
    std::ofstream out(manifest, std::ios::binary);
    for (auto& f : files)
        out << hex(fnv(14695981039346656037ull, slurp(f))) << ' ' << f << '\n';
}

// True when every file in the manifest still has the contents it was
// compiled from. Stops the process if one was edited after this
// executable was built (see require_not_newer_than_exe).
bool manifest_current(const fs::path& manifest) {
    std::ifstream in(manifest, std::ios::binary);
    if (!in) return false;
    std::vector<std::string> files, hashes;
    for (std::string line; std::getline(in, line);) {
        const size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        hashes.push_back(line.substr(0, sp));
        files.push_back(line.substr(sp + 1));
    }
    if (files.empty()) return false;
    require_not_newer_than_exe(files);
    for (size_t i = 0; i < files.size(); ++i)
        if (hex(fnv(14695981039346656037ull, slurp(files[i]))) != hashes[i]) return false;
    return true;
}

// Run a .cmd file hidden, at low priority; returns its exit code.
int run_cmd(const fs::path& cmd_file) {
    std::string cmdline = "cmd.exe /c \"" + native(cmd_file) + "\"";
    STARTUPINFOA si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                        nullptr, nullptr, &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

}  // namespace

CgRuntime::CgRuntime() = default;

CgRuntime::~CgRuntime() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void CgRuntime::start(std::vector<Comp> comps, std::vector<Dir> dirs) {
    comps_ = std::move(comps);
    dirs_ = std::move(dirs);
    // The cache directory is named for the board (every component's type,
    // pins and direction logic) and the compiler options. Whether what is
    // in it still matches the sources is the manifest's job.
    uint64_t sig = fnv(14695981039346656037ull, "cg-v5:" + slurp(CG_RSP));
    for (auto& c : comps_) {
        objs_.push_back(c.obj);
        thunks_.push_back(c.thunk);
        sig = fnv(sig, c.type + (c.is_pins ? "|p|" : "|c|") + c.pins + (c.noinline ? "|n;" : "|i;"));
    }
    for (auto& d : dirs_) {
        dir_fns_.push_back(d.fn);
        dir_ctxs_.push_back(d.ctx);
        sig = fnv(sig, std::to_string(d.comp) + "|" + d.member + "|" + std::to_string(d.weight) + ";");
    }

    const fs::path root = CG_CACHE_DIR;
    dir_ = root / hex(sig);
    std::error_code ec;
    fs::create_directories(dir_, ec);

    // Drop caches left by other boards, and DLL copies left by earlier
    // runs (a copy still loaded by a live process just stays).
    for (auto& e : fs::directory_iterator(root, ec))
        if (e.path() != dir_) fs::remove_all(e.path(), ec);
    std::vector<int> ordinals;
    for (auto& e : fs::directory_iterator(dir_, ec)) {
        const std::string name = e.path().filename().string();
        if (name.rfind("run_", 0) == 0) { fs::remove(e.path(), ec); continue; }
        int n = -1;
        if (std::sscanf(name.c_str(), "cg_%d.dll", &n) == 1 && e.path().extension() == ".dll")
            ordinals.push_back(n);
    }
    std::sort(ordinals.begin(), ordinals.end());

    const auto t0 = std::chrono::steady_clock::now();
    if (ordinals.empty() || !manifest_current(dir_ / "manifest.txt")) {
        // Nothing usable: no DLLs, or they were compiled from sources that
        // have since changed. Empty the directory, manifest included, so
        // the next compile records the sources it really used.
        if (!ordinals.empty())
            spdlog::info("[CG] sources changed since the cached orderings were compiled; cache cleared");
        for (auto& e : fs::directory_iterator(dir_, ec)) fs::remove(e.path(), ec);
        ordinals.clear();
    }
    if (!ordinals.empty()) {
        // Each DLL holds the orderings of one compile; later ones win.
        auto t = std::make_unique<Table>();
        for (int n : ordinals) load_into(*t, dir_ / ("cg_" + std::to_string(n) + ".dll"));
        next_ordinal_ = ordinals.back() + 1;
        tables_.push_back(std::move(t));
        table_ = latest_ = tables_.back().get();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        spdlog::info("[CG] {} compiled permutations loaded from cache ({} DLLs, {:.0f} ms)",
                     table_->perms.size(), ordinals.size(), ms);
    }
    if (!table_) spdlog::info("[CG] nothing compiled yet for these sources; compiling as the machine runs");

    thread_ = std::thread([this] { worker(); });
}

void CgRuntime::request(uint64_t perm, std::vector<int> order) {
    {
        std::lock_guard lk(mu_);
        queue_.emplace_back(perm, std::move(order));
    }
    cv_.notify_one();
}

void CgRuntime::worker() {
    for (;;) {
        std::vector<std::pair<uint64_t, std::vector<int>>> batch;
        {
            std::unique_lock lk(mu_);
            cv_.wait(lk, [this] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            // New permutations tend to arrive in bursts (a new kind of bus
            // cycle walks several). Give the burst a moment so it goes to
            // the compiler as one job.
            cv_.wait_for(lk, std::chrono::milliseconds(100), [this] { return stop_; });
            if (stop_) return;
            batch.swap(queue_);
        }
        // Only the new orderings go to the compiler; what is already
        // compiled stays in the DLLs it came from.
        Known fresh;
        for (auto& [perm, order] : batch) fresh[perm] = std::move(order);
        pending_.store(compile(fresh), std::memory_order_release);
    }
}

// One translation unit: each given permutation as a straight-line
// function. Chips that opted in with BENCH_CG_PINS are inlined with their
// pin indices as constexpr data; everything else is called by thunk.
std::string CgRuntime::generate(const Known& perms) const {
    const int n = static_cast<int>(comps_.size());
    std::ostringstream f;
    f << "// GENERATED at runtime by bench::CgRuntime -- do not edit.\n"
      << "#define BENCH_CG_DLL 1\n"
      << "#include \"gen/cg_chips.h\"\n\nnamespace {\n\n"
      << "bench::Component* O[" << n << "];\n"
      << "cg::Thunk D[" << n << "];\n\n"
      // A chip's eval takes (pins) or, if it uses the caller, (pins, caller).
      << "template<class T, class P> __forceinline auto ev(T* o, const P& p, void* f, int)\n"
      << "    -> decltype(o->eval(p, f)) { return o->eval(p, f); }\n"
      << "template<class T, class P> __forceinline void ev(T* o, const P& p, void*, long) { o->eval(p); }\n\n";
    // Each chip's function carries the chip's name (U52-74S00 -> U52_74S00)
    // so a profiler's per-line view of an ordering reads as a chip list.
    // The index is appended only when two chips would share a name.
    std::vector<std::string> fn(n);
    std::map<std::string, int> uses;
    for (int i = 0; i < n; ++i) {
        std::string s;
        for (char ch : comps_[i].name)
            s += (std::isalnum(static_cast<unsigned char>(ch)) ? ch : '_');
        if (s.empty() || std::isdigit(static_cast<unsigned char>(s[0]))) s = "_" + s;
        fn[i] = s;
        ++uses[s];
    }
    for (int i = 0; i < n; ++i)
        if (uses[fn[i]] > 1) fn[i] += "_" + std::to_string(i);
    for (int i = 0; i < n; ++i) {
        const Comp& c = comps_[i];
        f << "// " << c.name << "\n";
        if (!c.is_pins) {
            f << "__forceinline void " << fn[i] << "(void* f) { D[" << i << "](O[" << i << "], f); }\n";
            continue;
        }
        f << "using T" << i << " = " << c.type << ";\n"
          << "constexpr T" << i << "::Pins P" << i << " = {" << c.pins << "};\n"
          << (c.noinline ? "__declspec(noinline) void " : "__forceinline void ") << fn[i]
          << "(void* f) { ev(static_cast<T" << i << "*>(O[" << i << "]), P" << i << ", f, 0); }\n";
    }
    // Permutation selection: each block's direction, in scheduler order.
    const int nd = static_cast<int>(dirs_.size());
    f << "\nusing DirF = bench::Component::BidirDir (*)(void*);\n"
      << "DirF DF[" << (nd ? nd : 1) << "];\n"
      << "void* DC[" << (nd ? nd : 1) << "];\n\n"
      << "uint64_t select() {\n    uint64_t perm = 0;\n";
    for (int k = 0; k < nd; ++k) {
        const Dir& d = dirs_[k];
        f << "    perm += uint64_t(uint8_t(";
        if (!d.member.empty() && comps_[d.comp].is_pins)
            f << "static_cast<T" << d.comp << "*>(O[" << d.comp << "])->" << d.member << "(P" << d.comp << ")";
        else
            f << "DF[" << k << "](DC[" << k << "])";
        f << ") >> 1) * " << d.weight << "ull;\n";
    }
    f << "    return perm;\n}\n\n";
    for (auto& [perm, order] : perms) {
        f << "void perm_" << perm << "(void* f) {\n";
        for (int idx : order) f << "    " << fn[idx] << "(f);\n";
        f << "}\n";
    }
    f << "\nconst cg::Entry table[] = {\n";
    for (auto& [perm, order] : perms)
        f << "    {" << perm << "ull, " << order_hash(order.data(), order.size())
          << "ull, perm_" << perm << "},\n";
    f << "};\n\n}  // namespace\n\n"
      << "extern \"C\" __declspec(dllexport) const cg::Entry* cg_table(int* count) {\n"
      << "    *count = " << perms.size() << ";\n    return table;\n}\n\n"
      << "extern \"C\" __declspec(dllexport) uint64_t cg_select() { return select(); }\n\n"
      << "extern \"C\" __declspec(dllexport) void cg_init(bench::Component* const* comps,\n"
      << "        const cg::Thunk* thunks, void* levels, void* const* dir_fns, void* const* dir_ctxs) {\n"
      << "    (void)levels;  // the pool is at a fixed address (core/signal.h)\n"
      << "    for (int i = 0; i < " << n << "; ++i) { O[i] = comps[i]; D[i] = thunks[i]; }\n"
      << "    for (int i = 0; i < " << nd << "; ++i) { DF[i] = reinterpret_cast<DirF>(dir_fns[i]); DC[i] = dir_ctxs[i]; }\n"
      << "}\n";
    return f.str();
}

const CgRuntime::Table* CgRuntime::compile(const Known& perms) {
    const auto t0 = std::chrono::steady_clock::now();
    const fs::path stem = dir_ / ("cg_" + std::to_string(next_ordinal_++));
    const std::string s = native(stem);
    {
        std::ofstream(s + ".cpp", std::ios::binary) << generate(perms);
        std::ofstream cmd(s + ".cmd", std::ios::binary);
        cmd << "@echo off\r\n"
            << "call \"" << native(CG_VCVARS) << "\" >nul 2>&1\r\n"
            << "cl @\"" << native(CG_RSP) << "\" \"" << s << ".cpp\" /Fe:\"" << s << ".dll\" /Fo:\"" << s
            << ".obj\" /Zi /Fd:\"" << s << ".vc.pdb\" /sourceDependencies \"" << s << ".deps.json\" /link /NOLOGO /INCREMENTAL:NO /DEBUG /OPT:REF /OPT:ICF"
            << " /PDB:\"" << s << ".pdb\" > \"" << s << ".log\" 2>&1\r\n"
            << "exit /b %errorlevel%\r\n";
    }
    const int rc = run_cmd(s + ".cmd");
    std::error_code ec;
    if (rc != 0 || !fs::exists(s + ".dll", ec)) {
        fs::remove(s + ".dll", ec);
        std::string errors;
        std::ifstream log(s + ".log");
        int shown = 0;
        for (std::string line; shown < 20 && std::getline(log, line);)
            if (line.find("error") != std::string::npos) { errors += "\n  " + line; ++shown; }
        fatal(fmt::format("compiling {} permutations failed (exit {}); full log: {}.log{}",
                          perms.size(), rc, s, errors));
    }
    // The DLL is only kept if it was compiled from the sources this
    // executable was built from. The first compile into an empty cache
    // records what those sources were.
    const std::vector<std::string> deps = read_deps(s + ".deps.json");
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const auto built = fs::last_write_time(exe, ec);
    for (auto& f : deps) {
        const auto ft = fs::last_write_time(f, ec);
        if (!ec && ft > built) { fs::remove(s + ".dll", ec); break; }
    }
    require_not_newer_than_exe(deps);
    if (!fs::exists(dir_ / "manifest.txt", ec)) write_manifest(dir_ / "manifest.txt", deps);

    // New table: everything compiled so far plus this DLL.
    auto t = latest_ ? std::make_unique<Table>(*latest_) : std::make_unique<Table>();
    load_into(*t, s + ".dll");
    tables_.push_back(std::move(t));
    latest_ = tables_.back().get();
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    spdlog::info("[CG] compiled {} permutations in {:.1f} s ({} in all)", perms.size(), secs,
                 latest_->perms.size());
    return latest_;
}

// Load a compiled DLL, hand it this board's objects, and add its
// orderings to `t`. Each load uses a private copy of the file, so a second
// machine built in the same process (save-state load) gets its own
// instance and never shares globals.
void CgRuntime::load_into(Table& t, const fs::path& dll) {
    std::error_code ec;
    const fs::path copy = dir_ / ("run_" + std::to_string(GetCurrentProcessId()) + "_" +
                                  hex(reinterpret_cast<uintptr_t>(this)) + "_" +
                                  std::to_string(load_seq_++) + ".dll");
    fs::copy_file(dll, copy, fs::copy_options::overwrite_existing, ec);
    HMODULE mod = ec ? nullptr : LoadLibraryW(copy.wstring().c_str());
    auto table_fn = mod ? reinterpret_cast<cg::TableFn>(GetProcAddress(mod, "cg_table")) : nullptr;
    auto init_fn = mod ? reinterpret_cast<cg::InitFn>(GetProcAddress(mod, "cg_init")) : nullptr;
    auto select_fn = mod ? reinterpret_cast<cg::SelectFn>(GetProcAddress(mod, "cg_select")) : nullptr;
    if (!table_fn || !init_fn || !select_fn)
        fatal(fmt::format("could not load compiled DLL {} (Win32 error {})", native(dll), GetLastError()));
    init_fn(objs_.data(), thunks_.data(), SignalPool::levels, dir_fns_.data(), dir_ctxs_.data());
    int count = 0;
    const cg::Entry* entries = table_fn(&count);
    // Every DLL carries the same selection function; one is enough.
    if (!t.select) t.select = select_fn;
    for (int i = 0; i < count; ++i) t.perms[entries[i].perm] = entries[i];
}

}  // namespace bench
