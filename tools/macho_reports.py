"""Report generation: categorize_lib_symbol + write_reports."""

from __future__ import annotations

from collections import defaultdict
from pathlib import Path
from typing import Any

from typing import TYPE_CHECKING

from macho_parse import ImportSymbol, prot_str

if TYPE_CHECKING:
    from macho_inspector import MachOInspector

def categorize_lib_symbol(sym_name: str) -> str:
    s = sym_name.lstrip("_")
    if s.startswith("objc_") or s.startswith("OBJC_"):
        return "ObjC Runtime"
    if s.startswith("dispatch_"):
        return "libdispatch (GCD)"
    if s.startswith("pthread_") or s.startswith("sched_") or s.startswith("os_unfair_lock"):
        return "Threads & Sync"
    if s.startswith(("mach_", "vm_", "task_", "thread_", "semaphore_", "host_")):
        return "Mach Kernel API"
    if s.startswith(("mmap", "munmap", "mprotect", "madvise", "malloc", "free", "calloc", "realloc", "posix_memalign", "aligned_alloc")):
        return "Memory"
    if s.startswith(("_dyld", "dlopen", "dlsym", "dlclose", "dlerror", "dladdr")):
        return "Dynamic Linker (dyld)"
    if s.startswith(("sysctl", "uname", "getpid", "getuid", "getenv", "setenv")):
        return "Sysctl / Process Env"
    if s.startswith(("open", "close", "read", "write", "pread", "pwrite", "lseek", "stat", "fstat", "lstat", "fcntl", "ioctl", "mkdir", "unlink", "rename", "opendir", "readdir", "closedir", "fsync", "ftruncate", "realpath", "access", "getcwd")):
        return "Filesystem / POSIX IO"
    if s.startswith(("socket", "connect", "bind", "listen", "accept", "send", "recv", "getsockopt", "setsockopt", "poll", "select", "kqueue", "kevent", "getaddrinfo", "freeaddrinfo")):
        return "Network / Events"
    if s.startswith(("_Block", "Block_")):
        return "Blocks Runtime"
    if s.startswith("_Unwind") or "gxx_personality" in s or s.startswith("__cxa_"):
        return "C++ ABI / Unwind"
    if s.startswith("_ZN") or s.startswith("_ZNK") or s.startswith("_ZTV") or s.startswith("_ZTI"):
        return "C++ STL / Mangled"
    return "Other / C Runtime"


