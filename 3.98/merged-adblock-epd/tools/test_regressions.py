#!/usr/bin/env python3
"""构建器、网页交互与分片下载的离线回归检查。"""
import hashlib, pathlib, re, subprocess, sys, tempfile, unittest
from build_blocklist import fnv64, bloom_positions
ROOT=pathlib.Path(__file__).resolve().parents[1]
class BuilderRegression(unittest.TestCase):
    def run_builder(self,*args):
        return subprocess.run([sys.executable,str(ROOT/'tools/build_blocklist.py'),*map(str,args)],capture_output=True)
    def test_non_power_two(self):
        self.assertEqual(list(bloom_positions(fnv64(b'example.com'),1000000,6)),[184070,635625,87180,538735,990290,441845])
    def test_failures_keep_output(self):
        with tempfile.TemporaryDirectory() as d:
            root=pathlib.Path(d);out=root/'out.bin';source=root/'source.txt';source.write_text('ads.example.com\n')
            for case in ['missing','empty','bits0','bitsnegative','bitshuge','partial']:
                with self.subTest(case=case):
                    out.write_bytes(b'old-list')
                    if case=='empty':source.write_text('# 没有域名\n',encoding='utf-8')
                    else:source.write_text('ads.example.com\n')
                    args=[out,source]
                    if case=='missing':args=[out,root/'missing.txt']
                    elif case=='partial':args.append(root/'missing.txt')
                    elif case.startswith('bits'):args+=['--bloom-bits',{'bits0':'0','bitsnegative':'-1','bitshuge':'16777217'}[case]]
                    self.assertNotEqual(self.run_builder(*args).returncode,0)
                    self.assertEqual(out.read_bytes(),b'old-list')
    def test_upload_services_background_io(self):
        text=(ROOT/'src/main.cpp').read_text(encoding='utf-8')
        self.assertIn('static void serviceBackgroundIo()',text)
        self.assertGreaterEqual(text.count('serviceBackgroundIo();'),3)
        self.assertIn('esp_ota_write',text)
        self.assertIn('blocklistUpload.write',text)

    def test_dashboard_poll_guard(self):
        text=(ROOT/'src/dashboard_html.h').read_text(encoding='utf-8')
        self.assertIn('loading=false',text)
        self.assertIn('if(loading)return',text)
        self.assertIn('if(!document.hidden)load()',text)
        script=re.search(r'<script>(.*?)</script>',text,re.S).group(1)
        with tempfile.TemporaryDirectory() as d:
            path=pathlib.Path(d)/'dashboard.js';path.write_text(script,encoding='utf-8')
            self.assertEqual(subprocess.run(['node','--check',str(path)],capture_output=True).returncode,0)

    def test_ban_feedback(self):
        text=(ROOT/'src/dashboard_html.h').read_text(encoding='utf-8')
        script=re.search(r'async function ban\(ip\).*?(?=async function addB)',text,re.S).group(0)
        js=r'''
const assert=require('node:assert/strict'), TK='offline';
let msg='',refreshes=0,status=200;
function toast(m){msg=m;}
function load(){++refreshes;}
async function fetch(){
  if(!status) throw Error();
  return {ok:status===200,text:async()=>status===409?'封禁列表已满':'保存失败'};
}
'''+script+r'''
(async()=>{
  for(const [code,label] of [[409,'封禁列表已满'],[500,'保存失败'],[0,'连接中断'],[200,'已更新']]) {
    status=code; msg=''; await ban('192.0.2.1');
    assert.ok(msg.includes(label),msg); assert.equal(refreshes,code===200?1:0);
  }
})().catch(e=>{console.error(e);process.exitCode=1;});
'''
        subprocess.run(['node','-'],input=js.encode(),check=True,timeout=10)

    def test_framework_cache(self):
        # 分片全在临时目录中。即使脚本意外发起请求，也只使用本地替身。
        tool=ROOT/'tools/fetch_pio_framework.js'
        digest=hashlib.sha256(b'abcde').hexdigest().upper()
        with tempfile.TemporaryDirectory() as d:
            base=pathlib.Path(d); dest=base/'cache'; parts=base/'cache.parts'; parts.mkdir()
            mock=base/'mock.js'
            mock.write_text(r'''
const {Readable}=require('node:stream');
require('https').get=(url,opts,cb)=>{
  const res=Readable.from(['cde']);
  res.statusCode=206;
  res.headers={'content-range':url.endsWith('bad')?'bytes 0-2/5':'bytes 2-4/5'};
  cb(res); return {setTimeout(){},on(){}};
};
''',encoding='utf-8')
            def run(data,connections=1,endpoint='ok'):
                dest.write_bytes(b'prior')
                for i,chunk in enumerate(data):
                    (parts/f'part{i:02}.bin').write_bytes(chunk)
                p=subprocess.run(['node','--require',str(mock),str(tool),'https://example.invalid/'+endpoint,
                                  str(dest),digest,'5',str(connections)],capture_output=True,timeout=10)
                self.assertFalse(list(base.glob('cache.tmp-*')))
                return p.returncode,dest.read_bytes()
            self.assertEqual(run([b'wrong']),(2,b'prior'))
            self.assertFalse((parts/'part00.bin').exists())
            self.assertEqual(run([b'abcdef']),(1,b'prior'))
            self.assertEqual(run([b'ab'],endpoint='bad'),(1,b'prior'))
            self.assertEqual(run([b'ab']),(0,b'abcde'))
            self.assertEqual(run([b'abc',b'de',b'stale'],2),(0,b'abcde'))
            self.assertEqual(run([],0),(1,b'prior'))

    def test_non_power_two_file(self):
        with tempfile.TemporaryDirectory() as d:
            root=pathlib.Path(d);out=root/'out.bin';source=root/'source.txt';source.write_text('example.com\n')
            self.assertEqual(self.run_builder(out,source,'--bloom-bits','1000000').returncode,0)
            blob=out.read_bytes();self.assertEqual(int.from_bytes(blob[10:14],'little'),1000000)
            self.assertEqual(len(blob),20+125000+5)
            for pos in bloom_positions(fnv64(b'example.com'),1000000,blob[14]):self.assertTrue(blob[20+(pos>>3)]&(1<<(pos&7)))
if __name__=='__main__':unittest.main()
