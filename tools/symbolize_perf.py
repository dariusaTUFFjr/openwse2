#!/usr/bin/env python3
"""Offline simpleperf -> translated guest function -> PDB symbolizer.

Maps anonymous translated-code samples in Android `simpleperf` `perf.data` files
(or `simpleperf report` text output) through `translated_syms.map` (emitted by
`LoadedCode` next to `report.txt`) to guest VAs and demangled WSE2 PDB names.
The app writes the map only when `r4/symmap.enable` exists in its work folder:
  adb shell run-as org.wse2.android touch files/<work>/r4/symmap.enable

Usage:
  python tools/symbolize_perf.py --perf perf.data --symmap translated_syms.map \
      [--exe "C:\\GOG Games\\Mount and Blade - Warband\\mb_warband_wse2_x64.exe"] \
      [--r0-so libwse_r0.so] [--comm wse-r5a-vulkan | --tid 16628] [--top 30]

  python tools/symbolize_perf.py --text simpleperf_report.txt --symmap translated_syms.map

  python tools/symbolize_perf.py --self-test
"""

from __future__ import annotations

import argparse
import bisect
import ctypes
import json
import os
import re
import struct
import sys
import tempfile
from collections import Counter, defaultdict
from dataclasses import dataclass
from typing import Dict, List, Optional, Sequence, Tuple


# --- Linux perf_event.h constants -------------------------------------------

PERF_RECORD_MMAP = 1
PERF_RECORD_COMM = 3
PERF_RECORD_SAMPLE = 9
PERF_RECORD_MMAP2 = 10

PERF_SAMPLE_IP = 1 << 0
PERF_SAMPLE_TID = 1 << 1
PERF_SAMPLE_TIME = 1 << 2
PERF_SAMPLE_ADDR = 1 << 3
PERF_SAMPLE_READ = 1 << 4
PERF_SAMPLE_CALLCHAIN = 1 << 5
PERF_SAMPLE_ID = 1 << 6
PERF_SAMPLE_CPU = 1 << 7
PERF_SAMPLE_PERIOD = 1 << 8
PERF_SAMPLE_STREAM_ID = 1 << 9
PERF_SAMPLE_IDENTIFIER = 1 << 16

PERF_FORMAT_TOTAL_TIME_ENABLED = 1 << 0
PERF_FORMAT_TOTAL_TIME_RUNNING = 1 << 1
PERF_FORMAT_ID = 1 << 2
PERF_FORMAT_GROUP = 1 << 3
PERF_FORMAT_LOST = 1 << 4


@dataclass(frozen=True)
class ObjRange:
    base: int
    end: int
    tag: str
    batch: str
    method: str


@dataclass(frozen=True)
class FnRange:
    addr: int
    end: int
    va: int
    tag: str
    abi: str
    batch: str
    raw_sym: str


class SymMap:
    def __init__(self, pid: Optional[int], objs: List[ObjRange], fns: List[FnRange]) -> None:
        self.pid = pid
        self.objs = sorted(objs, key=lambda o: o.base)
        self.obj_starts = [o.base for o in self.objs]
        self.fns = sorted(fns, key=lambda f: f.addr)
        self.fn_starts = [f.addr for f in self.fns]

    @classmethod
    def load(cls, path: str) -> "SymMap":
        pid: Optional[int] = None
        objs: List[ObjRange] = []
        fns: List[FnRange] = []
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                s = line.strip()
                if not s:
                    continue
                if s.startswith("#"):
                    m = re.search(r"\bpid=(\d+)\b", s)
                    if m:
                        pid = int(m.group(1))
                    continue
                if s.startswith("OBJ "):
                    parts = s.split()
                    if len(parts) >= 6:
                        base = int(parts[1], 16)
                        size = int(parts[2], 16)
                        if base != 0 and size > 0:
                            objs.append(ObjRange(base, base + size, parts[3], parts[4], parts[5]))
                elif s.startswith("FN "):
                    parts = s.split(None, 7)
                    if len(parts) >= 7:
                        addr = int(parts[1], 16)
                        size = int(parts[2], 16)
                        va = int(parts[3], 16)
                        raw_sym = parts[7] if len(parts) >= 8 else "?"
                        if addr != 0 and size > 0:
                            fns.append(FnRange(addr, addr + size, va, parts[4], parts[5], parts[6], raw_sym))
        return cls(pid, objs, fns)

    def lookup_fn(self, pc: int) -> Optional[FnRange]:
        if not self.fns:
            return None
        i = bisect.bisect_right(self.fn_starts, pc) - 1
        for j in range(i, max(-1, i - 4), -1):
            fn = self.fns[j]
            if fn.addr <= pc < fn.end:
                return fn
            if pc >= fn.end and j < i:
                break
        return None

    def lookup_obj(self, pc: int) -> Optional[ObjRange]:
        if not self.objs:
            return None
        i = bisect.bisect_right(self.obj_starts, pc) - 1
        if i >= 0 and self.objs[i].base <= pc < self.objs[i].end:
            return self.objs[i]
        return None


