#!/usr/bin/env python3
"""将 hosts 或域名列表编译为 ESP32-S2 固件使用的 CADB v1 文件。

20 字节头部为魔数 CADB、版本号、哈希宽度、4 字节记录数、4 字节 Bloom 位数、
1 字节探测次数及 5 个保留字节。随后是向上取整的 Bloom 字节和升序 40 位哈希表。
数值均为小端序。省略来源时使用 StevenBlack 和 HaGeZi Light。
"""
from array import array
import sys, os, math, urllib.request, argparse, tempfile

HASH_BYTES = 5                          # 40 位，必须与固件一致
MASK = (1 << (HASH_BYTES * 8)) - 1
FNV_OFFSET = 0xcbf29ce484222325
FNV_PRIME  = 0x100000001b3
U64 = (1 << 64) - 1
MAGIC = b'CADB'
VERSION = 1
HEADER_SIZE = 20

DEFAULT_BLOOM_BITS = 1 << 20            # 128 KiB

DEFAULT_SOURCES = [
    'https://raw.githubusercontent.com/StevenBlack/hosts/master/hosts',
    'https://raw.githubusercontent.com/hagezi/dns-blocklists/main/wildcard/light-onlydomains.txt',
]

def fnv64(b: bytes) -> int:
    """完整的 64 位 FNV-1a 哈希，用于 Bloom 双重哈希。"""
    h = FNV_OFFSET
    for c in b:
        h = ((h ^ c) * FNV_PRIME) & U64
    return h

def fnv40(b: bytes) -> int:
    """截取低 40 位用于排序后的主表。"""
    return fnv64(b) & MASK

def norm(d: str) -> str:
    d = d.strip().lower().lstrip('*').lstrip('.').rstrip('.')
    return d[4:] if d.startswith('www.') else d

def read_source(src: str) -> str:
    if os.path.exists(src):
        with open(src, encoding='utf-8', errors='ignore') as source:
            return source.read()
    print(f'  正在下载 {src} ...', file=sys.stderr)
    with urllib.request.urlopen(src, timeout=180) as source:
        return source.read().decode('utf-8', 'ignore')

def optimal_k(num_items: int, bloom_bits: int) -> int:
    if num_items == 0 or bloom_bits == 0:
        return 0
    k = round((bloom_bits / num_items) * math.log(2))
    return max(1, min(k, 30))

def bloom_positions(h64: int, bloom_bits: int, k: int):
    """双重哈希公式为 g_i = (h1 + i * h2) % m."""
    h1 = h64 & 0xFFFFFFFF
    h2 = (h64 >> 32) & 0xFFFFFFFF
    if h2 == 0:
        h2 = 0xFFFFFFFF
    for i in range(k):
        yield (h1 + i * h2) % bloom_bits

def main():
    ap = argparse.ArgumentParser(description='构建 ESP32-S2 使用的 blocklist.bin')
    ap.add_argument('out', nargs='?', default='blocklist.bin', help='输出文件')
    ap.add_argument('sources', nargs='*', help='本地文件或 URL，默认使用 StevenBlack 和 HaGeZi Light')
    ap.add_argument('--bloom-bits', type=int, default=DEFAULT_BLOOM_BITS,
                    help=f'Bloom 位数，默认为 {DEFAULT_BLOOM_BITS} 位，即 128 KiB')
    ap.add_argument('--no-bloom', action='store_true', help='省略 Bloom 过滤器')
    args = ap.parse_args()

    sources = args.sources if args.sources else DEFAULT_SOURCES
    bloom_bits = 0 if args.no_bloom else args.bloom_bits

    if not args.no_bloom and not 1 <= bloom_bits <= 16777216:
        ap.error("Bloom 位数必须为 1..16777216；禁用请使用 --no-bloom")
    domains = set()
    for src in sources:
        try:
            data = read_source(src)
        except Exception as e:
            ap.exit(1, f'读取来源失败，保留旧输出：{src}: {e}\n')
        for line in data.splitlines():
            line = line.split('#', 1)[0].strip()
            if not line or line[0] in '!/':
                continue
            parts = line.split()
            d = parts[1] if len(parts) >= 2 and parts[0] in ('0.0.0.0','127.0.0.1','::1','::') \
                else parts[0] if len(parts) == 1 else None
            if d:
                d = norm(d)
                if '.' in d and ' ' not in d:
                    domains.add(d)

    if not domains:
        ap.exit(1, "来源没有有效域名，保留旧输出\n")

    # 每个域名只算一次 FNV。只有实际冲突的键需要域名列表。
    source_count = len(domains)
    first = {}
    collisions = {}
    full_hashes = array('Q')
    for domain in domains:
        full = fnv64(domain.encode())
        if bloom_bits:
            full_hashes.append(full)
        key = full & MASK
        if key in first:
            collisions.setdefault(key, [first[key]]).append(domain)
        else:
            first[key] = domain
    uniq_hashes = sorted(first)
    num_hashes = len(uniq_hashes)
    del first, domains, data

    # 即使两个域名的低 40 位相同，也要将各自的完整哈希放入 Bloom。
    k = optimal_k(num_hashes, bloom_bits)
    bloom_bytes = bytearray((bloom_bits + 7) // 8)
    for full in full_hashes:
        for pos in bloom_positions(full, bloom_bits, k):
            bloom_bytes[pos >> 3] |= 1 << (pos & 7)

    # 临时文件与目标同目录，全部写完并关闭后再替换。
    out_dir = os.path.dirname(os.path.abspath(args.out))
    fd, staged = tempfile.mkstemp(prefix='.blocklist-', dir=out_dir)
    try:
        with os.fdopen(fd, 'wb') as f:
            header = bytearray(HEADER_SIZE)
            header[0:4] = MAGIC
            header[4] = VERSION
            header[5] = HASH_BYTES
            header[6:10] = num_hashes.to_bytes(4, 'little')
            header[10:14] = bloom_bits.to_bytes(4, 'little')
            header[14] = k
            f.write(header)
            if bloom_bytes:
                f.write(bloom_bytes)
            for h in uniq_hashes:
                f.write(h.to_bytes(HASH_BYTES, 'little'))

        os.replace(staged, args.out)
    except BaseException:
        if os.path.exists(staged):
            os.unlink(staged)
        raise

    blob_size = HEADER_SIZE + len(bloom_bytes) + num_hashes * HASH_BYTES
    bloom_kb = len(bloom_bytes) / 1024
    fpr = 0.0
    if bloom_bits > 0 and k > 0 and num_hashes > 0:
        fpr = (1 - math.exp(-k * num_hashes / bloom_bits)) ** k

    print(f'来源域名 {source_count:,} 条')
    print(f'主表记录 {num_hashes:,} 条，每条 {HASH_BYTES} 字节')
    print(f'低 40 位相同的哈希组 {len(collisions):,} 个')
    if collisions:
        coll_path = args.out + '.collisions.txt'
        with open(coll_path, 'w', encoding='utf-8') as cf:
            for h, doms in sorted(collisions.items()):
                doms.sort()
                cf.write(f'0x{h:010x}: {", ".join(doms)}\n')
        print(f'  明细见 {coll_path}')
    print(f'Bloom 过滤器 {bloom_kb:.0f} KiB，k={k}，估算误报率 {fpr:.1%}')
    print(f'生成 {args.out}，共 {blob_size:,} 字节（{blob_size/1024/1024:.2f} MiB）')
    print(f'单次二分查找最多读取 {num_hashes.bit_length()} 次，Bloom 排除时无需读取主表')

if __name__ == '__main__':
    main()