def write_reports(inspector: MachOInspector, docs_dir: Path, app_plist: dict[str, Any] | None) -> None:
    docs_dir.mkdir(parents=True, exist_ok=True)
    h = inspector.header

    # 1. dependencies.md
    dep_lines = [
        "# Зависимости и структура Mach-O Cyberpunk 2077 (macOS ARM64)\n",
        f"- **Файл**: `{inspector.path}`",
        f"- **Архитектура / Тип**: `{h['filetype']}`, `cputype={h['cputype']}`, `cpusubtype={h['cpusubtype']}`, `flags={h['flags']}`",
        f"- **UUID**: `{inspector.uuid}`",
        f"- **Размер slice**: `{h['slice_size']:,}` байт",
        f"- **Точка входа (`LC_MAIN`)**: `{inspector.main_entry}`",
        f"- **Fixups**: `{'LC_DYLD_CHAINED_FIXUPS' if inspector.chained_fixups_loc else 'LC_DYLD_INFO'}` (pointer_format={inspector.pointer_format})",
    ]
    if inspector.build_versions:
        for bv in inspector.build_versions:
            dep_lines.append(f"- **SDK / OS (`{bv['type']}`)**: platform=`{bv['platform']}`, minos=`{bv['minos']}`, sdk=`{bv['sdk']}`")
    if app_plist:
        dep_lines.append(
            f"- **Info.plist**: `CFBundleIdentifier={app_plist.get('CFBundleIdentifier')}`, "
            f"`CFBundleShortVersionString={app_plist.get('CFBundleShortVersionString')}`, "
            f"`LSMinimumSystemVersion={app_plist.get('LSMinimumSystemVersion')}`"
        )
    dep_lines.append("\n## RPATHs\n")
    for rp in inspector.rpaths or ["(нет)"]:
        dep_lines.append(f"- `{rp}`")

    dep_lines.append("\n## Динамические библиотеки (`LC_LOAD_*DYLIB`)\n")
    dep_lines.append("| # | Тип | Путь | Current | Compat |")
    dep_lines.append("| ---: | :--- | :--- | :--- | :--- |")
    for idx, d in enumerate(inspector.dylibs, 1):
        dep_lines.append(f"| {idx} | `{d.cmd}` | `{d.name}` | {d.current_version} | {d.compat_version} |")

    dep_lines.append("\n## Сегменты и ключевые секции\n")
    dep_lines.append("| Сегмент | VMAddr | VMSize | FileOff | FileSize | Prot (init/max) | Секций |")
    dep_lines.append("| :--- | :--- | ---: | ---: | ---: | :--- | ---: |")
    for seg in inspector.segments:
        dep_lines.append(
            f"| `{seg.segname}` | `{hex(seg.vmaddr)}` | {seg.vmsize:,} | {seg.fileoff:,} | {seg.filesize:,} | `{prot_str(seg.initprot)}/{prot_str(seg.maxprot)}` | {len(seg.sections)} |"
        )

    dep_lines.append("\n### Критичные секции для Loader / ObjC / Unwind / TLS\n")
    interesting = (
        "__TEXT.__text",
        "__TEXT.__stubs",
        "__TEXT.__unwind_info",
        "__TEXT.__eh_frame",
        "__DATA.__thread_vars",
        "__DATA.__thread_data",
        "__DATA.__thread_bss",
        "__DATA.__objc_selrefs",
        "__DATA_CONST.__objc_selrefs",
        "__DATA.__objc_classrefs",
        "__DATA_CONST.__objc_classrefs",
        "__DATA.__objc_classlist",
        "__DATA_CONST.__objc_classlist",
        "__DATA.__objc_protolist",
        "__DATA_CONST.__objc_protolist",
    )
    for k in interesting:
        sec = inspector.sections_by_name.get(k)
        if sec:
            dep_lines.append(f"- `{k}`: addr=`{hex(sec.addr)}`, size=`{sec.size:,}`, offset=`{sec.offset:,}`")

    (docs_dir / "dependencies.md").write_text("\n".join(dep_lines) + "\n", encoding="utf-8")

    # 2. required-symbols.md
    by_lib: dict[str, list[ImportSymbol]] = defaultdict(list)
    by_cat: dict[str, int] = defaultdict(int)
    for imp in inspector.imports:
        by_lib[imp.lib_name].append(imp)
        if "libSystem" in imp.lib_name or "libc++" in imp.lib_name or "libobjc" in imp.lib_name or imp.lib_name.startswith("<"):
            by_cat[categorize_lib_symbol(imp.name)] += 1

    sym_lines = [
        "# Требуемые внешние символы Cyberpunk 2077 (macOS ARM64)\n",
        f"Всего импортируемых символов: **{len(inspector.imports)}**\n",
        "## Сводка по библиотекам\n",
        "| Библиотека | Кол-во импортов |",
        "| :--- | ---: |",
    ]
    for lib, items in sorted(by_lib.items(), key=lambda kv: -len(kv[1])):
        sym_lines.append(f"| `{lib}` | {len(items)} |")

    sym_lines.append("\n## Разбивка системных импортов по категориям (`runtime/darwin/` и `runtime/objc/`)\n")
    for cat, cnt in sorted(by_cat.items(), key=lambda kv: -kv[1]):
        sym_lines.append(f"- **{cat}**: {cnt}")

    sym_lines.append("\n## Полный список внешних импортов по библиотекам\n")
    sym_lines.append("> Примечание: `<WEAK_LOOKUP>` (coalesced C++/RTTI символы внутри самого бинарника) вынесены в `work/inspect_report.json`, чтобы не перегружать отчёт.\n")
    for lib, items in sorted(by_lib.items(), key=lambda kv: -len(kv[1])):
        if lib == "<WEAK_LOOKUP>":
            continue
        sym_lines.append(f"### `{lib}` ({len(items)})\n")
        for imp in sorted(items, key=lambda x: x.name):
            weak_tag = " *(weak)*" if imp.weak else ""
            sym_lines.append(f"- `{imp.name}`{weak_tag}")
        sym_lines.append("")

    (docs_dir / "required-symbols.md").write_text("\n".join(sym_lines) + "\n", encoding="utf-8")

    # 3. objc-metadata.md
    objc = inspector.objc_info
    objc_lines = [
        "# Objective-C метаданные Cyberpunk 2077 (macOS ARM64)\n",
        f"- **Внутренних классов (`__objc_classlist`)**: {objc['internal_classlist_count']}",
        f"- **Категорий (`__objc_catlist`)**: {objc['catlist_count']}",
        f"- **Протоколов (`__objc_protolist`)**: {objc['protolist_count']}",
        f"- **Имён методов (`__objc_methname`)**: {objc['methnames_count']}",
        f"- **Ссылок на селекторы (`__objc_selrefs`)**: {len(objc['selrefs'])}",
        f"- **Внешних классов (`__objc_classrefs` / `superrefs`)**: {len(objc['external_classrefs'])} / {len(objc['superrefs_bound'])}",
        "\n## Внешние Objective-C классы (`__objc_classrefs`)\n",
    ]
    for c in objc["external_classrefs"]:
        objc_lines.append(f"- `{c}`")
    if objc["superrefs_bound"]:
        objc_lines.append("\n## Внешние superclasses (`__objc_superrefs`)\n")
        for c in objc["superrefs_bound"]:
            objc_lines.append(f"- `{c}`")
    objc_lines.append(f"\n## Ссылки на селекторы (`__objc_selrefs`, {len(objc['selrefs'])})\n")
    for s in objc["selrefs"]:
        objc_lines.append(f"- `{s}`")
    (docs_dir / "objc-metadata.md").write_text("\n".join(objc_lines) + "\n", encoding="utf-8")

    # 4. metal-api-usage.md
    m = inspector.metal_info
    mtl_lines = [
        "# Использование Metal API и шейдеров в Cyberpunk 2077 (macOS ARM64)\n",
        f"- **C/ObjC импортов из Metal/QuartzCore/CoreGraphics**: {len(m['metal_imports'])}",
        f"- **Metal-подобных ObjC селекторов**: {len(m['metal_selectors'])}",
        f"- **Встроенных заголовков `MTLB` (metallib) в бинарнике**: {m['embedded_mtlb_total']}",
        f"- **Шейдерных строковых литералов в `__cstring`**: {m['shader_strings_total']}",
        "\n## Импорты из графических фреймворков\n",
    ]
    for item in m["metal_imports"]:
        mtl_lines.append(f"- `{item['name']}` (`{item['lib']}`{' weak' if item['weak'] else ''})")

    mtl_lines.append("\n## Metal / CAMetalLayer ObjC-селекторы\n")
    for sel in m["metal_selectors"]:
        mtl_lines.append(f"- `{sel}`")

    mtl_lines.append("\n## Найденные встроенные `MTLB` (metallib) сигнатуры\n")
    if m["embedded_mtlb_hits"]:
        for hit in m["embedded_mtlb_hits"]:
            mtl_lines.append(
                f"- offset=`{hit['file_offset']}`, vmaddr=`{hit['vmaddr']}`, ver=`{hit['header_ver']}`, size=`{hit['declared_size']}`"
            )
    else:
        mtl_lines.append("- *(не обнаружено в исполняемом файле; проверить игровые архивы / компиляцию в runtime)*")

    mtl_lines.append("\n## Примеры строк, связанных с шейдерами (`__TEXT.__cstring`)\n")
    for s in m["shader_strings_sample"]:
        mtl_lines.append(f"- `{s}`")

    (docs_dir / "metal-api-usage.md").write_text("\n".join(mtl_lines) + "\n", encoding="utf-8")
