#include <luisa/backends/ext/dx_config_ext.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <csignal>
#include <exception>
#include <iostream>
#include <luisa/core/clock.h>
#include <luisa/core/logging.h>
#include <luisa/core/stl/filesystem.h>
#include <luisa/vstl/common.h>
#include <luisa/vstl/functional.h>
#include <luisa/vstl/lmdb.hpp>
#include <luisa/vstl/md5.h>
#include <luisa/clangcxx/compiler.h>
#include <luisa/core/fiber.h>
#include <luisa/runtime/context.h>
#include <luisa/core/binary_file_stream.h>
#include <luisa/vstl/v_guid.h>
#include <luisa/vstl/spin_mutex.h>
#include <luisa/vstl/lockfree_array_queue.h>
#ifdef ERROR
#undef ERROR
#endif
#include "preprocessor.h"
#include <reproc++/reproc.hpp>
#include "host_codegen.h"
#include "variant_build.h"
#include "variant_config.h"
#include "variant_util.h"
#include "variant_verify.h"
using namespace luisa;
using namespace luisa::compute;

static bool kTestRuntime = false;

// Crash diagnostics: rbcxx recursively spawns itself as the per-shader
// compiler; when a child dies via std::terminate / abort the parent only sees
// a bare NTSTATUS. Print the child's own command line, current stage and a
// raw module+offset stack so such failures stay diagnosable. Set
// RBCXX_CHILD_DEBUG=1 for per-stage progress logs from every child.
static char const *g_rbcxx_cmdline = nullptr;
static std::atomic<int> g_rbcxx_stage{0};

static bool rbcxx_debug_enabled() {
    static bool enabled = [] {
        char buffer[8]{};
        auto size = GetEnvironmentVariableA("RBCXX_CHILD_DEBUG", buffer, sizeof(buffer));
        return size > 0 && buffer[0] != '0';
    }();
    return enabled;
}

static void rbcxx_debug_stage(int stage, char const *label) {
    g_rbcxx_stage.store(stage);
    if (rbcxx_debug_enabled()) {
        fprintf(stderr, "[rbcxx-dbg pid=%lu] stage=%d %s\n", GetCurrentProcessId(), stage, label);
        fflush(stderr);
    }
}

static void rbcxx_crash_diagnostics(const char *reason) {
    std::string msg = "\n=== rbcxx crash diagnostics: ";
    msg += reason;
    msg += " stage=";
    msg += std::to_string(g_rbcxx_stage.load());
    msg += "\n  cmdline: ";
    msg += g_rbcxx_cmdline ? g_rbcxx_cmdline : "<unknown>";
    msg += "\n";
    // Manual stack capture: luisa::backtrace() initializes dbghelp with
    // invade-process=true which can fail/hang in a crashing process; use raw
    // RtlCaptureStackBackTrace + module enumeration instead.
    void *frames[64]{};
    auto count = CaptureStackBackTrace(0, 64, frames, nullptr);
    HMODULE modules[256]{};
    DWORD needed = 0;
    msg += "  modules:\n";
    if (EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) {
        auto module_count = std::min<DWORD>(needed / sizeof(HMODULE), 256);
        for (DWORD i = 0; i < module_count; ++i) {
            char name[MAX_PATH]{};
            GetModuleFileNameA(modules[i], name, sizeof(name));
            MODULEINFO info{};
            GetModuleInformation(GetCurrentProcess(), modules[i], &info, sizeof(info));
            char line[1024];
            snprintf(line, sizeof(line), "    base=%p size=0x%lx %s\n",
                     info.lpBaseOfDll, info.SizeOfImage, name);
            msg += line;
        }
    }
    msg += "  stack:\n";
    for (USHORT i = 0; i < count; ++i) {
        HMODULE hit = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<char const *>(frames[i]), &hit)) {
            char name[MAX_PATH]{};
            GetModuleFileNameA(hit, name, sizeof(name));
            auto offset = static_cast<char const *>(frames[i]) -
                          reinterpret_cast<char const *>(hit);
            char line[1024];
            snprintf(line, sizeof(line), "    %p (+0x%llx) %s\n",
                     frames[i], static_cast<unsigned long long>(offset), name);
            msg += line;
        } else {
            char line[256];
            snprintf(line, sizeof(line), "    %p (unknown module)\n", frames[i]);
            msg += line;
        }
    }
    fwrite(msg.data(), 1, msg.size(), stderr);
    fflush(stderr);
    std::_Exit(1);
}

