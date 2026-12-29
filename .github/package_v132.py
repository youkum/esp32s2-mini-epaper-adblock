"""封装 v1.3.2 正式版，沿用已经核验的第 9 次构建和上版许可材料。"""
import hashlib
import json
import os
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

project = Path('3.98/merged-adblock-epd')
build = Path(os.getenv('PLATFORMIO_BUILD_DIR', project / '.pio/build')) / 's2mini'
work = Path(os.environ['RUNNER_TEMP'])
out = work / 'ready' / 'distribution'
out.mkdir(parents=True)
base = 'https://github.com/youkum/esp32s2-mini-epaper-adblock'
notes = Path('docs/releases/v1.3.2.md').read_text(encoding='utf8')


def sha(data):
    return hashlib.sha256(data).hexdigest()


def verify(data, expected):
    if sha(data) != expected:
        raise ValueError('文件与已核对的 SHA-256 不符，停止发布')


# 仅从校验过的构建包取指定镜像，避免混入其他构建的 LittleFS。
ci = work / 'ci-firmware.zip'
verify(ci.read_bytes(), '7c9076e104aa367529783fde35aabee44680d31d39d275b6a6eca5b898f3d35d')
with ZipFile(ci) as source:
    images = {name: source.read(name) for name in ('firmware.bin', 'firmware-merged.bin', 'littlefs.bin')}
images['blocklist.bin'] = (project / 'data/blocklist.bin').read_bytes()
for name, data in images.items():
    if sha(data) not in notes:
        raise ValueError(f'{name} 摘要与正式版说明不符')
    (out / name).write_bytes(data)

merged = images['firmware-merged.bin']
parts = {0x1000: ('bootloader.bin', (build / 'bootloader.bin').read_bytes()),
         0x8000: ('partitions.bin', (build / 'partitions.bin').read_bytes()),
         0xe000: ('boot_app0.bin', merged[0xe000:0x10000]),
         0x10000: ('firmware.bin', images['firmware.bin']),
         0x250000: ('littlefs.bin', images['littlefs.bin'])}
with ZipFile(out / 'esp32s2-flash-v1.3.2.zip', 'w', ZIP_DEFLATED) as z:
    for offset, (name, data) in parts.items():
        if not data or merged[offset:offset + len(data)] != data:
            raise ValueError(f'{name} 与合成镜像不一致')
        z.writestr(name, data)
    args = ' '.join(f'{offset:#x} {name}' for offset, (name, _) in parts.items())
    z.writestr('README.txt', '仅限 ESP32-S2 mini 首次部署或重新初始化。会覆盖应用及文件系统，先备份配置。\n'
               '已有设备保留配置升级请通过 Web OTA 只上传 firmware.bin。\n'
               '在解压目录执行，使用 esptool 4.9.0，COM3 替换为实际端口。\n'
               'python -m esptool --chip esp32s2 --port COM3 write_flash ' + args + '\n')

# 只有重编应用完全一致时，才附上对应的 ELF 和目标文件。
if (build / 'firmware.bin').read_bytes() == images['firmware.bin']:
    with ZipFile(out / 'esp32s2-debug-v1.3.2.zip', 'w', ZIP_DEFLATED) as z:
        for path in [build / 'firmware.elf', build / 'firmware.map', *sorted((build / 'src').glob('*.o'))]:
            z.write(path, path.relative_to(build))
        for name in ('platformio.ini', 'partitions.csv'):
            z.write(project / name, name)

previous = work / 'previous-docs.zip'
verify(previous.read_bytes(), '43e5fdc4758512fb57d8f350d035fcb4da4c02bf9a198af481a3703a2743dda7')
with ZipFile(previous) as old, ZipFile(out / 'release-docs-v1.3.2.zip', 'w', ZIP_DEFLATED) as z:
    for entry in json.loads(old.read('licenses/SOURCES.json')):
        verify(old.read(entry['file']), entry['sha256'])
    for name in old.namelist():
        if name.startswith('licenses/'):
            z.writestr(name, old.read(name))
    for path in [*sorted(Path('.').glob('*.md')), Path('LICENSE'), *sorted(Path('docs').rglob('*.md')),
                 project / 'README.md', project / 'AGENTS.md', project / 'partitions.csv',
                 project / 'src/config.h', project / 'tools/dns_probe.py']:
        z.write(path)

metadata = {
    'tag': 'v1.3.2', 'commit': os.environ['GITHUB_SHA'],
    'build_commit': 'dd65f63c742a0beddaaf7055c2facb71d5974d3b',
    'build_url': base + '/actions/runs/52434169992', 'target': 'ESP32-S2 mini 4 MB Flash / 2 MB PSRAM',
    'platformio': '6.2.0', 'espressif32': '6.12.0', 'arduino_esp32': '2.0.17', 'esptool': '4.9.0',
    'hardware_test': '本版尚未真机验收', 'flash_offsets': {name: hex(offset) for offset, (name, _) in parts.items()},
    'files': {f.name: {'bytes': f.stat().st_size, 'sha256': sha(f.read_bytes())} for f in sorted(out.iterdir())}
}
(out / 'release-metadata.json').write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
sums = ''.join(f'{sha(f.read_bytes())}  {f.name}\n' for f in sorted(out.iterdir()))
(out / 'SHA256SUMS.txt').write_text(sums, encoding='utf8', newline='\n')
root = base + '/blob/v1.3.2/'
body = notes.split('\n', 1)[1].strip().replace('](../../', '](' + root).replace('](../', '](' + root + 'docs/')
(out.parent / 'notes.md').write_text(body + '\n', encoding='utf8')