class PdbResolver:
    """Resolves guest VAs and demangles MSVC symbols via Windows dbghelp.dll or JSON fallback."""

    def __init__(self, exe_path: Optional[str] = None, pdb_dir: Optional[str] = None,
                 pdb_json: Optional[str] = None) -> None:
        self._dbg = None
        self._proc = None
        self._cache: Dict[int, str] = {}
        self._demangle_cache: Dict[str, str] = {}
        self._json_vas: List[int] = []
        self._json_syms: List[Tuple[int, str]] = []

        if pdb_json and os.path.isfile(pdb_json):
            self._load_json(pdb_json)

        if sys.platform == "win32":
            self._init_dbghelp(exe_path, pdb_dir)

    def _load_json(self, path: str) -> None:
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
        entries: List[Tuple[int, str]] = []
        if isinstance(data, dict):
            vals = list(data.values())
            items = vals[0] if vals and isinstance(vals[0], list) else []
        elif isinstance(data, list):
            items = data
        else:
            items = []
        for s in items:
            if not isinstance(s, dict):
                continue
            va = s.get("va") or s.get("start")
            nm = s.get("demangled") or s.get("name") or s.get("symbol")
            if isinstance(va, str) and va.startswith("0x"):
                va = int(va, 16)
            if isinstance(va, int) and nm:
                entries.append((va, nm))
        entries.sort(key=lambda x: x[0])
        self._json_syms = entries
        self._json_vas = [x[0] for x in entries]

    def _init_dbghelp(self, exe_path: Optional[str], pdb_dir: Optional[str]) -> None:
        from ctypes import wintypes

        class SYMBOL_INFOW(ctypes.Structure):
            _fields_ = [
                ("SizeOfStruct", wintypes.ULONG),
                ("TypeIndex", wintypes.ULONG),
                ("Reserved", ctypes.c_uint64 * 2),
                ("Index", wintypes.ULONG),
                ("Size", wintypes.ULONG),
                ("ModBase", ctypes.c_uint64),
                ("Flags", wintypes.ULONG),
                ("Value", ctypes.c_uint64),
                ("Address", ctypes.c_uint64),
                ("Register", wintypes.ULONG),
                ("Scope", wintypes.ULONG),
                ("Tag", wintypes.ULONG),
                ("NameLen", wintypes.ULONG),
                ("MaxNameLen", wintypes.ULONG),
                ("Name", wintypes.WCHAR * 512),
            ]

        try:
            dbg = ctypes.WinDLL("dbghelp.dll")
        except OSError:
            return
        self._SYMBOL_INFOW = SYMBOL_INFOW
        dbg.UnDecorateSymbolNameW.argtypes = [wintypes.LPCWSTR, wintypes.LPWSTR, wintypes.DWORD, wintypes.DWORD]
        dbg.UnDecorateSymbolNameW.restype = wintypes.DWORD
        self._dbg = dbg

        if exe_path and os.path.isfile(exe_path):
            dbg.SymSetOptions.argtypes = [wintypes.DWORD]
            dbg.SymInitializeW.argtypes = [wintypes.HANDLE, wintypes.LPCWSTR, wintypes.BOOL]
            dbg.SymLoadModuleExW.argtypes = [
                wintypes.HANDLE, wintypes.HANDLE, wintypes.LPCWSTR, wintypes.LPCWSTR,
                ctypes.c_uint64, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
            ]
            dbg.SymLoadModuleExW.restype = ctypes.c_uint64
            dbg.SymFromAddrW.argtypes = [
                wintypes.HANDLE, ctypes.c_uint64, ctypes.POINTER(ctypes.c_uint64),
                ctypes.POINTER(SYMBOL_INFOW),
            ]
            dbg.SymFromAddrW.restype = wintypes.BOOL
            with open(exe_path, "rb") as f:
                hdr = f.read(4096)
            if len(hdr) < 0x40:
                return
            pe = struct.unpack_from("<I", hdr, 0x3C)[0]
            if pe + 88 > len(hdr):
                return
            magic = struct.unpack_from("<H", hdr, pe + 24)[0]
            if magic != 0x20B:  # PE32+ (x64)
                return
            base = struct.unpack_from("<Q", hdr, pe + 24 + 24)[0]
            size_of_image = struct.unpack_from("<I", hdr, pe + 24 + 56)[0]
            proc = wintypes.HANDLE(0x1234)
            dbg.SymSetOptions(0x00000006)  # SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS
            search_dir = pdb_dir or os.path.dirname(os.path.abspath(exe_path))
            if dbg.SymInitializeW(proc, search_dir, False):
                mod = dbg.SymLoadModuleExW(proc, None, exe_path, None, base, size_of_image, None, 0)
                if mod:
                    self._proc = proc

    def demangle(self, sym: str) -> str:
        if not sym or sym in ("?", "-"):
            return sym
        if sym in self._demangle_cache:
            return self._demangle_cache[sym]
        suffix = ""
        core = sym
        plus = sym.find("+0x")
        if plus > 0:
            core = sym[:plus]
            suffix = sym[plus:]
        out = sym
        if self._dbg is not None and core.startswith("?"):
            buf = ctypes.create_unicode_buffer(1024)
            n = self._dbg.UnDecorateSymbolNameW(core, buf, 1024, 0x1000)
            if n == 0:
                n = self._dbg.UnDecorateSymbolNameW(core, buf, 1024, 0)
            if n > 0:
                out = buf.value + suffix
        self._demangle_cache[sym] = out
        return out

    def resolve_va(self, va: int, fallback_sym: str = "?") -> str:
        if va in self._cache:
            return self._cache[va]
        name = ""
        if self._dbg is not None and self._proc is not None:
            si = self._SYMBOL_INFOW()
            si.SizeOfStruct = 88
            si.MaxNameLen = 512
            disp = ctypes.c_uint64(0)
            if self._dbg.SymFromAddrW(self._proc, ctypes.c_uint64(va), ctypes.byref(disp), ctypes.byref(si)):
                name = si.Name if disp.value == 0 else f"{si.Name}+0x{disp.value:x}"
        if not name and self._json_vas:
            i = bisect.bisect_right(self._json_vas, va) - 1
            if i >= 0:
                sva, snm = self._json_syms[i]
                if va - sva <= 0x100000:
                    name = self.demangle(snm) if va == sva else f"{self.demangle(snm)}+0x{va - sva:x}"
        if not name:
            name = self.demangle(fallback_sym) if fallback_sym not in ("", "?", "-") else f"sub_{va:x}"
        self._cache[va] = name
        return name