string to_lower(string_view value) {
    string value_str{value};
    for (auto &i : value_str) {
        if (i >= 'A' && i <= 'Z') {
            i += 'a' - 'A';
        }
    }
    return value_str;
}

class DefineIter : public vstd::IRange<luisa::string_view> {
    luisa::unordered_set<luisa::string> const *first_map;
    luisa::span<luisa::string_view> const *second_map;
    luisa::unordered_set<luisa::string>::const_iterator first_iter;
    luisa::span<luisa::string_view>::const_iterator second_iter;
    luisa::string_view value;

public:
    vstd::IteRef<IRange> begin() noexcept override {
        first_iter = first_map->begin();
        second_iter = second_map->begin();
        if (first_iter != first_map->end()) {
            value = *first_iter;
        } else if (second_iter != second_map->end()) {
            value = *second_iter;
        }
        return vstd::IteRef<IRange>{this};
    }
    bool operator==(vstd::IteEndTag) const noexcept {
        return first_iter == first_map->end() && second_iter == second_map->end();
    }
    void operator++() noexcept override {
        if (first_iter == first_map->end()) {
            value = *second_iter;
            ++second_iter;
        } else {
            value = *first_iter;
            ++first_iter;
        }
    }
    luisa::string_view operator*() noexcept override {
        return value;
    }
    DefineIter(
        luisa::unordered_set<luisa::string> const &first_map,
        luisa::span<luisa::string_view> const &second_map)
        : first_map(&first_map),
          second_map(&second_map) {
    }
};
int compile(
    luisa::filesystem::path &src_path,
    luisa::filesystem::path &dst_path,
    luisa::filesystem::path &hostgen_path,
    Device *device,
    luisa::unordered_set<luisa::string> const &defines,
    luisa::span<luisa::string_view> extra_defines,
    luisa::vector<std::filesystem::path> const &inc_paths,
    bool use_optimize,
    bool enable_debug_info) {
    if (dst_path.empty()) {
        dst_path = src_path.filename();
        if (dst_path.has_extension() && dst_path.extension() == "bin") {
            dst_path.replace_extension();
            dst_path.replace_extension(luisa::to_string(dst_path.filename()) + string("_out.bin"sv));
        } else {
            dst_path.replace_extension("bin");
        }
    }
    // format_path();
    DefineIter define_iter(defines, extra_defines);
    auto inc_iter = vstd::range_linker{
        vstd::make_ite_range(inc_paths),
        vstd::transform_range{
            [&](auto &&path) { return luisa::to_string(path); }}}
                        .i_range();
    luisa::clangcxx::ShaderReflection refl;
    if (!luisa::clangcxx::Compiler::create_shader(
            ShaderOption{
                .enable_fast_math = use_optimize,
                .enable_debug_info = !use_optimize && enable_debug_info,
                .compile_only = true,
                .name = luisa::to_string(dst_path)},
            device, define_iter, src_path, inc_iter, hostgen_path.empty() ? (luisa::clangcxx::ShaderReflection *)nullptr : &refl)) {
        return 1;
    }
    if (!hostgen_path.empty() && refl.dimension > 0)
        HostCodegen::write_to(refl.kernel_args, refl.dimension, hostgen_path);
    return 0;
}
static int main_impl(int argc, char *argv[]) {
    log_level_warning();
    //////// Properties
    if (argc <= 1) {
        LUISA_ERROR("Empty argument not allowed.");
    }
    std::filesystem::path src_path;
    std::filesystem::path dst_path;
    std::filesystem::path hostgen_path;
    luisa::vector<std::filesystem::path> inc_paths;
    luisa::unordered_set<luisa::string> defines;
    luisa::string backend;
    // Use the current working directory as the Luisa data directory instead of
    // the compiler exe directory. Variant-build children run with a unique
    // per-unit work directory as their CWD, so each child gets a PRIVATE
    // <data>/.cache directory. This matters because the DX backend's
    // adapter-mismatch path iterates and clears <data>/.cache inside a
    // noexcept function (DefaultBinaryIO::clear_shader_cache); when dozens of
    // children shared the exe directory they concurrently created/removed
    // entries (dx_adapterid) in that cache dir, and any throwing filesystem
    // operation there escapes noexcept -> std::terminate -> silent
    // 0xC0000409 crash of the child compiler process.
    Context context{argv[0], std::filesystem::current_path().string()};
    bool use_optimize = true;
    bool enable_debug_info = false;
    {
        bool enable_help = false;
        bool enable_lsp = false;
        bool rebuild = false;
        bool pack_lmdb = false;
        std::filesystem::path pack_path;
        // Variant-driver arguments.
        std::string variant_command;
        bool variant_mode = false;
        std::filesystem::path manifest_arg;
        std::filesystem::path project_root = std::filesystem::current_path();
        std::filesystem::path build_root_arg;
        std::filesystem::path cache_root_arg;
        std::filesystem::path host_out_arg;
        std::filesystem::path shader_root_arg;
        std::filesystem::path plugin_marker_arg;
        std::filesystem::path lsp_out_arg;
        std::filesystem::path compiler_arg;
        bool enable_hostgen = false;
        bool enable_hostgen_only = false;
        bool enable_quiet = false;
        luisa::vector<luisa::string> variant_backends;
        vstd::HashMap<vstd::string, vstd::function<void(vstd::string_view)>> cmds(16);
        auto invalid_arg = []() {
            LUISA_ERROR("Invalid argument, use --help please.");
        };
        cmds.emplace(
            "opt"sv,
            [&](string_view name) {
                auto lower_name = to_lower(name);
                if (lower_name == "on"sv) {
                    use_optimize = true;
                } else if (lower_name == "off"sv) {
                    use_optimize = false;
                } else {
                    invalid_arg();
                }
            });
        cmds.emplace(
            "help"sv,
            [&](string_view name) {
                enable_help = true;
            });
        cmds.emplace(
            "backend"sv,
            [&](string_view name) {
                if (name.empty()) {
                    invalid_arg();
                }
                auto lower_name = to_lower(name);
                backend = lower_name;
                variant_backends.emplace_back(std::move(lower_name));
            });
        cmds.emplace(
            "in"sv,
            [&](string_view name) {
                if (name.empty()) {
                    invalid_arg();
                }
                if (!src_path.empty()) {
                    LUISA_ERROR("Source path set multiple times.");
                }
                src_path = name;
            });
        cmds.emplace(
            "out"sv,
            [&](string_view name) {
                if (name.empty()) {
                    invalid_arg();
                }
                if (!dst_path.empty()) {
                    LUISA_ERROR("Dest path set multiple times.");
                }
                dst_path = name;
                lsp_out_arg = name;
            });
        cmds.emplace(
            "include"sv,
            [&](string_view name) {
                if (name.empty()) {
                    invalid_arg();
                }
                inc_paths.emplace_back(name);
            });
        cmds.emplace(
            "hostgen"sv,
            [&](string_view name) {
                if (name.empty()) {
                    // Flag form used by the variant driver (--hostgen).
                    enable_hostgen = true;
                    return;
                }
                if (!hostgen_path.empty()) {
                    LUISA_ERROR("Hostgen path set multiple times.");
                }
                hostgen_path = name;
            });
        cmds.emplace(
            "D"sv,
            [&](string_view name) {
                if (name.empty()) {
                    invalid_arg();
                }
                defines.emplace(name);
            });
        cmds.emplace(
            "lsp"sv,
            [&](string_view name) {
                enable_lsp = true;
            });
        cmds.emplace(
            "rebuild"sv,
            [&](string_view name) {
                rebuild = true;
            });
        cmds.emplace(
            "pack_path"sv,
            [&](string_view name) {
                pack_path = name;
                pack_lmdb = true;
            });

        cmds.emplace(
            "debug"sv,
            [&](string_view) {
                enable_debug_info = true;
            });

        cmds.emplace(
            "variant"sv,
            [&](string_view name) {
                variant_command = std::string{name};
                variant_mode = true;
            });
        cmds.emplace(
            "manifest"sv,
            [&](string_view name) {
                manifest_arg = std::string{name};
            });
        cmds.emplace(
            "project-root"sv,
            [&](string_view name) {
                project_root = std::string{name};
            });
        cmds.emplace(
            "build-root"sv,
            [&](string_view name) {
                build_root_arg = std::string{name};
            });
        cmds.emplace(
            "cache-root"sv,
            [&](string_view name) {
                cache_root_arg = std::string{name};
            });
        cmds.emplace(
            "host-out"sv,
            [&](string_view name) {
                host_out_arg = std::string{name};
            });
        cmds.emplace(
            "shader-root"sv,
            [&](string_view name) {
                shader_root_arg = std::string{name};
            });
        cmds.emplace(
            "plugin-marker"sv,
            [&](string_view name) {
                plugin_marker_arg = std::string{name};
            });
        cmds.emplace(
            "hostgen-only"sv,
            [&](string_view) {
                enable_hostgen_only = true;
            });
        cmds.emplace(
            "quiet"sv,
            [&](string_view) {
                enable_quiet = true;
            });
        cmds.emplace(
            "compiler"sv,
            [&](string_view name) {
                compiler_arg = std::string{name};
            });
        cmds.emplace(
            "backends"sv,
            [&](string_view name) {
                std::string text{name};
                std::size_t start = 0;
                while (start <= text.size()) {
                    auto comma = text.find(',', start);
                    if (comma == std::string::npos) {
                        auto item = text.substr(start);
                        if (!item.empty()) {
                            variant_backends.emplace_back(item);
                        }
                        break;
                    }
                    auto item = text.substr(start, comma - start);
                    if (!item.empty()) {
                        variant_backends.emplace_back(std::move(item));
                    }
                    start = comma + 1;
                }
            });
        auto cache_path = luisa::filesystem::current_path() / ".cache";
        cmds.emplace(
            "cache_dir"sv,
            [&](string_view sv) {
                cache_path = luisa::filesystem::path{sv} / ".cache";
            });

        // TODO: define
        for (auto i : vstd::ptr_range(argv + 1, argc - 1)) {
            string arg = i;
            string_view kv_pair = arg;
            for (auto i : vstd::range(arg.size())) {
                if (arg[i] == '-')
                    continue;
                else {
                    kv_pair = string_view(arg.data() + i, arg.size() - i);
                    break;
                }
            }
            if (kv_pair.empty() || kv_pair.size() == arg.size()) {
                invalid_arg();
            }
            string_view key = kv_pair;
            string_view value;
            for (auto i : vstd::range(kv_pair.size())) {
                if (kv_pair[i] == '=') {
                    key = string_view(kv_pair.data(), i);
                    value = string_view(kv_pair.data() + i + 1, kv_pair.size() - i - 1);
                    break;
                }
            }
            auto iter = cmds.find(key);
            if (!iter) {
                invalid_arg();
            }
            iter.value()(value);
        }
        if (enable_help) {
            // print help list
            string_view helplist = R"(
Argument format:
    argument should be -ARG=VALUE or --ARG=VALUE, invalid argument will cause fatal error and never been ignored.

Argument list:
    --opt: enable or disable optimize, E.g --opt=on, --opt=off, case ignored.
    --backend: backend name, currently support "dx", "cuda", "metal", case ignored.
    --in: input file or dir, E.g --in=./my_dir/my_shader.cpp
    --out: output file or dir, E.g --out=./my_dir/my_shader.bin
    --include: include file directory, E.g --include=./shader_dir/
    --D: shader predefines, this can be set multiple times, E.g --D=MY_MACRO
    --lsp: enable compile_commands.json generation, E.g --lsp

Shader variant driver (--variant=<command>):
    validate | build | verify | verify-coherence | lsp | backends
    --manifest, --project-root, --build-root, --cache-root, --host-out,
    --shader-root, --plugin-marker, --compiler, repeatable --backend,
    --backends=a,b,c, --hostgen, --hostgen-only, --out, --rebuild, --quiet
)"sv;
            std::cout << helplist << '\n';
            return 0;
        }
        // Variant driver dispatch (--variant=validate|build|verify|verify-coherence|lsp|backends).
        if (variant_mode) {
            rbc_shader::VariantArgs args;
            args.command = variant_command;
            args.project_root = std::filesystem::absolute(project_root);
            args.manifest = manifest_arg.empty()
                                ? args.project_root / "rbc/shader/shader_variants.json"
                                : manifest_arg;
            if (!args.manifest.is_absolute()) {
                args.manifest = args.project_root / args.manifest;
            }
            args.compiler = compiler_arg.empty()
                                ? std::filesystem::absolute(argv[0])
                                : compiler_arg;
            if (!args.compiler.is_absolute()) {
                args.compiler = args.project_root / args.compiler;
            }
            args.build_root = build_root_arg;
            args.cache_root = cache_root_arg;
            args.host_out = host_out_arg;
            args.shader_root = shader_root_arg;
            if (!plugin_marker_arg.empty()) {
                args.plugin_marker = plugin_marker_arg;
            }
            for (auto const &backend_name : variant_backends) {
                args.backends.emplace_back(std::string{backend_name});
            }
            args.out = lsp_out_arg;
            args.hostgen = enable_hostgen;
            args.hostgen_only = enable_hostgen_only;
            args.rebuild = rebuild;
            args.quiet = enable_quiet;
            return rbc_shader::run_variant_command(args);
        }
        luisa::string backend_defines = "__SHADER_BACKEND_";
        for (auto &i : backend) {
            backend_defines.push_back(toupper(i));
        }
        backend_defines.append("=1");
        defines.emplace(std::move(backend_defines));
        if (src_path.empty()) {
            LUISA_ERROR("Input file path not defined.");
        }
        cache_path = cache_path.lexically_normal();
        if (rebuild) {

            if (std::filesystem::exists(cache_path)) {
                std::error_code ec;
                std::filesystem::remove_all(cache_path, ec);
                if (ec) [[unlikely]] {
                    LUISA_ERROR("Try clear cache dir {} failed {}.", luisa::to_string(cache_path), ec.message());
                }
            }
            if (std::filesystem::exists(dst_path)) {
                std::error_code ec;
                std::filesystem::remove_all(dst_path, ec);
                if (ec) [[unlikely]] {
                    LUISA_ERROR("Try clear out dir {} failed {}.", luisa::to_string(dst_path), ec.message());
                }
            }
        }
        if (src_path.is_relative()) {
            src_path = std::filesystem::current_path() / src_path;
        }
        std::error_code code;
        src_path = std::filesystem::canonical(src_path, code);
        if (code.value() != 0) {
            LUISA_ERROR("Invalid source file path {} {}", luisa::to_string(src_path), code.message());
        }
        auto format_path = [&]() {
            for (auto &&i : inc_paths) {
                if (i.is_relative()) {
                    i = std::filesystem::current_path() / i;
                }
                i = std::filesystem::weakly_canonical(i, code);
                if (code.value() != 0) {
                    LUISA_ERROR("Invalid include file path");
                }
            }

            if (dst_path.is_relative()) {
                dst_path = std::filesystem::current_path() / dst_path;
            }
            if (src_path == dst_path) {
                LUISA_ERROR("Source file and dest file path can not be the same.");
            }
            dst_path = std::filesystem::weakly_canonical(dst_path, code);
            if (code.value() != 0) {
                LUISA_ERROR("Invalid dest file path");
            }
        };
        auto ite_dir = [&](auto &&ite_dir, auto const &path, auto &&func) -> void {
            for (auto &i : std::filesystem::directory_iterator(path)) {
                if (i.is_directory()) {
                    auto path_str = luisa::to_string(i.path().filename());
                    if (path_str[0] == '.') {
                        continue;
                    }
                    ite_dir(ite_dir, i.path(), func);
                    continue;
                }
                func(i.path());
            }
        };
        //////// LSP print
        if (enable_lsp) {
            // BindLog bind_log;
            if (!std::filesystem::is_directory(src_path)) {
                LUISA_ERROR("Source path must be a directory.");
            }
            if (dst_path.empty()) {
                dst_path = "compile_commands.json";
            } else if (std::filesystem::exists(dst_path) && !std::filesystem::is_regular_file(dst_path)) {
                LUISA_ERROR("Dest path must be a file.");
            }
            if (inc_paths.empty()) {
                inc_paths.emplace_back(src_path);
            }
            format_path();

            luisa::vector<char> result;
            result.reserve(16384);
            result.emplace_back('[');
            luisa::vector<std::filesystem::path> paths;
            auto func = [&](auto const &file_path_ref) {
                // auto file_path = file_path_ref;
                auto const &ext = file_path_ref.extension();
                if (ext != ".cpp" && ext != ".h" && ext != ".hpp") return;
                paths.emplace_back(file_path_ref);
            };
            ite_dir(ite_dir, src_path, func);
            if (!paths.empty()) {
                luisa::fiber::scheduler thread_pool(std::min<uint>(std::thread::hardware_concurrency(), paths.size()));
                std::mutex mtx;
                luisa::fiber::parallel(paths.size(), [&](size_t i) {
                    auto &file_path = paths[i];
                    if (file_path.is_absolute()) {
                        file_path = std::filesystem::relative(file_path, src_path);
                    }
                    luisa::vector<char> local_result;
                    auto iter = vstd::range_linker{
                        vstd::make_ite_range(defines),
                        vstd::transform_range{[&](auto &&v) { return luisa::string_view{v}; }}}
                                    .i_range();
                    auto inc_iter = vstd::range_linker{
                        vstd::make_ite_range(inc_paths),
                        vstd::transform_range{
                            [&](auto &&path) { return luisa::to_string(path); }}}
                                        .i_range();
                    luisa::clangcxx::Compiler::lsp_compile_commands(
                        iter,
                        src_path,
                        file_path,
                        inc_iter,
                        local_result);
                    local_result.emplace_back(',');
                    size_t idx = [&]() {
                        std::lock_guard lck{mtx};
                        auto sz = result.size();
                        result.push_back_uninitialized(local_result.size());
                        return sz;
                    }();
                    memcpy(result.data() + idx, local_result.data(), local_result.size());
                });
            }
            if (result.size() > 1) {
                result.pop_back();
            }
            result.emplace_back(']');
            auto dst_path_str = luisa::to_string(dst_path);
            auto f = fopen(dst_path_str.c_str(), "wb");
            fwrite(result.data(), result.size(), 1, f);
            fclose(f);
            return 0;
        }
        //////// Compile all
        if (std::filesystem::is_directory(src_path)) {
            // BindLog bind_log;
            luisa::vector<std::pair<luisa::string, int32_t>> failed_paths;
            luisa::spin_mutex failed_paths_mtx;
            if (dst_path.empty()) {
                dst_path = src_path / "out";
            } else if (std::filesystem::exists(dst_path) && !std::filesystem::is_directory(dst_path)) {
                LUISA_ERROR("Dest path must be a directory.");
            }
            luisa::vector<std::filesystem::path> paths;
            auto create_dir = [&](auto &&path) {
                auto const &parent_path = path.parent_path();
                if (!std::filesystem::exists(parent_path))
                    std::filesystem::create_directories(parent_path);
            };
            auto func = [&](auto const &file_path_ref) {
                auto const &ext = file_path_ref.extension();
                if (ext == ".cpp") {
                    paths.emplace_back(file_path_ref);
                }
            };
            ite_dir(ite_dir, src_path, func);
            if (paths.empty()) return 0;
            luisa::fiber::scheduler thread_pool(std::min<uint>(std::thread::hardware_concurrency(), paths.size()));

            format_path();
            log_level_info();
            auto iter = vstd::range_linker{
                vstd::make_ite_range(defines),
                vstd::transform_range{[&](auto &&v) { return luisa::string_view{v}; }}}
                            .i_range();
            auto inc_iter = vstd::range_linker{
                vstd::make_ite_range(inc_paths),
                vstd::transform_range{
                    [&](auto &&path) { return luisa::to_string(path); }}}
                                .i_range();

            Preprocessor processor{
                cache_path / ".lmdb",
                cache_path / ".obj",
                iter,
                inc_iter};
            std::atomic_bool success = true;
            luisa::fiber::parallel(
                paths.size(),
                [&](size_t idx) {
                    auto const &src_file_path = paths[idx];
                    auto file_path = src_file_path;
                    if (file_path.is_absolute()) {
                        file_path = std::filesystem::relative(file_path, src_path);
                    }
                    auto out_path = dst_path / file_path;
                    out_path.replace_extension("bin");
                    if (!processor.require_recompile(src_path, file_path) && (luisa::filesystem::exists(out_path) || backend.empty())) return;
                    luisa::filesystem::path host_path;
                    if (!hostgen_path.empty()) {
                        host_path = hostgen_path / file_path;
                        host_path.replace_extension(".inl");
                        create_dir(host_path);
                    }
                    if (!backend.empty())
                        create_dir(out_path);
                    int result = 0;
                    auto exec_func = [&](luisa::span<luisa::string_view> extra_defines, int time) {
                        luisa::vector<char const *> vec;
                        luisa::vector<luisa::string> vec_datas;
                        auto local_out_path = out_path;
                        auto out_filename = luisa::to_string(local_out_path.replace_extension("").filename());
                        for (auto &i : extra_defines) {
                            if (i.empty()) continue;
                            out_filename += "_";
                            out_filename += i;
                        }
                        local_out_path.replace_filename(out_filename).replace_extension(".bin");
                        vec_datas.emplace_back(argv[0]);
                        vec_datas.emplace_back(luisa::format("-opt={}", use_optimize ? "on"sv : "off"sv));
                        if (enable_debug_info) {
                            vec_datas.emplace_back("-debug"sv);
                        }
                        if (!backend.empty())
                            vec_datas.emplace_back(luisa::format("-backend={}", backend));
                        vec_datas.emplace_back(luisa::format("-in={}", luisa::to_string(src_file_path)));
                        vec_datas.emplace_back(luisa::format("-out={}", luisa::to_string(local_out_path)));
                        if (!host_path.empty()) {
                            vec_datas.emplace_back(luisa::format("-hostgen={}", luisa::to_string(host_path)));
                        }
                        for (auto &i : inc_paths) {
                            vec_datas.emplace_back(luisa::format("-include={}", luisa::to_string(i)));
                        }
                        for (auto &i : defines) {
                            vec_datas.emplace_back(luisa::format("-D={}", i));
                        }
                        luisa::string macro;
                        for (auto &i : extra_defines) {
                            if (i.empty()) continue;
                            vec_datas.emplace_back(luisa::format("-D={}", i));
                            macro += " ";
                            macro += i;
                        }
                        vec.reserve(vec_datas.size() + 1);
                        vstd::push_back_func(vec, vec_datas.size(), [&](size_t i) {
                            return vec_datas[i].c_str();
                        });
                        vec.push_back(nullptr);
                        if (time > 0) {
                            LUISA_WARNING("compiling {} internal error, retrying time {}...", luisa::to_string(file_path.filename()), time);
                        } else
                            LUISA_INFO("compiling {}{}", luisa::to_string(file_path.filename()), macro);
                        reproc::options o;
                        // setup the options
                        o.redirect.in.type = reproc::redirect::default_;
                        o.redirect.err.type = reproc::redirect::default_;
                        o.redirect.out.type = reproc::redirect::default_;

                        reproc::process p;
                        if (auto error = p.start(reproc::arguments{vec.data()}, o)) {
                            LUISA_WARNING("Process start error: {}", error.message());
                            result = 1;
                        } else {
                            auto wait_result = p.wait(1024h /* almost forever */);
                            if (wait_result.first || wait_result.second) {
                                result = wait_result.first;
                            }
                        }
                    };
                    // No variant
                    for (int i = 0; i < 5; ++i) {
                        result = 0;
                        exec_func({}, i);
                        if (result == 0 || result == 1) break;
                    }
                    if (result != 0) {
                        processor.remove_file(luisa::to_string(std::filesystem::weakly_canonical(src_path / file_path)));
                        success = false;
                        failed_paths_mtx.lock();
                        failed_paths.emplace_back(luisa::to_string(std::filesystem::weakly_canonical(src_path / file_path)), result);
                        failed_paths_mtx.unlock();
                    }
                });
            processor.post_process();
            if (pack_lmdb) {
                auto tmp_pack_dir = dst_path / ".pack_shader_tmp";
                {
                    vstd::vector<std::filesystem::directory_entry> dir_entries;
                    for (auto &&i : std::filesystem::recursive_directory_iterator(dst_path)) {
                        dir_entries.emplace_back(std::move(i));
                    }
                    vstd::LMDB tmp_pack_db{tmp_pack_dir};
                    luisa::vector<std::byte> bytes;
                    std::error_code ec;
                    for (auto &i : dir_entries) {
                        bool is_regular = i.is_regular_file(ec);
                        if (ec) [[unlikely]] {
                            LUISA_ERROR("Pack internal error.");
                        }
                        if (!is_regular) {
                            continue;
                        }
                        std::filesystem::path f = i;
                        if (f.is_absolute()) {
                            f = std::filesystem::relative(f, dst_path, ec);
                            if (ec) [[unlikely]] {
                                LUISA_ERROR("Pack internal error.");
                            }
                        }
                        auto path_str = luisa::to_string(f);
#ifdef _WIN32
                        for (auto &i : path_str) {
                            if (i == '\\') i = '/';
                        }
#endif
                        {
                            bytes.clear();
                            BinaryFileStream fs{luisa::to_string(i)};
                            bytes.resize_uninitialized(fs.length());
                            fs.read(bytes);
                        }
                        tmp_pack_db.write(path_str, bytes);
                        // TODO
                    }
                    auto internal_data_dir = context.runtime_directory() / ".data";
                    if (std::filesystem::is_directory(internal_data_dir) && !std::filesystem::is_empty(internal_data_dir)) {
                        {
                            vstd::LMDB internal_lmdb{internal_data_dir};
                            for (auto &i : internal_lmdb) {
                                luisa::string str{reinterpret_cast<char const *>(i.key.data()), i.key.size_bytes() / sizeof(char)};
                                str += "#"sv;
                                tmp_pack_db.write(str, i.value);
                            }
                        }
                    }
                    tmp_pack_db.copy_to(pack_path);
                }
                std::error_code ec;
                std::filesystem::remove_all(tmp_pack_dir, ec);
                if (ec) [[unlikely]] {
                    LUISA_ERROR(
                        "Failed to remove dir '{}': {}.",
                        luisa::to_string(tmp_pack_dir), ec.message());
                }
            }
            if (!success) {
                for (auto &i : failed_paths) {
                    LUISA_WARNING("Failed {} with code {}", i.first, i.second);
                }
            }
            return success ? 0 : -1;
        }
    }
    // luisa::set_custom_logger(clangcxx_log);
    //////// Compile
    // LuisaCompute's headless device skips creating its cache/data
    // directories, but the DX backend's adapter-mismatch path
    // (DefaultBinaryIO::clear_shader_cache) unconditionally constructs a
    // std::filesystem::directory_iterator over the cache dir, which throws
    // filesystem_error when the dir is missing and fast-fails (0xC0000409)
    // across the DLL boundary. Pre-create the dirs so the iterator is valid.
    context.create_data_subdir(".cache");
    context.create_data_subdir(".data");
    DeviceConfig config{
        .headless = true};
    Device device;
    rbcxx_debug_stage(10, "before create_device");
    if (!backend.empty())
        device = context.create_device(backend, &config);
    rbcxx_debug_stage(11, "after create_device");
    auto compile_result = compile(
        src_path,
        dst_path,
        hostgen_path,
        device ? &device : nullptr,
        defines,
        {},
        inc_paths,
        use_optimize,
        enable_debug_info);
    rbcxx_debug_stage(12, "after compile");
    return compile_result;
}


