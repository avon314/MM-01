"""Per-object flash/RAM breakdown from a GNU ld map file (docs/TLS_RAM_Audit.md).
usage: python map_breakdown.py <file.map> [--all]
   e.g. python tools/mem/map_breakdown.py TFW1_BMS_SERVER_R1/Debug/TFW1_BMS_SERVER_R1.map
Flash = .text/.rodata (+ .data init image); RAM = .data + .bss/COMMON.
Only the input sections inside the output sections .text .. .stack are counted, so
the totals match arm-none-eabi-size (text + data, bss)."""
import re
import sys
from collections import defaultdict

path = sys.argv[1]
show_all = '--all' in sys.argv
lines = open(path, encoding='utf-8', errors='replace').read().splitlines()
start = next(i for i, l in enumerate(lines) if re.match(r'^\.text\s+0x', l))
end = next(i for i, l in enumerate(lines) if re.match(r'^\.stack\s+0x', l))

rx_full = re.compile(r'^ (\.[\w.\-$]+|COMMON)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(.+)$')
rx_name = re.compile(r'^ (\.[\w.\-$]+|COMMON)\s*$')
rx_cont = re.compile(r'^\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(.+)$')

text = defaultdict(int); data = defaultdict(int); bss = defaultdict(int)
pending = None
for l in lines[start:end]:
    m = rx_full.match(l)
    if m:
        sec, addr, size, obj = m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4).strip()
    else:
        m = rx_name.match(l)
        if m:
            pending = m.group(1)
            continue
        m = rx_cont.match(l)
        if not (m and pending):
            pending = None
            continue
        sec, addr, size, obj = pending, int(m.group(1), 16), int(m.group(2), 16), m.group(3).strip()
        pending = None
    if size == 0 or addr == 0 or '(' not in obj and not obj.endswith('.o'):
        continue
    mm = re.search(r'([^/\\]+\.a)\(([^)]+)\)', obj)
    key = '%s:%s' % (mm.group(1), mm.group(2)) if mm else re.split(r'[/\\]', obj)[-1]
    if sec.startswith(('.text', '.rodata', '.ARM')):
        text[key] += size
    elif sec.startswith('.data'):
        data[key] += size
    elif sec.startswith(('.bss', 'COMMON')):
        bss[key] += size


def group(k):
    if k.startswith('libmbedtls41.a:'):
        o = k.split(':', 1)[1]
        n = o.split('_', 1)[1] if '_' in o else o
        for pfx, g in (('ssl', 'mbedtls: TLS (ssl_*)'), ('x509', 'mbedtls: X.509'),
                       ('pk', 'crypto: PK (pk*)'), ('psa_crypto', 'crypto: PSA core'),
                       ('p256', 'crypto: p256-m ECC'), ('bignum', 'crypto: bignum/RSA'),
                       ('rsa', 'crypto: bignum/RSA'), ('asn1', 'crypto: ASN.1/OID'),
                       ('oid', 'crypto: ASN.1/OID'), ('aes', 'crypto: AES/GCM'),
                       ('gcm', 'crypto: AES/GCM'), ('cipher', 'crypto: AES/GCM'),
                       ('block_cipher', 'crypto: AES/GCM'), ('sha', 'crypto: SHA-256/MD/HMAC'),
                       ('md', 'crypto: SHA-256/MD/HMAC'), ('hmac', 'crypto: SHA-256/MD/HMAC'),
                       ('ctr_drbg', 'crypto: DRBG/entropy'), ('entropy', 'crypto: DRBG/entropy'),
                       ('memory_buffer', 'crypto: pool allocator'), ('debug', 'mbedtls: debug'),
                       ('error', 'mbedtls: error strings')):
            if n.startswith(pfx):
                return g
        return 'crypto/mbedtls: other'
    if k.endswith('.a') or '.a:' in k:
        return 'libc/libgcc/libm'
    low = k.lower()
    for pfx, g in (('tls_', 'app: TLS glue'), ('net_xport', 'app: TLS glue'), ('https_client', 'app: HTTPS client'),
                   ('url_parse', 'app: HTTPS client'), ('factory_cmd', 'app: TLS glue'),
                   ('int_flash', 'app: TLS glue'), ('newlib_lock', 'app: RTOS'),
                   ('freertos', 'FreeRTOS'), ('lwip', 'lwIP'), ('heap_', 'FreeRTOS')):
        if pfx in low:
            return g
    return 'app: other'


keys = set(text) | set(data) | set(bss)
G = defaultdict(lambda: [0, 0, 0])
for k in keys:
    g = group(k)
    G[g][0] += text[k] + data[k]; G[g][1] += data[k]; G[g][2] += bss[k]
print('%-30s %8s %8s %8s' % ('group', 'flash', 'data', 'bss'))
for g, (t, d, b) in sorted(G.items(), key=lambda x: -(x[1][0])):
    print('%-30s %8d %8d %8d' % (g, t, d, b))
print('%-30s %8d %8d %8d' % ('TOTAL', sum(v[0] for v in G.values()), sum(v[1] for v in G.values()),
                              sum(v[2] for v in G.values())))
print()
print('Top RAM objects:')
for k in sorted(keys, key=lambda k: -(data[k] + bss[k]))[:15]:
    print('  %-60s data %6d bss %6d' % (k, data[k], bss[k]))
if show_all:
    print('\nTop flash objects:')
    for k in sorted(keys, key=lambda k: -(text[k] + data[k]))[:40]:
        print('  %-60s %7d' % (k, text[k] + data[k]))