class ElfSymbols:
    """ELF64 .symtab/.dynsym lookup with PT_LOAD file-offset -> vaddr translation."""

    def __init__(self, path: str) -> None:
        self.pt_loads: List[Tuple[int, int, int]] = []  # (p_offset, p_offset + p_filesz, p_vaddr)
        self.syms: List[Tuple[int, int, str]] = []
        self.starts: List[int] = []
        with open(path, "rb") as f:
            raw = f.read()
        if len(raw) < 64 or raw[:4] != b"\x7fELF" or raw[4] != 2:
            return
        e_phoff, e_shoff = struct.unpack_from("<QQ", raw, 32)
        e_phentsize, e_phnum, e_shentsize, e_shnum, _ = struct.unpack_from("<HHHHH", raw, 54)
        if e_phoff and e_phentsize >= 56 and e_phoff + e_phnum * e_phentsize <= len(raw):
            for i in range(e_phnum):
                p_type, _p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz = struct.unpack_from(
                    "<IIQQQQQ", raw, e_phoff + i * e_phentsize
                )
                if p_type == 1 and p_filesz > 0:  # PT_LOAD
                    self.pt_loads.append((p_offset, p_offset + p_filesz, p_vaddr))
            self.pt_loads.sort(key=lambda seg: seg[0])
        if not e_shoff or e_shentsize < 64 or e_shoff + e_shnum * e_shentsize > len(raw):
            return
        shs = [struct.unpack_from("<IIQQQQIIQQ", raw, e_shoff + i * e_shentsize) for i in range(e_shnum)]
        for sh in shs:
            if sh[1] not in (2, 11):  # SHT_SYMTAB, SHT_DYNSYM
                continue
            if sh[6] >= len(shs):
                continue
            str_sh = shs[sh[6]]
            str_off = str_sh[4]
            str_end = min(len(raw), str_off + str_sh[5])
            entsize = sh[9] or 24
            sec_end = min(len(raw), sh[4] + sh[5])
            for o in range(0, sec_end - sh[4] - 23, entsize):
                st_name, st_info, _st_other, st_shndx, st_val, st_size = struct.unpack_from("<IBBHQQ", raw, sh[4] + o)
                st_type = st_info & 0xF
                if st_val and st_shndx != 0 and st_type in (0, 2):  # STT_NOTYPE or STT_FUNC
                    nstart = str_off + st_name
                    if nstart >= str_end:
                        continue
                    end_n = raw.find(b"\0", nstart, str_end)
                    if end_n < 0:
                        end_n = str_end
                    nm = raw[nstart:end_n].decode("latin1", "replace")
                    if not nm or nm.startswith("$"):  # skip ARM64 $x/$d/$a mapping symbols
                        continue
                    self.syms.append((st_val, st_size, nm))
        self.syms.sort(key=lambda s: s[0])
        self.starts = [s[0] for s in self.syms]

    def file_off_to_vaddr(self, file_off: int) -> int:
        for p_off, p_end, p_vaddr in self.pt_loads:
            if p_off <= file_off < p_end:
                return file_off - p_off + p_vaddr
        return file_off

    def lookup(self, file_off: int) -> str:
        if not self.syms:
            return f"+0x{file_off:x}"
        vaddr = self.file_off_to_vaddr(file_off)
        i = bisect.bisect_right(self.starts, vaddr) - 1
        if i >= 0:
            val, size, nm = self.syms[i]
            if (size > 0 and vaddr < val + size) or (size == 0 and vaddr - val < 0x10000):
                return nm
        return f"+0x{file_off:x}"


@dataclass
class Sample:
    pid: int
    tid: int
    ip: int
    ts: int
    cpu: int
    period: int
    chain: Tuple[int, ...]


@dataclass
class PerfData:
    comms: Dict[int, Tuple[int, str]]
    mmaps_by_pid: Dict[int, List[Tuple[int, int, int, str]]]
    samples: List[Sample]


def _skip_sample_read(d: bytes, off: int, rec_end: int, read_format: int) -> int:
    has_en = bool(read_format & PERF_FORMAT_TOTAL_TIME_ENABLED)
    has_run = bool(read_format & PERF_FORMAT_TOTAL_TIME_RUNNING)
    has_id = bool(read_format & PERF_FORMAT_ID)
    has_lost = bool(read_format & PERF_FORMAT_LOST)
    if read_format & PERF_FORMAT_GROUP:
        if off + 8 > rec_end:
            return rec_end
        nr = struct.unpack_from("<Q", d, off)[0]
        off += 8
        off += 8 * (int(has_en) + int(has_run))
        per_entry = 1 + int(has_id) + int(has_lost)
        off += 8 * nr * per_entry
        return min(off, rec_end)
    words = 1 + int(has_en) + int(has_run) + int(has_id) + int(has_lost)
    return min(off + 8 * words, rec_end)