int main(int argc, char *argv[]) {
    {
        static char cmdline[4096]{};
        size_t used = 0;
        for (int i = 0; i < argc && used + 2 < sizeof(cmdline); ++i) {
            auto written = snprintf(cmdline + used, sizeof(cmdline) - used, "%s%s",
                                    i == 0 ? "" : " ", argv[i]);
            if (written < 0) { break; }
            used += static_cast<size_t>(written);
        }
        g_rbcxx_cmdline = cmdline;
    }
    std::set_terminate([]() { rbcxx_crash_diagnostics("std::terminate"); });
    std::signal(SIGABRT, +[](int) { rbcxx_crash_diagnostics("SIGABRT"); });
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS *ep) -> LONG {
        char buf[128];
        snprintf(buf, sizeof(buf), "SEH 0x%08lx at %p",
                 ep ? ep->ExceptionRecord->ExceptionCode : 0ul,
                 ep ? ep->ExceptionRecord->ExceptionAddress : nullptr);
        rbcxx_crash_diagnostics(buf);
        return EXCEPTION_EXECUTE_HANDLER;
    });
    try {
        return main_impl(argc, argv);
    } catch (std::exception const &e) {
        fprintf(stderr, "rbcxx: unhandled exception: %s\n", e.what());
        return 1;
    } catch (...) {
        fprintf(stderr, "rbcxx: unknown unhandled exception\n");
        return 1;
    }
}