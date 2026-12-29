#!/usr/bin/env node
// 并行下载 PlatformIO 框架，支持续传。只有长度与 SHA-256 都匹配才替换下载缓存。
// 用法：node fetch_pio_framework.js <url> <destPath> <sha256> <totalBytes> [connections]
const { pipeline } = require("node:stream/promises");
const https = require("https");
const fs = require("fs");
const path = require("path");
const crypto = require("crypto");

const [url, destPath, sha256, totalStr, connStr] = process.argv.slice(2);
const total = Number(totalStr);
const CONNS = Number(connStr || "8");
if (!destPath || !/^https:\/\//i.test(url) || !/^[a-f0-9]{64}$/i.test(sha256) ||
    !Number.isSafeInteger(total) || total <= 0 || !Number.isSafeInteger(CONNS) || CONNS <= 0) {
  console.error("请指定 HTTPS 地址、缓存路径、SHA-256、总字节数及正整数并发数");
  process.exit(1);
}
const PART_DIR = destPath + ".parts";
const LOG = destPath + ".log";

fs.mkdirSync(PART_DIR, { recursive: true });

function log(m) {
  const line = "[" + new Date().toISOString().slice(11, 19) + "] " + m;
  console.log(line);
  fs.appendFileSync(LOG, line + "\n");
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// 注册表会跳转至对象存储，跳转后仍要保留 Range。
function openRange(url, from, end, depth) {
  return new Promise((resolve) => {
    const req = https.get(url, { headers: { Range: "bytes=" + from + "-" + end } }, (res) => {
      if (res.statusCode >= 300 && res.statusCode < 400 && res.headers.location) {
        res.resume();
        if (depth <= 0) return resolve({ err: "跳转次数过多" });
        let next;
        try { next = new URL(res.headers.location, url).toString(); }
        catch { return resolve({ err: "跳转地址无效" }); }
        return resolve(openRange(next, from, end, depth - 1));
      }
      if (res.statusCode !== 206) {
        res.resume();
        return resolve({ err: "HTTP 状态 " + res.statusCode });
      }
      if (res.headers["content-range"] !== "bytes " + from + "-" + end + "/" + total) {
        res.destroy();
        return resolve({ invalid: true });
      }
      resolve({ res });
    });
    req.setTimeout(45000, () => req.destroy(new Error("读取超时")));
    req.on("error", (e) => resolve({ err: e.message }));
  });
}

async function fetchRange(url, from, end, partPath) {
  const opened = await openRange(url, from, end, 5);
  if (opened.invalid) throw Error("服务器返回的分片范围不符");
  if (opened.err) return opened.err;
  try {
    await pipeline(opened.res, fs.createWriteStream(partPath, { flags: "a" }));
    return "";
  } catch (error) { return error.message; }
}

async function fetchPart(file, start, end) {
  const want = end - start + 1;
  for (let attempt = 1; attempt <= 80; attempt++) {
    const have = fs.existsSync(file) ? fs.statSync(file).size : 0;
    if (have === want) return;
    if (have > want) {
      fs.unlinkSync(file);
      throw Error("分片超出预期长度，已清理，请重试");
    }
    const error = await fetchRange(url, start + have, end, file);
    const now = fs.existsSync(file) ? fs.statSync(file).size : 0;
    log(path.basename(file) + " 第 " + attempt + " 次，" + now + "/" + want + " 字节 " + error);
    if (now === want && !error) return;
    await sleep(error ? 2500 : 500);
  }
  throw Error("分片下载未完成");
}

async function* joinParts(files) {
  for (const file of files) yield* fs.createReadStream(file);
}

async function main() {
  const chunk = Math.ceil(total / CONNS);
  const files = [];
  for (let start = 0; start < total; start += chunk) {
    files.push(path.join(PART_DIR, "part" + String(files.length).padStart(2, "0") + ".bin"));
  }
  await Promise.all(files.map((file, i) => fetchPart(file, i * chunk, Math.min((i + 1) * chunk, total) - 1)));

  const temp = destPath + ".tmp-" + crypto.randomBytes(8).toString("hex");
  try {
    await pipeline(joinParts(files), fs.createWriteStream(temp, { flags: "wx" }));
    const hash = crypto.createHash("sha256");
    for await (const data of fs.createReadStream(temp)) hash.update(data);
    const got = hash.digest("hex");
    const size = fs.statSync(temp).size;
    log("合并完成，" + size + " 字节，SHA-256 " + got);
    if (size !== total || got !== sha256.toLowerCase()) {
      // 不能判断具体是哪一片损坏。下次必须重新下载这些分片。
      for (const file of files) fs.unlinkSync(file);
      process.exitCode = 2;
      throw Error("长度或摘要不符，未替换原缓存");
    }
    fs.renameSync(temp, destPath);
    log("校验通过，缓存已更新到 " + destPath);
  } finally {
    fs.rmSync(temp, { force: true });
  }
}
main().catch(error => {
  console.error(error.message);
  process.exitCode = process.exitCode || 1;
});
