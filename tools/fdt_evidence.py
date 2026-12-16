"""Read FDT evidence and compare properties without compiling a kernel."""
import hashlib
import json
import re
import struct


def parse(data):
    if len(data) < 40:
        raise ValueError("Truncated FDT header")
    magic, total, off, strings, reserve, version, compatible, cpu, string_size, struct_size = struct.unpack_from(">10I", data)
    if magic != 0xd00dfeed or total > len(data) or version < 17:
        raise ValueError("Unsupported FDT header")
    end, string_end = off + struct_size, strings + string_size
    if end > total or string_end > total:
        raise ValueError("FDT section outside declared bounds")
    nodes, stack = {}, []
    while off + 4 <= end:
        token, = struct.unpack_from(">I", data, off)
        off += 4
        if token == 1:
            stop = data.index(0, off, end)
            stack.append(data[off:stop].decode())
            off = (stop + 4) & ~3
            nodes["/" + "/".join(stack[1:])] = {}
        elif token == 2:
            if not stack:
                raise ValueError("Unbalanced FDT node")
            stack.pop()
        elif token == 3:
            if not stack or off + 8 > end:
                raise ValueError("Invalid FDT property")
            size, name_offset = struct.unpack_from(">II", data, off)
            off += 8
            if off + size > end or strings + name_offset >= string_end:
                raise ValueError("FDT property outside section bounds")
            stop = data.index(0, strings + name_offset, string_end)
            name = data[strings + name_offset:stop].decode()
            nodes["/" + "/".join(stack[1:])][name] = data[off:off + size]
            off = (off + size + 3) & ~3
        elif token == 9:
            if stack:
                raise ValueError("Unclosed FDT nodes")
            return nodes
        elif token != 4:
            raise ValueError("Unknown FDT token")
    raise ValueError("Missing FDT end token")


def canonical(nodes):
    phandles = {}
    for path, props in nodes.items():
        for key in ("phandle", "linux,phandle"):
            if key in props:
                number, = struct.unpack(">I", props[key])
                if number in phandles and phandles[number] != path:
                    raise ValueError("Duplicate phandle identity")
                phandles[number] = path
    rows = []
    for path, props in sorted(nodes.items()):
        if path.startswith("/__"):
            continue
        for key, value in sorted(props.items()):
            if key in ("phandle", "linux,phandle"):
                continue
            # Match the already validated 4.9 comparison policy. Other values,
            # including clock argument cells, remain byte-exact in this gate.
            if key.endswith("-supply") or key == "interrupt-parent" or re.fullmatch(r"pinctrl-[0-9]+", key):
                if len(value) % 4:
                    raise ValueError("Malformed reference property")
                cells = struct.unpack(">" + "I" * (len(value) // 4), value)
                result = {"references": [phandles.get(x, x) for x in cells]}
            else:
                result = {"bytes": value.hex()}
            rows.append([path, key, result])
    return rows


def summary(nodes):
    rows = canonical(nodes)
    return {"properties": len(rows),
            "sha256": hashlib.sha256(json.dumps(rows, separators=(",", ":")).encode()).hexdigest()}


def reservations(data):
    if len(data) < 40:
        raise ValueError("Truncated FDT reserve map")
    offset = struct.unpack_from(">I", data, 16)[0]
    total = struct.unpack_from(">I", data, 4)[0]
    result = []
    while offset + 16 <= min(total, len(data)):
        address, size = struct.unpack_from(">QQ", data, offset)
        offset += 16
        if address == size == 0:
            return result
        result.append({"address": address, "size": size})
    raise ValueError("Unterminated FDT reserve map")
