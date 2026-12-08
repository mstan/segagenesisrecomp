#!/usr/bin/env python3
"""Compact ordered generated M68kStep catalogs without changing the step ABI.

Input lines are GROUP|directory|prefix in lookup-priority order. Operations must
use one common m68k_step_bind.h and compilation profile. Only the ordinary
generator's standalone function/descriptor format is accepted. Equal operation
bodies may share an existing exported symbol; no guest code is decoded here.
The generated metadata links against the ORIGINAL operation objects.

All opcode/extension descriptors, cycles and distinct per-PC variants remain.
Fetch is side-effect-free by the M68kStepBus contract. Effect flags qualify
register-only or context-bus-only operations; actual code identity belongs to
the runtime memory owner. No ROM knowledge, HLE, fast math or assembly.
"""
from __future__ import annotations

import argparse
import collections
import gzip
import hashlib
import json
from pathlib import Path
import re

IDENT = r"[A-Za-z_][A-Za-z_0-9]*"
FUNCTION = re.compile(r"^void (" + IDENT + r")\(M68kStepContext \*ctx\)\{\n(.*?)^\}\n", re.M | re.S)
COMMENTS = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
UNSAFE = re.compile(r'''["'#]|\b(?:static|extern|asm|__asm__|__func__|__FUNCTION__|__FILE__|__LINE__|__COUNTER__|__DATE__|__TIME__)\b|__builtin_''')
ENTRY = re.compile(r" \{0x([0-9A-Fa-f]+)u,\{([^}]*)\},(\d+),(\d+),(" + IDENT + r")\},")
BUILTINS = {"m68k_step_illegal", "m68k_step_unimplemented"}


TRACKED_HELPERS = {"m68k_read8", "m68k_read16", "m68k_read32", "m68k_write8", "m68k_write16", "m68k_write32",
                   "m68k_brief_index_value", "m68k_step_supervisor", "m68k_step_set_sr", "m68k_step_rte",
                   "m68k_step_stop", "m68k_step_reset_devices", "m68k_step_exception", "m68k_step_illegal",
                   "m68k_step_unimplemented"}


def register_only(body: str, *, tracked_bus: bool = False) -> bool:
    """Closed effect grammar, not an opcode/HLE guess. Unknown text is an exit.

    The accepted TU has only m68k_step_bind.h, whose g_cpu is ctx->state.regs.
    No calls, pointers, external identifiers, volatile/static storage or state
    outside registers/charge can occur. Guest branches and variable charge are
    allowed; the region still checks IRQ/trace/deadline boundaries each step.
    """
    code = COMMENTS.sub("", body)
    if UNSAFE.search(code) or re.search(r"\b(?:volatile|goto|switch|case|default)\b", code):
        return False
    code = re.sub(r"\bg_cpu\.(?:D|A|SR|PC|USP)\b", "REG", code)
    code = re.sub(r"\bctx->charge\b", "CHARGE", code)
    if tracked_bus:
        # Only the exact context argument to known runtime helpers is allowed.
        # Their writes, WAIT, exceptions and reset callbacks use the tracked bus.
        for helper in TRACKED_HELPERS:
            code = re.sub(r"\b" + helper + r"\(ctx\s*,", helper + "(", code)
            code = re.sub(r"\b" + helper + r"\(ctx\)", helper + "()", code)
    if re.search(r"->|\.|[&]\s*REG|\b(?:ctx|g_cpu)\b", code):
        return False
    # No helper calls, including apparently pure custom/HLE functions.
    helpers = TRACKED_HELPERS if tracked_bus else set()
    if any(name not in {"if", "for", "while", "sizeof"} | helpers for name in
           re.findall(r"\b([A-Za-z_]\w*)\s*\(", code)):
        return False
    types = r"(?:u?int(?:8|16|32|64)_t|unsigned|int|long|short|signed|size_t)"
    if re.search(r"\b" + types + r"\s*\*|\(\s*\*|\bvoid\s*\(\s*\*", code):
        return False
    locals_ = set(re.findall(r"\b" + types + r"\s+([A-Za-z_]\w*)", code))
    # The ordinary emitter uses comma declarations for arithmetic temporaries.
    locals_.update(re.findall(r",\s*(_[A-Za-z_]\w*)\s*=", code))
    allowed = locals_ | {"REG", "CHARGE", "if", "else", "for", "while", "do", "return", "sizeof",
                         "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int8_t", "int16_t", "int32_t", "int64_t",
                         "unsigned", "signed", "int", "long", "short", "size_t", "void"}
    # Remove integer literals before scanning names (including their C suffix).
    code = re.sub(r"\b(?:0[xX][0-9a-fA-F]+|[0-9]+)[uUlL]*\b", "0", code)
    return set(re.findall(r"\b[A-Za-z_]\w*\b", code)) <= allowed | helpers


