// Loading a shared object our LLD produced (Phase 5, `docs/RECOMP_PLAN.md` "R0", "Risks"), in
// one of three ways, since Android may refuse executable mappings of app-data files:
//   1. `dlopen` of the linked `.so` in app storage, made read-only first,
//   2. `dlopen` from a `memfd` (`android_dlopen_ext` + `ANDROID_DLEXT_USE_LIBRARY_FD` on Android),
//   3. our own ELF loader: segments copied into anonymous memory, `R_*_RELATIVE` relocations,
//      then `mprotect` to read+execute.
// Used by the R0 spikes and the R4 startup runner (`r4_startup.h`).

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#if defined(__ANDROID__)
#include <android/dlext.h>
#endif
#if defined(__linux__)
#include <sys/prctl.h>
#ifndef PR_SET_VMA
#define PR_SET_VMA 0x53564d41
#endif
#ifndef PR_SET_VMA_ANON_NAME
#define PR_SET_VMA_ANON_NAME 0
#endif
#endif

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif

namespace wse::recomp::code_loader_detail {
inline constexpr std::uint32_t kRelocAArch64Relative = 1027;
inline constexpr std::uint32_t kRelocX8664Relative = 8;
inline std::string errno_text() { return std::strerror(errno); }

struct SymMapState {
    std::mutex m;
    std::string path;
    std::size_t objs = 0;
    std::size_t fns = 0;
};

inline SymMapState& sym_map_state() {
    static SymMapState st;
    return st;
}
}  // namespace wse::recomp::code_loader_detail

namespace wse::recomp {

enum class LoadMethod { None, DlopenFile, DlopenMemfd, OwnLoader };

inline const char* method_name(LoadMethod m) {
    switch (m) {
    case LoadMethod::DlopenFile: return "dlopen(read-only file)";
    case LoadMethod::DlopenMemfd: return "dlopen(memfd)";
    case LoadMethod::OwnLoader: return "own ELF loader (anonymous memory)";
    case LoadMethod::None: break;
    }
    return "none";
}

class LoadedCode {
public:
    LoadedCode() = default;
    LoadedCode(const LoadedCode&) = delete;
    LoadedCode& operator=(const LoadedCode&) = delete;
    ~LoadedCode() {
        if (handle_ != nullptr) {
            dlclose(handle_);
        }
        if (map_ != nullptr) {
            munmap(map_, map_size_);
        }
        if (fd_ >= 0) {
            close(fd_);
        }
    }

    // Configures an optional symbol map file (`translated_syms.map`) for offline `simpleperf`
    // symbolization. Calling with a non-empty `path` truncates/initializes the file with the
    // process PID header; each subsequently loaded batch appends its `OBJ` and `FN` records.
    static bool set_sym_map_path(const std::string& path, const std::string& module = {}) {
        auto& st = code_loader_detail::sym_map_state();
        const std::lock_guard<std::mutex> lock(st.m);
        st.path = path;
        st.objs = 0;
        st.fns = 0;
        if (path.empty()) return true;
        FILE* f = std::fopen(path.c_str(), "w");
        if (f == nullptr) {
            st.path.clear();
            return false;
        }
        std::fprintf(f, "# pid=%ld format=wse_translated_syms_v1 module=%s\n",
                     static_cast<long>(getpid()), module.empty() ? "?" : module.c_str());
        const bool had_err = std::ferror(f) != 0;
        const bool closed = std::fclose(f) == 0;
        const bool ok = !had_err && closed;
        if (!ok) {
            st.path.clear();
        }
        return ok;
    }

    static std::pair<std::size_t, std::size_t> sym_map_counts() {
        auto& st = code_loader_detail::sym_map_state();
        const std::lock_guard<std::mutex> lock(st.m);
        return {st.objs, st.fns};
    }

    // Takes over a handle the caller got from `dlopen` (closed with this object).
    void adopt_handle(void* handle) noexcept {
        handle_ = handle;
        method_ = handle != nullptr ? LoadMethod::DlopenFile : LoadMethod::None;
    }

    struct SymInfo {
        std::uintptr_t addr = 0;
        std::size_t size = 0;
    };

    [[nodiscard]] void* sym(const std::string& name) const {
        if (handle_ != nullptr) {
            return dlsym(handle_, name.c_str());
        }
        const auto it = syms_.find(name);
        return it == syms_.end() ? nullptr : reinterpret_cast<void*>(it->second.addr);
    }

