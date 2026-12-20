#include "core/cg_runtime.h"
#include "core/signal.h"
// Not used here. Generated orderings are compiled from these headers, so
// including them makes every one a build dependency of the executable:
// editing any of them relinks it. check_sources_current() relies on that.
#include "gen/cg_chips.h"

#include <algorithm>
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

// Link timestamp of the running executable. Compiled orderings have chip
// logic inlined into them, so they are only valid for the build that made
// them; a rebuilt executable gets a fresh cache.
uint32_t exe_build_stamp() {
    auto* base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    return nt->FileHeader.TimeDateStamp;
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
// since the executable was built, the two disagree -- silently. So after
// every compile, take the exact list of files the compiler read
// (cl /sourceDependencies) and stop if any is newer than the executable.
void check_sources_current(const fs::path& deps_json, const fs::path& dll) {
    std::ifstream in(deps_json, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string j = ss.str();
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
    std::error_code ec;
    if (files.empty()) {
        fs::remove(dll, ec);
        fatal("no include list in " + native(deps_json) +
              "; cannot tell whether the sources match this executable");
    }

    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const auto built = fs::last_write_time(exe, ec);
    std::string stale;
    int count = 0;
    for (auto& f : files) {
        const auto t = fs::last_write_time(f, ec);
        if (ec || t <= built) continue;
        if (++count <= 8) stale += "\n  " + f;
    }
    if (count) {
        fs::remove(dll, ec);
        fatal(fmt::format("{} source file(s) were edited after this executable was built, so "
                          "compiled orderings would not match it. Rebuild, then run again.{}",
                          count, stale));
    }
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
    uint64_t sig = fnv(14695981039346656037ull, "cg-v3:" + std::to_string(exe_build_stamp()));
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

    // Drop caches left by other builds or boards, and DLL copies left by
    // earlier runs (a copy still loaded by a live process just stays).
    for (auto& e : fs::directory_iterator(root, ec))
        if (e.path() != dir_) fs::remove_all(e.path(), ec);
    int newest = -1;
    for (auto& e : fs::directory_iterator(dir_, ec)) {
        const std::string name = e.path().filename().string();
        if (name.rfind("run_", 0) == 0) { fs::remove(e.path(), ec); continue; }
        int n = -1;
        if (std::sscanf(name.c_str(), "cg_%d.dll", &n) == 1 && e.path().extension() == ".dll")
            newest = (std::max)(newest, n);
    }
    next_ordinal_ = newest + 1;

    if (newest >= 0) {
        const fs::path stem = dir_ / ("cg_" + std::to_string(newest));
        Known known;
        std::ifstream in(stem.string() + ".txt");
        for (std::string line; std::getline(in, line);) {
            std::istringstream ls(line);
            uint64_t perm;
            if (!(ls >> perm)) continue;
            std::vector<int> order;
            for (int i; ls >> i;) order.push_back(i);
            known[perm] = std::move(order);
        }
        table_ = load(stem.string() + ".dll");
        known_ = std::move(known);
        spdlog::info("[CG] {} compiled permutations loaded from cache", table_->perms.size());
    }
    if (!table_) spdlog::info("[CG] nothing compiled yet for this build; compiling as the machine runs");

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
        for (auto& [perm, order] : batch) known_[perm] = std::move(order);
        pending_.store(compile(known_), std::memory_order_release);
    }
}

// One translation unit: every known permutation as a straight-line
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
    for (int i = 0; i < n; ++i) {
        const Comp& c = comps_[i];
        f << "// " << c.name << "\n";
        if (!c.is_pins) {
            f << "__forceinline void c" << i << "(void* f) { D[" << i << "](O[" << i << "], f); }\n";
            continue;
        }
        f << "using T" << i << " = " << c.type << ";\n"
          << "constexpr T" << i << "::Pins P" << i << " = {" << c.pins << "};\n"
          << (c.noinline ? "__declspec(noinline) void c" : "__forceinline void c") << i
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
        for (int idx : order) f << "    c" << idx << "(f);\n";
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
      << "    bench::SignalPool::levels = static_cast<bench::Level*>(levels);\n"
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
        std::ofstream txt(s + ".txt", std::ios::binary);
        for (auto& [perm, order] : perms) {
            txt << perm;
            for (int idx : order) txt << ' ' << idx;
            txt << '\n';
        }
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
    check_sources_current(s + ".deps.json", s + ".dll");
    const Table* t = load(s + ".dll");
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    spdlog::info("[CG] compiled {} permutations in {:.1f} s", perms.size(), secs);
    return t;
}

// Load a compiled DLL and hand it this board's objects. Each load uses a
// private copy of the file, so a second machine built in the same process
// (save-state load) gets its own instance and never shares globals.
const CgRuntime::Table* CgRuntime::load(const fs::path& dll) {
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
    auto t = std::make_unique<Table>();
    t->select = select_fn;
    for (int i = 0; i < count; ++i) t->perms[entries[i].perm] = entries[i];
    tables_.push_back(std::move(t));
    return tables_.back().get();
}

}  // namespace bench