class CatalogError(ValueError):
    pass


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def read_source(path: Path, sources: dict) -> str:
    raw = path.read_bytes()
    sources[str(path.resolve())] = digest(raw)
    return raw.decode("utf-8").replace("\r\n", "\n")


def operations(text: str, prefix: str, effects: dict | None = None):
    remainder = COMMENTS.sub("", FUNCTION.sub("", text)).strip()
    if remainder != '#include "m68k_step_bind.h"':
        raise CatalogError("operation translation unit has an unsupported prelude or body")
    for match in FUNCTION.finditer(text):
        symbol, body = match.groups()
        if not re.fullmatch(re.escape(prefix) + r"_at_[0-9A-Fa-f]{6}", symbol):
            raise CatalogError(f"unexpected generated operation: {symbol}")
        if effects is not None:
            effects[symbol] = 1 if register_only(body) else 2 if register_only(body, tracked_bus=True) else 0
        # Exact text, not algebra or alpha equivalence. Source-location, local
        # static and preprocessing effects must retain their original identity.
        yield symbol, None if UNSAFE.search(body) else digest(body.encode("utf-8"))


def entries(text: str, prefix: str, aliases: dict, code_map: str | None = None):
    if '_bind_image(' in text:
        metadata = re.search(r'M68kStepModule ' + re.escape(prefix) +
            r'_module=\{"' + re.escape(prefix) + r'",0x([0-9A-Fa-f]+)u,(\d+)u,0x[0-9A-Fa-f]+u,NULL,(\d+)\};', text)
        if metadata is None or code_map is None:
            raise CatalogError('bound module requires its build-tree instruction map')
        base, size, expected_count = (int(metadata[1], 16), int(metadata[2]), int(metadata[3]))
        guards = {}
        for line in code_map.splitlines():
            if not line or line.startswith('#'):
                continue
            kind, offset, raw = line.split()
            data = bytes.fromhex(raw)
            pc = base + int(offset, 16)
            if kind != 'rom' or pc in guards or len(data) % 2 or not data:
                raise CatalogError('invalid instruction map')
            guards[pc] = tuple(int.from_bytes(data[i:i+2], 'big') for i in range(0, len(data), 2))
        result, previous = [], -1
        for match in ENTRY.finditer(text):
            pc, count, cycles, symbol = int(match[1],16), int(match[3]), int(match[4]), match[5]
            words = guards.get(pc, ())
            if match[2] != '0' or pc <= previous or pc & 1 or not 1 <= count <= 11 or len(words) != count:
                raise CatalogError('invalid bound descriptor')
            if pc < base or pc + count*2 > base + size or not 1 <= cycles <= 65535:
                raise CatalogError('bound descriptor outside image/cycle range')
            if symbol not in aliases and symbol not in BUILTINS:
                raise CatalogError('bound descriptor operation is not qualified')
            result.append((pc, words, cycles, aliases.get(symbol, symbol)))
            previous = pc
        if len(result) != expected_count or {row[0] for row in result} != set(guards):
            raise CatalogError('bound instruction-map/descriptor sets differ')
        return result
    clean = COMMENTS.sub("", text).strip()
    start = '#include "' + prefix + '.h"'
    if not clean.startswith(start):
        raise CatalogError("unsupported generated module include")
    clean = clean[len(start):].lstrip()
    declaration = re.compile(r"extern void (" + IDENT + r")\(M68kStepContext \*\);\s*")
    position = 0
    while match := declaration.match(clean, position):
        position = match.end()
    begin = "static const M68kStepEntry entries[]={\n"
    if not clean.startswith(begin, position):
        raise CatalogError("unsupported generated entry array")
    lines = clean[position + len(begin):].splitlines()
    previous = -1
    result = []
    for index, line in enumerate(lines):
        if line == "};":
            tail = "\n".join(lines[index + 1:])
            pattern = (r'const M68kStepModule ' + re.escape(prefix) + r'_module=\{"' + re.escape(prefix) +
                       r'",(0x[0-9A-Fa-f]+|[0-9]+)u,(0x[0-9A-Fa-f]+|[0-9]+)u,'
                       r'0x[0-9A-Fa-f]+u,entries,sizeof entries/sizeof \*entries\};')
            identity = re.fullmatch(pattern, tail)
            if not identity:
                raise CatalogError("unsupported generated module identity/tail")
            base, size = (int(v, 0) for v in identity.groups())
            if not size or base + size > 0x1000000:
                raise CatalogError("invalid source module bounds")
            if any(pc < base or pc + len(words) * 2 > base + size for pc, words, _, _ in result):
                raise CatalogError("source descriptor outside module bounds")
            return result
        match = ENTRY.fullmatch(line)
        if not match:
            raise CatalogError(f"unsupported generated descriptor: {line[:120]}")
        pc = int(match[1], 16)
        words = tuple(int(v.strip(), 16) for v in match[2].split(","))
        count, cycles, symbol = int(match[3]), int(match[4]), match[5]
        if pc <= previous or pc & 1 or pc > 0xFFFFFF or len(words) != count or not 1 <= count <= 11:
            raise CatalogError("invalid descriptor PC/order/guard length")
        if not 1 <= cycles <= 65535 or any(not 0 <= word <= 65535 for word in words):
            raise CatalogError("invalid descriptor cycles/word")
        if symbol not in aliases and symbol not in BUILTINS:
            raise CatalogError(f"operation missing from qualified translation units: {symbol}")
        previous = pc
        result.append((pc, words, cycles, aliases.get(symbol, symbol)))
    raise CatalogError("unterminated generated entry array")