    [[nodiscard]] std::size_t sym_size(const std::string& name) const {
        const auto it = syms_.find(name);
        return it == syms_.end() ? 0U : it->second.size;
    }

    [[nodiscard]] std::uintptr_t base_addr(void* probe_sym = nullptr) const noexcept {
        if (map_ != nullptr) {
            return reinterpret_cast<std::uintptr_t>(map_);
        }
        if (probe_sym != nullptr) {
            Dl_info dli{};
            if (dladdr(probe_sym, &dli) != 0 && dli.dli_fbase != nullptr) {
                return reinterpret_cast<std::uintptr_t>(dli.dli_fbase);
            }
        }
        return 0U;
    }

    [[nodiscard]] std::size_t mapped_size() const noexcept { return map_size_; }
    [[nodiscard]] LoadMethod load_method() const noexcept { return method_; }

    bool load_file(const std::string& so_path, std::string* err) {
        last_name_ = basename_of(so_path);
        if (chmod(so_path.c_str(), 0444) != 0) {
            *err = "chmod 0444: " + code_loader_detail::errno_text();
            return false;
        }
        handle_ = dlopen(so_path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle_ == nullptr) {
            const char* e = dlerror();
            *err = e != nullptr ? e : "dlopen failed";
            return false;
        }
        method_ = LoadMethod::DlopenFile;
        return true;
    }

    bool load_memfd(const std::vector<std::uint8_t>& so, const std::string& name, std::string* err) {
        // Remember the batch filename even if `load_memfd` fails and the caller falls back to
        // `load_own` on this same `LoadedCode` instance.
        last_name_ = basename_of(name);
        fd_ = static_cast<int>(syscall(__NR_memfd_create, name.c_str(), MFD_CLOEXEC));
        if (fd_ < 0) {
            *err = "memfd_create: " + code_loader_detail::errno_text();
            return false;
        }
        if (write(fd_, so.data(), so.size()) != static_cast<ssize_t>(so.size())) {
            *err = "memfd write: " + code_loader_detail::errno_text();
            close(fd_);
            fd_ = -1;
            return false;
        }
#if defined(__ANDROID__)
        android_dlextinfo info{};
        info.flags = ANDROID_DLEXT_USE_LIBRARY_FD;
        info.library_fd = fd_;
        handle_ = android_dlopen_ext(name.c_str(), RTLD_NOW | RTLD_LOCAL, &info);
#else
        const std::string path = "/proc/self/fd/" + std::to_string(fd_);
        handle_ = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
        if (handle_ == nullptr) {
            const char* e = dlerror();
            *err = e != nullptr ? e : "dlopen(memfd) failed";
            close(fd_);
            fd_ = -1;
            return false;
        }
        method_ = LoadMethod::DlopenMemfd;
        // dlsym serves lookups here; the symbol table is kept only for the profiling sym map.
        if (sym_map_enabled()) {
            const std::uintptr_t base = base_addr(sym("wse_fn_table"));
            if (base != 0U) {
                map_size_ = compute_elf_span(so);
                parse_elf_dynsym(so, base, syms_);
            }
            append_sym_map_entry();
        }
        return true;
    }

