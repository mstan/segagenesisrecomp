"""Describe runtime ROM tables without embedding their contents in a program."""
import importlib.util
from pathlib import Path


def listing_layout(listing):
    path = Path(__file__).resolve().parents[1] / 'sonic_disassembly.py'
    spec = importlib.util.spec_from_file_location('clone_listing', path)
    disasm = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(disasm)
    labels, code = {}, set()
    for line in listing.read_text(encoding='utf-8', errors='replace').splitlines():
        row = disasm.ROW.match(line)
        if not row:
            continue
        pc, body = int(row[1], 16), row[2]
        label = disasm.LABEL.match(body)
        if label:
            if label[1] in labels and labels[label[1]] != pc:
                raise ValueError('Ambiguous sound table label: ' + label[1])
            labels[label[1]] = pc
        emit = disasm.EMIT.match(body)
        mnemonic = disasm.INLINE_LABELS.sub('', body[emit.start(2):]).split()[0] if emit else ''
        if emit and disasm.M68K.fullmatch(mnemonic):
            code.update(range(pc, pc + len(bytes.fromhex(emit[1]))))
    return labels, code


def integer(value, name, low=0, high=0xFFFFFFFF):
    if type(value) is not int or not low <= value <= high:
        raise ValueError('Invalid runtime sound table ' + name)
    return value


def compile_bindings(profile, listing, payload_size, header_size):
    labels, code = listing_layout(listing)
    declared = profile.get('runtime_tables', [])
    names = [table['label'] for table in declared]
    if len(names) != len(set(names)):
        raise ValueError('Duplicate runtime sound table binding')
    for required in ('FMFrequencies', 'PSGFrequencies'):
        if required in labels and required not in names:
            raise ValueError('Sound program requires a runtime ROM table binding: ' + required)
    base = profile['load_address']
    bindings, occupied = [], set()
    for table in declared:
        if table['label'] not in labels or not table.get('segments'):
            raise ValueError('Missing runtime sound table label or segments: ' + table['label'])
        cursor = labels[table['label']] - base
        for segment in table['segments']:
            kinds = [key for key in ('bytes', 'words', 'zero_bytes') if key in segment]
            if len(kinds) != 1:
                raise ValueError('Sound table segment requires exactly one copy, word or zero extent')
            kind = kinds[0]
            count = integer(segment[kind], 'extent', 1)
            size = count * 2 if kind == 'words' else count
            if not header_size <= cursor < cursor + size <= payload_size:
                raise ValueError('Runtime sound table exceeds program data bounds')
            area = set(range(cursor, cursor + size))
            if occupied.intersection(area) or any(base + at in code for at in area):
                raise ValueError('Runtime sound table overlaps software instructions or another table')
            occupied.update(area)
            common = {'destination': cursor, 'bytes': size}
            if kind == 'zero_bytes':
                bindings.append({'kind': 'zero', **common})
            else:
                source = integer(segment['rom_offset'], 'source offset')
                if source + size > 0x100000000:
                    raise ValueError('Runtime sound table source extent overflows')
                if kind == 'bytes':
                    bindings.append({'kind': 'copy', 'source': source, **common})
                else:
                    multiplier = integer(segment.get('multiplier', 1), 'multiplier', 1)
                    divisor = integer(segment.get('divisor', 1), 'divisor', 1)
                    clamp = integer(segment.get('clamp', 65535), 'clamp', 0, 65535)
                    order = segment.get('byte_order', 'big')
                    if order not in ('big', 'little'):
                        raise ValueError('Unknown runtime sound table byte order')
                    cycle = integer(segment.get('cycle_words', 0), 'source cycle')
                    bias = integer(segment.get('index_bias', 0), 'index bias', -0x80000000, 0x7FFFFFFF)
                    mask = integer(segment.get('index_mask', 0xFFFFFFFF), 'index mask')
                    shift = integer(segment.get('cycle_or_shift', 32), 'cycle shift', 0, 32)
                    if shift != 32 and not cycle:
                        raise ValueError('Runtime sound table octave shift requires a source cycle')
                    adjustments = {int(index): integer(value, 'adjustment', -0x80000000, 0x7FFFFFFF)
                                   for index, value in segment.get('adjustments', {}).items()}
                    if any(not 0 <= index < count for index in adjustments):
                        raise ValueError('Runtime sound table adjustment index exceeds its segment')
                    start = 0
                    while start < count:
                        add = adjustments.get(start, 0)
                        end = start + 1
                        while end < count and adjustments.get(end, 0) == add:
                            end += 1
                        bindings.append({'kind': 'words', 'destination': cursor + start * 2,
                            'source': source, 'bytes': (end - start) * 2,
                            'multiplier': multiplier, 'divisor': divisor, 'add': add, 'clamp': clamp,
                            'little_endian': int(order == 'little'), 'first_index': start,
                            'cycle_words': cycle, 'index_bias': bias, 'index_mask': mask,
                            'cycle_or_shift': shift})
                        start = end
            cursor += size
    return bindings


def masked(payload, bindings):
    transport = bytearray(payload)
    for binding in bindings:
        start, size = binding['destination'], binding['bytes']
        if not 0 <= start < start + size <= len(transport):
            raise ValueError('Cached runtime sound table is outside its program')
        transport[start:start + size] = bytes(size)
    return bytes(transport)


def c_bindings(symbol, bindings):
    if not bindings:
        return ''
    text = '#include "sound/clone_driver_runtime.h"\n'
    text += 'static const GenesisCloneRuntimeBinding ' + symbol + '_runtime_tables[] = {\n'
    for item in bindings:
        fields = ['GENESIS_CLONE_BIND_' + item['kind'].upper()]
        fields += [str(item.get(key, default)) for key, default in (
            ('destination', 0), ('source', 0), ('bytes', 0), ('multiplier', 1),
            ('divisor', 1), ('add', 0), ('clamp', 65535), ('little_endian', 0),
            ('first_index', 0), ('cycle_words', 0), ('index_bias', 0),
            ('index_mask', 0xFFFFFFFF), ('cycle_or_shift', 32))]
        text += '    {' + ','.join(fields) + '},\n'
    text += '};\nstatic inline int ' + symbol + '_bind_runtime(\n'
    text += '    uint8_t *program,size_t bytes,const uint8_t *source,size_t source_bytes)\n{\n'
    text += '    return genesis_clone_bind_runtime(program,bytes,source,source_bytes,\n'
    text += '        ' + symbol + '_runtime_tables,sizeof ' + symbol + '_runtime_tables/sizeof '
    text += symbol + '_runtime_tables[0]);\n}\n'
    return text
