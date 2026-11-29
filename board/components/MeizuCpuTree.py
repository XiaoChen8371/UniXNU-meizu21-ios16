"""Build CPU/PSCI ADT entries from this phone's saved hardware tree."""
import struct
from unixnu.devicetree import read_fdt, node

def cpu_tree(source, count):
    tree = read_fdt(source.read_bytes())
    cpus = next(n for n in tree.walk() if n.name == 'cpus')
    entries = sorted((n for n in cpus.children if n.properties.get('device_type') == b'cpu\0'),
                     key=lambda n: n.cells('reg'))
    affinities = [int.from_bytes(n.properties['reg'], 'big') for n in entries]
    if affinities != [i * 0x100 for i in range(8)]:
        raise ValueError('Meizu CPU affinities do not match the native PSCI driver')
    psci = next(n for n in tree.walk() if 'arm,psci-1.0' in n.strings('compatible'))
    if psci.strings('method') != ['smc'] or count not in (1, 8):
        raise ValueError('Unsupported CPU count or PSCI conduit')
    u32 = lambda v: struct.pack('<I', v)
    result = []
    for i, entry in enumerate(entries[:count]):
        result.append(node('cpu%d' % i, [
            ('reg', u32(affinities[i])), ('state', b'running\0' if i == 0 else b'waiting\0'),
            ('device_type', b'cpu\0'), ('compatible', entry.properties['compatible']),
            ('timebase-frequency', u32(19200000)),
            # Preserve the working single-core tree's nominal metadata.
            # This is not an EPSS clock request or a measured core frequency.
            ('clock-frequency', u32(1000000000)),
            ('cluster-type', u32(ord('E' if i < 2 else 'P'))),
        ]))
    return node('cpus', children=result), node('psci', [
        ('compatible', b'arm,psci-1.0\0'), ('method', b'smc\0')])