    // Minimal loader for the shared objects our LLD produces: PT_LOAD segments, RELATIVE
    // relocations, `.dynsym` symbols. Anything else (imports, TLS) is refused.
    bool load_own(const std::vector<std::uint8_t>& so, std::string* err, const std::string& vma_name = {}) {
        if (so.size() < sizeof(Elf64_Ehdr)) {
            *err = "ELF too small";
            return false;
        }
        Elf64_Ehdr eh{};
        std::memcpy(&eh, so.data(), sizeof(eh));
        if (std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS64 ||
            eh.e_type != ET_DYN || eh.e_phentsize != sizeof(Elf64_Phdr) ||
            eh.e_phoff + static_cast<std::uint64_t>(eh.e_phnum) * sizeof(Elf64_Phdr) > so.size()) {
            *err = "not a 64-bit ELF shared object";
            return false;
        }
        std::vector<Elf64_Phdr> ph(eh.e_phnum);
        std::memcpy(ph.data(), so.data() + eh.e_phoff, ph.size() * sizeof(Elf64_Phdr));
        const std::uint64_t page = static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
        std::uint64_t hi = 0;
        for (const Elf64_Phdr& p : ph) {
            if (p.p_type == PT_LOAD) {
                hi = std::max<std::uint64_t>(hi, p.p_vaddr + p.p_memsz);
            }
        }
        const std::size_t alloc_size = static_cast<std::size_t>((hi + page - 1) & ~(page - 1));
        void* mapped = mmap(nullptr, alloc_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapped == MAP_FAILED) {
            *err = "mmap: " + code_loader_detail::errno_text();
            return false;
        }
        map_ = mapped;
        map_size_ = alloc_size;

        auto cleanup_on_error = [&]() {
            if (map_ != nullptr) {
                munmap(map_, map_size_);
                map_ = nullptr;
            }
            map_size_ = 0;
            vma_name_.clear();
            syms_.clear();
            method_ = LoadMethod::None;
        };

#if defined(__linux__)
        const std::string effective_vma =
            !vma_name.empty() ? vma_name : (!last_name_.empty() ? ("wse_" + last_name_) : std::string{});
        if (!effective_vma.empty()) {
            // Keep `vma_name_` owned on `this` for the lifetime of `map_`: kernels before 5.17
            // store the userspace pointer passed to `PR_SET_VMA_ANON_NAME` until `munmap`.
            vma_name_ = effective_vma;
            (void)prctl(PR_SET_VMA, static_cast<unsigned long>(PR_SET_VMA_ANON_NAME),
                        reinterpret_cast<unsigned long>(map_), static_cast<unsigned long>(map_size_),
                        reinterpret_cast<unsigned long>(vma_name_.c_str()));
        }
#else
        (void)vma_name;
#endif
        auto* base = static_cast<std::uint8_t*>(map_);
        const Elf64_Phdr* dyn = nullptr;
        for (const Elf64_Phdr& p : ph) {
            if (p.p_type == PT_DYNAMIC) {
                dyn = &p;
            }
            if (p.p_type != PT_LOAD) {
                continue;
            }
            if (p.p_offset + p.p_filesz > so.size()) {
                *err = "segment past end of file";
                cleanup_on_error();
                return false;
            }
            std::memcpy(base + p.p_vaddr, so.data() + p.p_offset, p.p_filesz);
        }
        if (dyn != nullptr) {
            std::uint64_t rela = 0;
            std::uint64_t relasz = 0;
            for (std::uint64_t off = dyn->p_vaddr; off + sizeof(Elf64_Dyn) <= hi; off += sizeof(Elf64_Dyn)) {
                Elf64_Dyn d{};
                std::memcpy(&d, base + off, sizeof(d));
                if (d.d_tag == DT_NULL) {
                    break;
                }
                if (d.d_tag == DT_RELA) {
                    rela = d.d_un.d_ptr;
                } else if (d.d_tag == DT_RELASZ) {
                    relasz = d.d_un.d_val;
                } else if (d.d_tag == DT_NEEDED) {
                    *err = "imports (DT_NEEDED) are not supported";
                    cleanup_on_error();
                    return false;
                }
            }
            for (std::uint64_t r = 0; r + sizeof(Elf64_Rela) <= relasz; r += sizeof(Elf64_Rela)) {
                Elf64_Rela rel{};
                std::memcpy(&rel, base + rela + r, sizeof(rel));
                const auto type = static_cast<std::uint32_t>(ELF64_R_TYPE(rel.r_info));
                if (type != code_loader_detail::kRelocAArch64Relative && type != code_loader_detail::kRelocX8664Relative) {
                    *err = "unsupported relocation type " + std::to_string(type);
                    cleanup_on_error();
                    return false;
                }
                const std::uint64_t v = reinterpret_cast<std::uint64_t>(base) +
                                        static_cast<std::uint64_t>(rel.r_addend);
                std::memcpy(base + rel.r_offset, &v, 8);
            }
        }
        parse_elf_dynsym(so, reinterpret_cast<std::uintptr_t>(base), syms_);
        for (const Elf64_Phdr& p : ph) {
            if (p.p_type != PT_LOAD) {
                continue;
            }
            const std::uint64_t start = p.p_vaddr & ~(page - 1);
            const std::uint64_t end = (p.p_vaddr + p.p_memsz + page - 1) & ~(page - 1);
            int prot = PROT_READ;
            if ((p.p_flags & PF_X) != 0) {
                prot |= PROT_EXEC;
            } else if ((p.p_flags & PF_W) != 0) {
                prot |= PROT_WRITE;
            }
            if (mprotect(base + start, end - start, prot) != 0) {
                *err = std::string("mprotect ") + ((prot & PROT_EXEC) != 0 ? "R+X" : "R/RW") +
                       ": " + code_loader_detail::errno_text();
                cleanup_on_error();
                return false;
            }
            if ((prot & PROT_EXEC) != 0) {
                __builtin___clear_cache(reinterpret_cast<char*>(base + start),
                                        reinterpret_cast<char*>(base + end));
            }
        }
        method_ = LoadMethod::OwnLoader;
        append_sym_map_entry();
        return true;
    }

private:
    static std::string basename_of(const std::string& p) {
        const std::size_t slash = p.find_last_of("/\\");
        return slash == std::string::npos ? p : p.substr(slash + 1U);
    }

