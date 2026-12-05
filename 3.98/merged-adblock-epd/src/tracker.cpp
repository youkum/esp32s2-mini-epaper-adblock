#include "tracker.h"
#include <LittleFS.h>
#include <time.h>

// ── 存储 ────────────────────────────────────────────────────
static TopCounter<TOPN_KEEP> top;
static ClockCache localClock;

static uint32_t histBlocked[HIST_SLOTS];
static uint32_t histTotal[HIST_SLOTS];

static uint32_t todayBlocked = 0, todayTotal = 0;
static uint32_t allBlocked   = 0, allTotal   = 0;

static const char* TOTALS_PATH = "/totals.cfg";

// ── 初始化 / 持久化 ─────────────────────────────────────────
void trackerInit() {
  top.clear();
  for (int i = 0; i < HIST_SLOTS; i++) { histBlocked[i] = 0; histTotal[i] = 0; }
  todayBlocked = todayTotal = 0;
}

void trackerLoad() {
  File f = LittleFS.open(TOTALS_PATH, "r");
  if (!f) return;
  String b = f.readStringUntil('\n'); b.trim();
  String t = f.readStringUntil('\n'); t.trim();
  if (b.length()) allBlocked = (uint32_t)b.toInt();
  if (t.length()) allTotal   = (uint32_t)t.toInt();
  f.close();
}

void trackerSave() {
  File f = LittleFS.open(TOTALS_PATH, "w");
  if (!f) return;
  f.println(String(allBlocked));
  f.println(String(allTotal));
  f.close();
}

// ── 日切换 ──────────────────────────────────────────────────
void trackerRollDay() {
  todayBlocked = todayTotal = 0;
  top.clear();
  for (int i = 0; i < HIST_SLOTS; i++) { histBlocked[i] = 0; histTotal[i] = 0; }
}

// 本地时间与跨日判断每分钟最多执行一次；DNS 热路径只读缓存。
void trackerServiceClock(uint32_t nowMs) {
  if (!localClock.due(nowMs, 60000UL)) return;
  time_t now = time(nullptr);
  struct tm value;
  if (now <= 1700000000 || !localtime_r(&now, &value)) {
    localClock.set(nowMs, 0, -1, -1);
    return;
  }
  const int previous = localClock.synced() ? localClock.dateKey() : -1;
  const int dateKey = (value.tm_year + 1900) * 1000 + value.tm_yday;
  localClock.set(nowMs, now, dateKey, value.tm_hour);
  if (previous >= 0 && previous != dateKey) { trackerRollDay(); trackerSave(); }
}
// ── 记录 ────────────────────────────────────────────────────
// 每个 DNS 查询都会执行到这里，因此必须保持无内存分配且有
// 确定上界：只对最多 12 个完整域名候选做线性扫描和有界上浮，不用 String，
// 不用 malloc。
void trackerRecord(const char* domain, bool blocked) {
  if (blocked) { todayBlocked++; allBlocked++; } else { todayTotal++; allTotal++; }

  int hour = localClock.hour();
  if (hour >= 0 && hour < HIST_SLOTS) {
    histTotal[hour]++;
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
uint32_t trackerHourTotal(int h)   { return (h >= 0 && h < HIST_SLOTS) ? histTotal[h]   : 0; }

uint32_t trackerTodayBlocked()  { return todayBlocked; }
uint32_t trackerTodayTotal()    { return todayTotal; }
uint32_t trackerAllTimeBlocked(){ return allBlocked; }
uint32_t trackerAllTimeTotal()  { return allTotal; }

uint32_t trackerPeakHour() {
  uint32_t peak = 0;
  for (int i = 0; i < HIST_SLOTS; i++) if (histBlocked[i] > peak) peak = histBlocked[i];
  return peak;
}