def parse_perf_data(path: str) -> PerfData:
    with open(path, "rb") as f:
        d = f.read()
    if len(d) < 104 or d[:8] != b"PERFILE2":
        raise ValueError(f"{path}: not a PERFILE2 perf.data file")
    _magic, _size, attr_size, attrs_off, attrs_sz, data_off, data_sz, _ev_off, _ev_sz, _flags = (
        struct.unpack_from("<8sQQQQQQQQQ", d, 0)
    )
    if attr_size < 40 or attrs_off + attrs_sz > len(d) or attrs_sz < attr_size:
        raise ValueError(f"{path}: invalid perf.data attrs section")
    if data_off + data_sz > len(d):
        raise ValueError(f"{path}: invalid perf.data data section")

    # Parse all perf_event_attr entries (each is perf_event_attr + 16-byte ids perf_file_section).
    attr_formats: List[Tuple[int, int]] = []
    id_to_format: Dict[int, Tuple[int, int]] = {}
    for aoff in range(attrs_off, attrs_off + attrs_sz - attr_size + 1, attr_size):
        _ev_type, _ev_sz_a, _ev_cfg, _sample_period, stype, rfmt = struct.unpack_from("<IIQQQQ", d, aoff)
        attr_formats.append((stype, rfmt))
        if attr_size >= 56:
            ids_off, ids_sz = struct.unpack_from("<QQ", d, aoff + attr_size - 16)
            if ids_sz >= 8 and ids_off + ids_sz <= len(d):
                for io in range(ids_off, ids_off + ids_sz - 7, 8):
                    ev_id = struct.unpack_from("<Q", d, io)[0]
                    id_to_format[ev_id] = (stype, rfmt)

    default_stype, default_rfmt = attr_formats[0]
    any_ident = any(bool(st & PERF_SAMPLE_IDENTIFIER) for st, _ in attr_formats)
    if len(set(attr_formats)) > 1 and not any_ident:
        print("WARNING: perf.data has multiple distinct attr sample_types without PERF_SAMPLE_IDENTIFIER; "
              "using first attr format.", file=sys.stderr)

    comms: Dict[int, Tuple[int, str]] = {}
    mmaps_by_pid: Dict[int, List[Tuple[int, int, int, str]]] = defaultdict(list)
    samples: List[Sample] = []

    pos = data_off
    end = data_off + data_sz
    while pos + 8 <= end:
        rtype, _misc, rsize = struct.unpack_from("<IHH", d, pos)
        if rsize < 8 or pos + rsize > end:
            break
        if rtype == PERF_RECORD_COMM and rsize >= 16:
            pid, tid = struct.unpack_from("<II", d, pos + 8)
            name = d[pos + 16:pos + rsize].split(b"\0", 1)[0].decode("latin1", "replace")
            comms[tid] = (pid, name)
        elif rtype == PERF_RECORD_MMAP2 and rsize >= 72:
            pid, _tid, addr, length, pgoff = struct.unpack_from("<IIQQQ", d, pos + 8)
            fname = d[pos + 72:pos + rsize].split(b"\0", 1)[0].decode("latin1", "replace")
            if "jit_app_cache" not in fname and length > 0:
                mmaps_by_pid[pid].append((addr, addr + length, pgoff, fname))
        elif rtype == PERF_RECORD_MMAP and rsize >= 40:
            pid, _tid, addr, length, pgoff = struct.unpack_from("<IIQQQ", d, pos + 8)
            fname = d[pos + 40:pos + rsize].split(b"\0", 1)[0].decode("latin1", "replace")
            if length > 0:
                mmaps_by_pid[pid].append((addr, addr + length, pgoff, fname))
        elif rtype == PERF_RECORD_SAMPLE:
            off = pos + 8
            rec_end = pos + rsize
            sample_type = default_stype
            read_format = default_rfmt
            if any_ident and off + 8 <= rec_end:
                ident = struct.unpack_from("<Q", d, off)[0]
                off += 8
                if ident in id_to_format:
                    sample_type, read_format = id_to_format[ident]
            ip = pid = tid = ts = 0
            cpu = -1
            period = 1
            chain: Tuple[int, ...] = ()
            if (sample_type & PERF_SAMPLE_IP) and off + 8 <= rec_end:
                ip = struct.unpack_from("<Q", d, off)[0]
                off += 8
            if (sample_type & PERF_SAMPLE_TID) and off + 8 <= rec_end:
                pid, tid = struct.unpack_from("<II", d, off)
                off += 8
            if (sample_type & PERF_SAMPLE_TIME) and off + 8 <= rec_end:
                ts = struct.unpack_from("<Q", d, off)[0]
                off += 8
            if (sample_type & PERF_SAMPLE_ADDR) and off + 8 <= rec_end:
                off += 8
            if (sample_type & PERF_SAMPLE_ID) and off + 8 <= rec_end:
                off += 8
            if (sample_type & PERF_SAMPLE_STREAM_ID) and off + 8 <= rec_end:
                off += 8
            if (sample_type & PERF_SAMPLE_CPU) and off + 8 <= rec_end:
                cpu = struct.unpack_from("<I", d, off)[0]
                off += 8
            if (sample_type & PERF_SAMPLE_PERIOD) and off + 8 <= rec_end:
                period = struct.unpack_from("<Q", d, off)[0]
                off += 8
            if (sample_type & PERF_SAMPLE_READ) and off < rec_end:
                off = _skip_sample_read(d, off, rec_end, read_format)
            if (sample_type & PERF_SAMPLE_CALLCHAIN) and off + 8 <= rec_end:
                nr = struct.unpack_from("<Q", d, off)[0]
                off += 8
                avail = min(nr, (rec_end - off) // 8, 64)
                if avail > 0:
                    raw_chain = struct.unpack_from(f"<{avail}Q", d, off)
                    # Filter out PERF_CONTEXT_* sentinel values (0xfffffffffffff000..0xffffffffffffffff).
                    chain = tuple(c for c in raw_chain if c < 0xFFFFFFFFFFFFF000 and c != 0)
            samples.append(Sample(pid, tid, ip, ts, cpu, period, chain))
        pos += rsize

    for pid in mmaps_by_pid:
        mmaps_by_pid[pid].sort(key=lambda m: m[0])
    return PerfData(comms, mmaps_by_pid, samples)


def lookup_mmap(mmaps: Sequence[Tuple[int, int, int, str]], starts: Sequence[int], pc: int) -> Optional[Tuple[str, int]]:
    if not mmaps:
        return None
    i = bisect.bisect_right(starts, pc) - 1
    for j in range(i, max(-1, i - 8), -1):
        a, b, pgoff, fname = mmaps[j]
        if a <= pc < b:
            return (fname, pc - a + pgoff)
    return None


def resolve_pc(
    pc: int,
    symmap: Optional[SymMap],
    pdb: PdbResolver,
    mmaps: Sequence[Tuple[int, int, int, str]],
    mmap_starts: Sequence[int],
    r0_elf: Optional[ElfSymbols],
) -> Tuple[str, str]:
    """Returns (category, display_label) where category is translated|native|libc|unknown."""
    if symmap is not None:
        fn = symmap.lookup_fn(pc)
        if fn is not None:
            name = pdb.resolve_va(fn.va, fn.raw_sym) if fn.tag == "exe" else f"lua5164!0x{fn.va:x}"
            return ("translated", f"{name}  [0x{fn.va:x} {fn.abi} {fn.batch}]")
        obj = symmap.lookup_obj(pc)
        if obj is not None:
            return ("translated", f"[{obj.batch}+0x{pc - obj.base:x}]")
    mm = lookup_mmap(mmaps, mmap_starts, pc)
    if mm is not None:
        fname, off = mm
        base_nm = fname.rsplit("/", 1)[-1]
        if base_nm == "libwse_r0.so" and r0_elf is not None:
            return ("native", f"libwse_r0.so!{r0_elf.lookup(off)}")
        if base_nm == "libc.so":
            return ("libc", f"libc.so+0x{off:x}")
        return ("native", f"{base_nm}+0x{off:x}")
    return ("unknown", f"unknown[+0x{pc:x}]")


def run_text_mode(text_path: str, symmap: SymMap, pdb: PdbResolver) -> None:
    pat = re.compile(r"unknown\[\+(?:0x)?([0-9a-fA-F]+)\]|0x([0-9a-fA-F]{9,16})")
    with open(text_path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            def repl(m: re.Match[str]) -> str:
                hx = m.group(1) or m.group(2)
                pc = int(hx, 16)
                fn = symmap.lookup_fn(pc)
                if fn is not None:
                    nm = pdb.resolve_va(fn.va, fn.raw_sym) if fn.tag == "exe" else f"lua5164!0x{fn.va:x}"
                    return f"{nm} [0x{fn.va:x} {fn.abi} {fn.batch}]"
                obj = symmap.lookup_obj(pc)
                if obj is not None:
                    return f"[{obj.batch}+0x{pc - obj.base:x}]"
                return m.group(0)
            sys.stdout.write(pat.sub(repl, line))


def load_pgo_file(path: str) -> Counter[int]:
    counts: Counter[int] = Counter()
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            parts = s.split()
            if len(parts) < 2:
                continue
            try:
                va = int(parts[0], 16)
                cnt = int(parts[1], 10)
            except ValueError:
                continue
            if va != 0 and cnt > 0:
                counts[va] += cnt
    return counts


def write_pgo_file(path: str, counts: Counter[int]) -> Tuple[int, int]:
    items = sorted(((va, cnt) for va, cnt in counts.items() if va != 0 and cnt > 0), key=lambda x: (-x[1], x[0]))
    total = sum(cnt for _, cnt in items)
    parent = os.path.dirname(os.path.abspath(path))
    if parent:
        os.makedirs(parent, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(f"# wse_pgo v1 samples={total} functions={len(items)}\n")
        for va, cnt in items:
            f.write(f"0x{va:x} {cnt}\n")
    return total, len(items)


def run_perf_mode(args: argparse.Namespace) -> int:
    symmap = SymMap.load(args.symmap) if args.symmap else None
    pdb = PdbResolver(args.exe, args.pdb_dir, args.pdb_json)
    r0_elf = ElfSymbols(args.r0_so) if args.r0_so else None
    perf = parse_perf_data(args.perf)

    if not perf.samples:
        print("No PERF_RECORD_SAMPLE records found.")
        return 1

    pids = Counter(s.pid for s in perf.samples)
    main_pid = pids.most_common(1)[0][0]
    if symmap is not None and symmap.pid is not None and symmap.pid != main_pid:
        print(f"WARNING: symmap pid={symmap.pid} differs from perf.data pid={main_pid} "
              "(ASLR bases will not match unless both came from the same run!)")

    if args.write_pgo:
        if symmap is None:
            print("ERROR: --write-pgo requires --symmap.")
            return 1
        pgo_counts: Counter[int] = Counter()
        if args.merge_pgo:
            pgo_counts.update(load_pgo_file(args.merge_pgo))
        added = 0
        for s in perf.samples:
            if s.pid != main_pid:
                continue
            fn = symmap.lookup_fn(s.ip)
            if fn is not None and fn.tag == "exe" and fn.va != 0:
                pgo_counts[fn.va] += 1
                added += 1
        total_pgo, fn_pgo = write_pgo_file(args.write_pgo, pgo_counts)
        print(f"Wrote PGO profile -> {args.write_pgo} ({total_pgo} samples, {fn_pgo} functions; +{added} from perf.data)")

    mmaps = perf.mmaps_by_pid.get(main_pid, [])
    mmap_starts = [m[0] for m in mmaps]

    by_tid: Dict[int, List[Sample]] = defaultdict(list)
    for s in perf.samples:
        if s.pid == main_pid:
            by_tid[s.tid].append(s)

    total_proc = sum(len(v) for v in by_tid.values())
    print(f"=== Process pid={main_pid} samples={total_proc} (symmap: "
          f"{len(symmap.objs)} objs, {len(symmap.fns)} fns) ===" if symmap else
          f"=== Process pid={main_pid} samples={total_proc} (no symmap) ===")
    print("Top threads:")
    for tid, slist in sorted(by_tid.items(), key=lambda x: -len(x[1]))[:12]:
        comm = perf.comms.get(tid, (0, "?"))[1]
        cpus = Counter(s.cpu for s in slist if s.cpu >= 0)
        cpu_str = ",".join(f"c{c}:{n}" for c, n in sorted(cpus.items()))
        cats = Counter(resolve_pc(s.ip, symmap, pdb, mmaps, mmap_starts, r0_elf)[0] for s in slist)
        pct = 100.0 * len(slist) / max(1, total_proc)
        print(f"  tid={tid:6d} {comm:20s} {len(slist):6d} ({pct:5.1f}%) "
              f"[tr={cats['translated']} nat={cats['native']} libc={cats['libc']} unk={cats['unknown']}] "
              f"cpus={cpu_str}")

    target_tids: List[int] = []
    if args.tid is not None:
        if args.tid in by_tid:
            target_tids = [args.tid]
    elif args.comm:
        target_tids = [t for t, sl in sorted(by_tid.items(), key=lambda x: -len(x[1]))
                       if perf.comms.get(t, (0, ""))[1] == args.comm]
    else:
        target_tids = [max(by_tid.items(), key=lambda x: len(x[1]))[0]]

    if not target_tids:
        print("Target thread not found in perf.data.")
        return 1

    for tid in target_tids:
        slist = by_tid[tid]
        comm = perf.comms.get(tid, (0, "?"))[1]
        n = len(slist)
        print(f"\n=== Thread tid={tid} ({comm}) samples={n} ===")

        self_counts: Counter[str] = Counter()
        incl_counts: Counter[str] = Counter()
        for s in slist:
            _, lbl = resolve_pc(s.ip, symmap, pdb, mmaps, mmap_starts, r0_elf)
            self_counts[lbl] += 1
            seen = {lbl}
            for cip in s.chain:
                _, clbl = resolve_pc(cip, symmap, pdb, mmaps, mmap_starts, r0_elf)
                seen.add(clbl)
            for item in seen:
                incl_counts[item] += 1

        print(f"\n--- Top {args.top} Self Functions (tid={tid} {comm}) ---")
        for lbl, cnt in self_counts.most_common(args.top):
            print(f"  {100.0 * cnt / n:5.1f}%  {cnt:6d}  {lbl}")

        if any(s.chain for s in slist):
            print(f"\n--- Top {args.top} Inclusive Functions (call-graph, tid={tid} {comm}) ---")
            for lbl, cnt in incl_counts.most_common(args.top):
                print(f"  {100.0 * cnt / n:5.1f}%  {cnt:6d}  {lbl}")

        ts_samples = [s for s in slist if s.ts > 0]
        if args.burst_ms > 0 and len(ts_samples) >= 50:
            win_ns = args.burst_ms * 1_000_000
            t0 = min(s.ts for s in ts_samples)
            buckets: Dict[int, List[Sample]] = defaultdict(list)
            for s in ts_samples:
                buckets[(s.ts - t0) // win_ns].append(s)
            counts_sorted = sorted(len(v) for v in buckets.values())
            p90 = counts_sorted[int(len(counts_sorted) * 0.9)]
            p50 = counts_sorted[len(counts_sorted) // 2]
            burst_c: Counter[str] = Counter()
            steady_c: Counter[str] = Counter()
            nb = ns = 0
            for blist in buckets.values():
                is_burst = len(blist) >= max(p90, int(p50 * 1.4) + 1)
                for s in blist:
                    _, lbl = resolve_pc(s.ip, symmap, pdb, mmaps, mmap_starts, r0_elf)
                    if is_burst:
                        burst_c[lbl] += 1
                        nb += 1
                    else:
                        steady_c[lbl] += 1
                        ns += 1
            if nb > 0 and ns > 0:
                print(f"\n--- Burst vs Steady ({args.burst_ms}ms windows: p50={p50}, p90={p90}, "
                      f"burst_samples={nb}, steady_samples={ns}) ---")
                diffs = []
                for lbl, bc in burst_c.items():
                    bp = 100.0 * bc / nb
                    sp = 100.0 * steady_c.get(lbl, 0) / ns
                    diffs.append((bp - sp, bp, sp, bc, lbl))
                diffs.sort(key=lambda x: -x[0])
                for delta, bp, sp, bc, lbl in diffs[:min(15, args.top)]:
                    if delta <= 0.2:
                        break
                    print(f"  +{delta:4.1f}pp (burst {bp:4.1f}% vs steady {sp:4.1f}%, n={bc:4d})  {lbl}")
    return 0


def run_self_test() -> int:
    """Builds synthetic translated_syms.map, ELF64 .so (p_vaddr != p_offset), and PERFILE2 perf.data."""
    with tempfile.TemporaryDirectory() as td:
        sym_path = os.path.join(td, "translated_syms.map")
        perf_path = os.path.join(td, "perf.data")
        elf_path = os.path.join(td, "libwse_r0.so")
        with open(sym_path, "w", encoding="utf-8") as f:
            f.write("# pid=4242 format=wse_translated_syms_v1 module=Native\n")
            f.write("OBJ 0x7bc0000000 0x20000 exe exe_w10.so own\n")
            f.write("FN 0x7bc0001000 0x400 0x140123400 exe std exe_w10.so ?tick@mbMission@@QEAAXM@Z\n")
            f.write("FN 0x7bc0001400 0x200 0x140123800 exe fast exe_w10.so ?updateAi@mbAgent@@QEAAXXZ\n")

        # Synthesize minimal ELF64 with PT_LOAD (p_offset=0x1000, p_vaddr=0x2000, p_filesz=0x1000)
        # and .symtab + .strtab with a function at st_value=0x2100, st_size=0x40 (file off 0x1100..0x1140).
        strtab = b"\0my_native_fn\0$x\0"
        sym0 = struct.pack("<IBBHQQ", 0, 0, 0, 0, 0, 0)
        sym1 = struct.pack("<IBBHQQ", 1, 0x12, 0, 1, 0x2100, 0x40)  # STB_GLOBAL|STT_FUNC
        sym2 = struct.pack("<IBBHQQ", 14, 0x00, 0, 1, 0x2110, 0)    # ARM64 $x mapping symbol
        symtab = sym0 + sym1 + sym2
        ph_off = 64
        ph = struct.pack("<IIQQQQQQ", 1, 5, 0x1000, 0x2000, 0x2000, 0x1000, 0x1000, 0x1000)
        str_off = 256
        sym_off = 320
        sh_off = 512
        sh_null = struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
        sh_str = struct.pack("<IIQQQQIIQQ", 0, 3, 0, 0, str_off, len(strtab), 0, 0, 1, 0)
        sh_sym = struct.pack("<IIQQQQIIQQ", 0, 2, 0, 0, sym_off, len(symtab), 1, 1, 8, 24)
        ehdr = (
            b"\x7fELF\x02\x01\x01" + b"\0" * 9 +
            struct.pack("<HHIQQQIHHHHHH", 3, 183, 1, 0, ph_off, sh_off, 0, 64, 56, 1, 64, 3, 0)
        )
        elf_buf = bytearray(768)
        elf_buf[0:len(ehdr)] = ehdr
        elf_buf[ph_off:ph_off + len(ph)] = ph
        elf_buf[str_off:str_off + len(strtab)] = strtab
        elf_buf[sym_off:sym_off + len(symtab)] = symtab
        elf_buf[sh_off:sh_off + 192] = sh_null + sh_str + sh_sym
        with open(elf_path, "wb") as f:
            f.write(elf_buf)

        r0_elf = ElfSymbols(elf_path)
        assert r0_elf.lookup(0x1120) == "my_native_fn", r0_elf.lookup(0x1120)
        assert r0_elf.lookup(0x1180) == "+0x1180", r0_elf.lookup(0x1180)  # past st_size

        # Synthesize PERFILE2 with PERF_SAMPLE_IDENTIFIER, COMM, MMAP2, PERF_CONTEXT_USER, and CALLCHAIN.
        sample_type = (
            PERF_SAMPLE_IDENTIFIER | PERF_SAMPLE_IP | PERF_SAMPLE_TID | PERF_SAMPLE_TIME |
            PERF_SAMPLE_ID | PERF_SAMPLE_CPU | PERF_SAMPLE_PERIOD | PERF_SAMPLE_CALLCHAIN
        )
        attr_size = 144  # 128-byte perf_event_attr + 16-byte ids section
        attr = struct.pack("<IIQQQQ", 0, 128, 0, 1000, sample_type, 0) + b"\0" * (attr_size - 40)
        records = bytearray()
        # COMM tid=4242 "wse-r5a-vulkan"
        comm_name = b"wse-r5a-vulkan\0\0"
        records += struct.pack("<IHHII", PERF_RECORD_COMM, 0, 16 + len(comm_name), 4242, 4242) + comm_name
        # MMAP2 for /data/app/libwse_r0.so at 0x7bf0000000 len 0x10000 pgoff 0x1000
        mm_name = b"/data/app/libwse_r0.so\0\0"
        mm_body = struct.pack("<IIQQQIIQQII", 4242, 4242, 0x7bf0000000, 0x10000, 0x1000, 0, 0, 0, 0, 5, 2) + mm_name
        records += struct.pack("<IHH", PERF_RECORD_MMAP2, 0, 8 + len(mm_body)) + mm_body
        # SAMPLE 1: in updateAi called by tick, with PERF_CONTEXT_USER sentinel in callchain
        chain = (0xFFFFFFFFFFFFFE00, 0x7bc0001420, 0x7bc0001120)
        body1 = struct.pack(
            "<QQIIQQIIQQ" + f"{len(chain)}Q",
            77, 0x7bc0001420, 4242, 4242, 100_000_000, 77, 6, 0, 1000, len(chain), *chain
        )
        records += struct.pack("<IHH", PERF_RECORD_SAMPLE, 0, 8 + len(body1)) + body1
        # SAMPLE 2: in unmapped stub inside exe_w10.so
        body2 = struct.pack("<QQIIQQIIQQ", 77, 0x7bc0008010, 4242, 4242, 110_000_000, 77, 7, 0, 1000, 0)
        records += struct.pack("<IHH", PERF_RECORD_SAMPLE, 0, 8 + len(body2)) + body2
        # SAMPLE 3: in libwse_r0.so at PC 0x7bf0000120 (file_off 0x1120 -> vaddr 0x2120 -> my_native_fn)
        body3 = struct.pack("<QQIIQQIIQQ", 77, 0x7bf0000120, 4242, 4242, 120_000_000, 77, 6, 0, 1000, 0)
        records += struct.pack("<IHH", PERF_RECORD_SAMPLE, 0, 8 + len(body3)) + body3

        attrs_off = 104
        data_off = attrs_off + len(attr)
        hdr = struct.pack(
            "<8sQQQQQQQQQ",
            b"PERFILE2", 104, attr_size, attrs_off, len(attr), data_off, len(records), 0, 0, 0
        ) + b"\0" * 24
        assert len(hdr) == 104
        with open(perf_path, "wb") as f:
            f.write(hdr + attr + records)

        sm = SymMap.load(sym_path)
        assert sm.pid == 4242 and len(sm.objs) == 1 and len(sm.fns) == 2
        perf = parse_perf_data(perf_path)
        assert len(perf.samples) == 3
        assert perf.comms[4242] == (4242, "wse-r5a-vulkan")
        assert 0xFFFFFFFFFFFFFE00 not in perf.samples[0].chain
        mmaps = perf.mmaps_by_pid[4242]
        mstarts = [m[0] for m in mmaps]
        pdb = PdbResolver()
        c0, l0 = resolve_pc(perf.samples[0].ip, sm, pdb, mmaps, mstarts, r0_elf)
        c1, l1 = resolve_pc(perf.samples[0].chain[1], sm, pdb, mmaps, mstarts, r0_elf)
        c2, l2 = resolve_pc(perf.samples[1].ip, sm, pdb, mmaps, mstarts, r0_elf)
        c3, l3 = resolve_pc(perf.samples[2].ip, sm, pdb, mmaps, mstarts, r0_elf)
        assert c0 == "translated" and "0x140123800" in l0 and "updateAi" in l0, l0
        assert c1 == "translated" and "0x140123400" in l1 and "tick" in l1, l1
        assert c2 == "translated" and "exe_w10.so+0x8010" in l2, l2
        assert c3 == "native" and l3 == "libwse_r0.so!my_native_fn", l3

        # Verify PGO export and merge round-trip.
        base_pgo = os.path.join(td, "base_pgo.txt")
        out_pgo = os.path.join(td, "merged_pgo.txt")
        write_pgo_file(base_pgo, Counter({0x140123400: 10, 0x140123800: 5}))
        pgo_c = load_pgo_file(base_pgo)
        for s in perf.samples:
            fn = sm.lookup_fn(s.ip)
            if fn is not None and fn.tag == "exe":
                pgo_c[fn.va] += 1
        tot, nfn = write_pgo_file(out_pgo, pgo_c)
        assert tot == 16 and nfn == 2, (tot, nfn)
        reloaded = load_pgo_file(out_pgo)
        assert reloaded[0x140123400] == 10 and reloaded[0x140123800] == 6, reloaded
    print("symbolize_perf self-test: PASS")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Symbolize simpleperf samples in OpenWSE2 translated code.")
    ap.add_argument("--perf", help="Path to simpleperf perf.data file")
    ap.add_argument("--text", help="Path to simpleperf report text file (annotates unknown[+hex] lines)")
    ap.add_argument("--symmap", help="Path to translated_syms.map emitted by the app")
    ap.add_argument("--exe", help="Path to mb_warband_wse2_x64.exe (enables Windows dbghelp PDB lookup)")
    ap.add_argument("--pdb-dir", help="Directory containing mb_warband_wse2_x64.pdb (defaults to --exe dir)")
    ap.add_argument("--pdb-json", help="Optional JSON symbol map fallback (for Linux/macOS)")
    ap.add_argument("--r0-so", help="Optional unstripped libwse_r0.so for native symbol resolution")
    ap.add_argument("--tid", type=int, help="Target thread ID")
    ap.add_argument("--comm", help="Target thread name (e.g. wse-r5a-vulkan)")
    ap.add_argument("--top", type=int, default=30, help="Number of top functions to show")
    ap.add_argument("--burst-ms", type=int, default=50, help="Window size in ms for burst vs steady diff (0=off)")
    ap.add_argument("--write-pgo", help="Write wse_pgo v1 guest-VA profile from perf.data samples")
    ap.add_argument("--merge-pgo", help="Existing wse_pgo v1 profile to merge into --write-pgo")
    ap.add_argument("--self-test", action="store_true", help="Run built-in unit self-test")
    args = ap.parse_args(argv)

    if args.self_test:
        return run_self_test()
    if args.text:
        if not args.symmap:
            ap.error("--text requires --symmap")
        sm = SymMap.load(args.symmap)
        pdb = PdbResolver(args.exe, args.pdb_dir, args.pdb_json)
        run_text_mode(args.text, sm, pdb)
        return 0
    if args.perf:
        return run_perf_mode(args)
    ap.print_help()
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