    static std::size_t compute_elf_span(const std::vector<std::uint8_t>& so) {
        if (so.size() < sizeof(Elf64_Ehdr)) return 0U;
        Elf64_Ehdr eh{};
        std::memcpy(&eh, so.data(), sizeof(eh));
        if (std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS64 ||
            eh.e_phentsize != sizeof(Elf64_Phdr) ||
            eh.e_phoff + static_cast<std::uint64_t>(eh.e_phnum) * sizeof(Elf64_Phdr) > so.size()) {
            return 0U;
        }
        const std::uint64_t page = static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
        std::uint64_t hi = 0;
        for (std::uint16_t i = 0; i < eh.e_phnum; ++i) {
            Elf64_Phdr p{};
            std::memcpy(&p, so.data() + eh.e_phoff + static_cast<std::uint64_t>(i) * sizeof(Elf64_Phdr), sizeof(p));
            if (p.p_type == PT_LOAD) {
                hi = std::max<std::uint64_t>(hi, p.p_vaddr + p.p_memsz);
            }
        }
        return static_cast<std::size_t>((hi + page - 1) & ~(page - 1));
    }

    static void parse_elf_dynsym(const std::vector<std::uint8_t>& so, std::uintptr_t base,
                                 std::map<std::string, SymInfo>& out) {
        out.clear();
        if (so.size() < sizeof(Elf64_Ehdr)) return;
        Elf64_Ehdr eh{};
        std::memcpy(&eh, so.data(), sizeof(eh));
        if (eh.e_shoff == 0 || eh.e_shentsize != sizeof(Elf64_Shdr) ||
            eh.e_shoff + static_cast<std::uint64_t>(eh.e_shnum) * sizeof(Elf64_Shdr) > so.size()) {
            return;
        }
        std::vector<Elf64_Shdr> sh(eh.e_shnum);
        std::memcpy(sh.data(), so.data() + eh.e_shoff, sh.size() * sizeof(Elf64_Shdr));
        for (const Elf64_Shdr& s : sh) {
            if (s.sh_type != SHT_DYNSYM || s.sh_link >= sh.size()) {
                continue;
            }
            const Elf64_Shdr& str = sh[s.sh_link];
            for (std::uint64_t o = 0; o + sizeof(Elf64_Sym) <= s.sh_size; o += sizeof(Elf64_Sym)) {
                if (s.sh_offset + o + sizeof(Elf64_Sym) > so.size()) {
                    break;
                }
                Elf64_Sym sym{};
                std::memcpy(&sym, so.data() + s.sh_offset + o, sizeof(sym));
                if (sym.st_shndx == SHN_UNDEF || sym.st_name >= str.sh_size ||
                    str.sh_offset + sym.st_name >= so.size()) {
                    continue;
                }
                const char* name = reinterpret_cast<const char*>(so.data() + str.sh_offset + sym.st_name);
                const std::size_t max_len = std::min<std::size_t>(
                    static_cast<std::size_t>(str.sh_size - sym.st_name),
                    so.size() - static_cast<std::size_t>(str.sh_offset + sym.st_name));
                out[std::string(name, strnlen(name, max_len))] = {
                    base + static_cast<std::uintptr_t>(sym.st_value),
                    static_cast<std::size_t>(sym.st_size),
                };
            }
        }
    }