def compact(catalog_list: Path, output: Path, *, parts: int = 32, chunk_entries: int = 16384) -> dict:
    if parts < 1 or chunk_entries < 1:
        raise CatalogError("parts and chunk entries must be positive")
    output.mkdir(parents=True, exist_ok=True)
    groups = collections.OrderedDict()
    sources, canonical, symbols, module_rows, effects = {}, {}, set(), [], {}
    input_raw = catalog_list.read_bytes()
    catalogs = []
    for line in input_raw.decode("utf-8").splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        group, directory, prefix = line.split("|")
        if not re.fullmatch(r"[A-Z][A-Z0-9_]*", group) or not re.fullmatch(IDENT, prefix):
            raise CatalogError("invalid group or prefix")
        catalogs.append((group, Path(directory).resolve(strict=True), prefix))
        groups.setdefault(group, {"seen": set(), "variants": {}, "input_entries": 0})
    if not catalogs:
        raise CatalogError("empty catalog list")
    alias_path = output / "native_catalog_aliases.jsonl.gz"
    with alias_path.open("wb") as raw_aliases, gzip.GzipFile(fileobj=raw_aliases, mode="wb", mtime=0) as audit:
        for group, directory, prefix in catalogs:
            aliases = {}
            for part in range(parts):
                path = directory / f"{prefix}_part{part:02d}.c"
                for symbol, body_hash in operations(read_source(path, sources), prefix, effects):
                    if symbol in symbols:
                        raise CatalogError(f"duplicate exported operation: {symbol}")
                    symbols.add(symbol)
                    target = canonical.setdefault(body_hash, symbol) if body_hash else symbol
                    aliases[symbol] = target
                    audit.write((json.dumps([symbol, target, body_hash], separators=(",", ":")) + "\n").encode())
            module_text = read_source(directory / f"{prefix}_module.c", sources)
            code_map = (read_source(directory / f"{prefix}_code.map", sources)
                        if '_bind_image(' in module_text else None)
            module = entries(module_text, prefix, aliases, code_map)
            state = groups[group]
            state["input_entries"] += len(module)
            for record in module:
                if record not in state["seen"]:
                    state["seen"].add(record)
                    state["variants"].setdefault(record[0], []).append(record)
            module_rows.append({"group": group, "prefix": prefix, "entries": len(module)})
            if len(module_rows) % 16 == 0:
                print(f"Qualified {len(module_rows)} generated catalogs", flush=True)
    generated, declarations, macros, stats = [], [], [], {}
    for group, state in groups.items():
        if not state["seen"]:
            raise CatalogError(f"group {group} has no descriptors")
        # Each shard has at most one entry per PC. Variant-major traversal keeps
        # the ORIGINAL priority at every PC even when shards cover many images.
        ordered = sorted(state["variants"].items())
        modules = []
        effect_modules = []
        for variant in range(max((len(v) for _, v in ordered), default=0)):
            layer = [v[variant] for _, v in ordered if variant < len(v)]
            for begin in range(0, len(layer), chunk_entries):
                records = layer[begin:begin + chunk_entries]
                name = f"genesis_catalog_{group.lower()}_{len(modules):04d}"
                path = output / f"{name}.c"
                with path.open("w", encoding="utf-8", newline="\n") as stream:
                    stream.write('/* Generated guarded metadata; operation bodies remain in their qualified objects. */\n#include "m68k_step.h"\n')
                    for target in sorted({r[3] for r in records} - BUILTINS):
                        stream.write(f"extern void {target}(M68kStepContext *);\n")
                    stream.write("static M68kStepEntry entries[]={\n")
                    for pc, words, cycles, target in records:
                        stream.write(f" {{0x{pc:06X}u,{{0}},{len(words)},{cycles},{target}}},\n")
                    stream.write('};\nM68kStepModule ' + name + '_module={"' + name + '",0u,0x1000000u,0u,NULL,sizeof entries/sizeof *entries};\n')
                    stream.write(f'static unsigned char bound[{len(records)}];static size_t bound_count;\n')
                    stream.write(f'int {name}_bind_entry(size_t index,const uint8_t *bytes,size_t size){{\n'
                        ' if(index>=sizeof entries/sizeof *entries||!bytes||size!=(size_t)entries[index].word_count*2)return 0;\n'
                        ' for(unsigned w=0;w<entries[index].word_count;++w)entries[index].words[w]=(uint16_t)(((unsigned)bytes[w*2]<<8)|bytes[w*2+1]);\n'
                        ' if(!bound[index]){bound[index]=1;++bound_count;}\n'
                        f' if(bound_count==sizeof entries/sizeof *entries){name}_module.entries=entries;return 1;\n}}\n')
                    stream.write('const uint8_t ' + name + '_register_effects[]={\n' +
                                 ','.join(str(effects.get(r[3], 0)) for r in records) + '\n};\n')
                generated.append(path)
                # Private build evidence only, never a compiled word table or
                # package resource. Callers bind from verified original inputs.
                code_path = output / f'{name}_code.map'
                code_path.write_text('# Compact instruction identities; build data only\n' +
                    ''.join(f'rom {pc:06X} ' + ''.join(f'{word:04X}' for word in words) + '\n'
                            for pc, words, _, _ in records), encoding='ascii')
                generated.append(code_path)
                modules.append(name + "_module")
                declarations.append("extern M68kStepModule " + name + "_module;")
                declarations.append(f'int {name}_bind_entry(size_t,const uint8_t *,size_t);')
                declarations.append("extern const uint8_t " + name + "_register_effects[];")
                effect_modules.append("{&" + name + "_module," + name + "_register_effects}")
        macros.append("#define GENESIS_CATALOG_" + group + "_MODULES " + ",".join("&" + n for n in modules))
        macros.append("#define GENESIS_CATALOG_" + group + "_EFFECT_MODULES " + ",".join(effect_modules))
        stats[group] = {"input_entries": state["input_entries"], "unique_entries": len(state["seen"]), "output_modules": len(modules),
                        "register_only_entries": sum(bool(effects.get(r[3], 0) & 1) for r in state['seen']),
                        "tracked_bus_entries": sum(bool(effects.get(r[3], 0) & 2) for r in state['seen'])}
    header = output / "native_catalog_registry.h"
    header.write_text('#ifndef GENESIS_NATIVE_CATALOG_REGISTRY_H\n#define GENESIS_NATIVE_CATALOG_REGISTRY_H\n#include "m68k_step.h"\n#define GENESIS_CATALOG_HAS_EFFECTS 1\n' + "\n".join(declarations + macros) + "\n#endif\n", encoding="utf-8", newline="\n")
    generated.append(header)
    manifest = {"schema": "M68kStepCompactCatalog1", "generator_sha256": digest(Path(__file__).read_bytes()),
                "catalog_list_sha256": digest(input_raw), "groups": stats, "modules": module_rows,
                "input_sources": sources, "outputs": {p.name: digest(p.read_bytes()) for p in generated},
                "alias_map_sha256": digest(alias_path.read_bytes()), "operation_equivalence": "exact body text; unsafe bodies retain symbol identity"}
    cmake = output / "native_catalog_sources.cmake"
    cmake.write_text('set(GENESIS_COMPACT_CATALOG_SOURCES\n' + "".join('  "${CMAKE_CURRENT_LIST_DIR}/' + p.name + '"\n' for p in generated if p.suffix == ".c") + ')\n', encoding="utf-8", newline="\n")
    manifest["outputs"][cmake.name] = digest(cmake.read_bytes())
    (output / "native_catalog_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--catalog-list", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        result = compact(args.catalog_list, args.output)
    except (OSError, UnicodeError, ValueError) as error:
        parser.exit(1, f"Catalog compaction refused: {error}\n")
    print(json.dumps(result["groups"], indent=2))


if __name__ == "__main__":
    main()
