#include "tracker.h"
#include "atomic_file.h"
#include <sys/time.h>
#include <stdlib.h>
#include <time.h>

// ── 存储 ────────────────────────────────────────────────────
static TopCounter<TOPN_KEEP> top;
static ClockCache localClock;
static TrackerSavePolicy savePolicy;
static const uint32_t TOTALS_SAVE_INTERVAL_MS = 600000UL;

static uint32_t histBlocked[HIST_SLOTS];

static uint32_t todayBlocked = 0, todayAllowed = 0;
static uint32_t allBlocked   = 0, allAllowed   = 0;

static const char* TOTALS_PATH = "/totals.cfg";

// ── 初始化 / 持久化 ─────────────────────────────────────────
void trackerInit() {
  savePolicy.start(millis());
  localClock=ClockCache{};
  allBlocked=allAllowed=0;
  trackerRollDay();
}

// 兼容旧版 CRLF 与 LF，第二行历来是放行数。拒绝残缺、负数和溢出。
static bool readCount(File& f,uint32_t& out) {
  uint32_t n=0;unsigned digits=0;
  int c=f.read();
  while(c>='0' && c<='9') {
    uint32_t digit=uint32_t(c-'0');
    if(++digits>10 || n>(UINT32_MAX-digit)/10)return false;
    n=n*10+digit;c=f.read();
  }
  if(c=='\r')c=f.read();
  if(!digits || c!='\n')return false;
  out=n;return true;
}
void trackerLoad() {
  File f=LittleFS.open(TOTALS_PATH,"r");
  if(!f)return;
  uint32_t blocked,allowed;
  if(readCount(f,blocked) && readCount(f,allowed) && !f.available()) {
    allBlocked=blocked;allAllowed=allowed;
  }
  f.close();
}

bool trackerSave(bool force) {
  const uint32_t now=millis();
  if(!force && !savePolicy.due(now,TOTALS_SAVE_INTERVAL_MS))return true;
  char data[26];
  int n=snprintf(data,sizeof(data),"%lu\r\n%lu\r\n",(unsigned long)allBlocked,(unsigned long)allAllowed);
  bool ok=n>0 && size_t(n)<sizeof(data) && replaceFile(TOTALS_PATH,"/totals.tmp",size_t(n),[&](File& f){
    return f.write(reinterpret_cast<const uint8_t*>(data),size_t(n))==size_t(n);
  });
  if(ok)savePolicy.markSaved(now);
  else savePolicy.markAttempt(now);
  return ok;
}

// ── 日切换 ──────────────────────────────────────────────────
void trackerRollDay() {
  todayBlocked = todayAllowed = 0;
  top.clear();
  memset(histBlocked,0,sizeof(histBlocked));
}

// 本地时间与跨日判断每分钟最多执行一次；DNS 热路径只读缓存。
void trackerServiceClock(uint32_t nowMs) {
  if (!localClock.due(nowMs)) return;
  struct timeval tv{};
  gettimeofday(&tv,nullptr);
  time_t now=tv.tv_sec;
  struct tm value;
  if (now <= 1700000000 || !localtime_r(&now, &value)) {
    localClock.set(nowMs, 0, localClock.dateKey(), -1, 1000);
    return;
  }
  const int previous=localClock.dateKey();
  const int dateKey = (value.tm_year + 1900) * 1000 + value.tm_yday;
  // 按墙钟对齐下一个整分，避免启动相位造成跨日漏计。
  uint32_t next=(60-value.tm_sec%60)*1000UL-uint32_t(tv.tv_usec/1000);
  localClock.set(nowMs, now, dateKey, value.tm_hour, next);
  if (previous > 0 && previous != dateKey) trackerRollDay();
}
// ── 记录 ────────────────────────────────────────────────────
// 每个 DNS 查询都会执行到这里，因此必须保持无内存分配且有
// 确定上界：只对最多 12 个完整域名候选做线性扫描和有界上浮，不用 String，
// 不用 malloc。
void trackerRecord(const char* domain, bool blocked) {
  savePolicy.markDirty();
  if (blocked) { todayBlocked++; allBlocked++; } else { todayAllowed++; allAllowed++; }

  int hour = localClock.hour();
  if (hour >= 0 && hour < HIST_SLOTS) {
    if (blocked) histBlocked[hour]++;
  }

  if (!blocked || !domain || !domain[0]) return;

  top.record(domain);
}

// ── 访问器 ──────────────────────────────────────────────────
void trackerGetTop(TopEntry* out, int n) {
  top.get(out, n);
}

uint32_t trackerHourBlocked(int h) { return (h >= 0 && h < HIST_SLOTS) ? histBlocked[h] : 0; }

uint32_t trackerTodayBlocked()  { return todayBlocked; }
uint32_t trackerTodayAllowed()    { return todayAllowed; }
uint32_t trackerAllTimeBlocked(){ return allBlocked; }
uint32_t trackerAllTimeAllowed()  { return allAllowed; }

uint32_t trackerPeakHour() {
  uint32_t peak = 0;
  for (int i = 0; i < HIST_SLOTS; i++) if (histBlocked[i] > peak) peak = histBlocked[i];
  return peak;
}