    static bool parse_hex_va(const std::string& s, std::size_t prefix_len, std::uint64_t& va_out) noexcept {
        if (s.size() <= prefix_len) return false;
        char* end = nullptr;
        const unsigned long long v = std::strtoull(s.c_str() + prefix_len, &end, 16);
        if (end == nullptr || *end != '\0') return false;
        va_out = static_cast<std::uint64_t>(v);
        return true;
    }

    static bool sym_map_enabled() {
        auto& st = code_loader_detail::sym_map_state();
        const std::lock_guard<std::mutex> lock(st.m);
        return !st.path.empty();
    }

    void append_sym_map_entry() const {
        auto& st = code_loader_detail::sym_map_state();
        const std::lock_guard<std::mutex> lock(st.m);
        if (st.path.empty()) return;

        const std::uintptr_t base = base_addr(sym("wse_fn_table"));
        const std::size_t msize = map_size_;
        const std::string bname = last_name_.empty() ? std::string("batch") : last_name_;
        const char* mtag = "none";
        if (method_ == LoadMethod::OwnLoader) mtag = "own";
        else if (method_ == LoadMethod::DlopenMemfd) mtag = "memfd";
        else if (method_ == LoadMethod::DlopenFile) mtag = "dlopen";

        struct FnRec {
            std::uintptr_t addr = 0;
            std::size_t size = 0;
            std::uint64_t va = 0;
            const char* abi = "std";
        };
        std::vector<FnRec> fns;
        fns.reserve(syms_.size());
        for (const auto& [name, info] : syms_) {
            std::uint64_t va = 0;
            if (name.rfind("wse_fn_", 0U) == 0U && parse_hex_va(name, 7U, va)) {
                fns.push_back({info.addr, info.size, va, "std"});
            } else if (name.rfind("wse_fast_", 0U) == 0U && parse_hex_va(name, 9U, va)) {
                fns.push_back({info.addr, info.size, va, "fast"});
            }
        }
        std::sort(fns.begin(), fns.end(), [](const FnRec& a, const FnRec& b) { return a.addr < b.addr; });
        const std::uintptr_t obj_end = (base != 0U && msize != 0U) ? (base + msize) : 0U;
        for (std::size_t i = 0; i < fns.size(); ++i) {
            if (fns[i].size != 0U) continue;
            std::size_t j = i + 1U;
            while (j < fns.size() && fns[j].addr <= fns[i].addr) ++j;
            if (j < fns.size()) {
                fns[i].size = static_cast<std::size_t>(fns[j].addr - fns[i].addr);
            } else if (obj_end > fns[i].addr) {
                fns[i].size = static_cast<std::size_t>(obj_end - fns[i].addr);
            } else {
                fns[i].size = 4096U;
            }
        }

        const char* img_tag = "exe";
        if (bname.rfind("lua", 0U) == 0U) {
            img_tag = "lua5164";
        } else if (bname.rfind("exe", 0U) != 0U && !fns.empty() && fns[0].va >= 0x180000000ULL) {
            img_tag = "lua5164";
        }

        FILE* f = std::fopen(st.path.c_str(), "a");
        if (f == nullptr) return;
        std::fprintf(f, "OBJ 0x%llx 0x%zx %s %s %s\n", static_cast<unsigned long long>(base), msize, img_tag,
                     bname.c_str(), mtag);
        for (const auto& fn : fns) {
            std::fprintf(f, "FN 0x%llx 0x%zx 0x%llx %s %s %s ?\n", static_cast<unsigned long long>(fn.addr),
                         fn.size, static_cast<unsigned long long>(fn.va), img_tag, fn.abi, bname.c_str());
        }
        const bool had_err = std::ferror(f) != 0;
        const bool closed = std::fclose(f) == 0;
        if (!had_err && closed) {
            ++st.objs;
            st.fns += fns.size();
        }
    }

    void* handle_ = nullptr;
    void* map_ = nullptr;
    std::size_t map_size_ = 0;
    int fd_ = -1;
    LoadMethod method_ = LoadMethod::None;
    std::string last_name_;
    std::string vma_name_;
    std::map<std::string, SymInfo> syms_;
};

}  // namespace wse::recomp
