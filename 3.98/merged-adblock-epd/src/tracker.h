#ifndef ADBLOCK_TRACKER_H
#define ADBLOCK_TRACKER_H

#include <Arduino.h>
#include <time.h>
#include "top_counter.h"

// 本地时间只每分钟转换一次，DNS 热路径直接读取缓存。
class ClockCache {
 public:
  bool due(uint32_t nowMs) const {
    return !sampled || uint32_t(nowMs - sampledAtMs) >= nextInMs;
  }
  void set(uint32_t nowMs, time_t newEpoch, int newDateKey, int newHour, uint32_t delayMs=60000) {
    nextInMs=delayMs;
    sampledAtMs = nowMs; epochData = newEpoch; dateKeyData = newDateKey;
    hourData = newHour; sampled = true;
  }
  bool synced() const { return sampled && epochData > 1700000000; }
  time_t epoch() const { return epochData; }
  int dateKey() const { return dateKeyData; }
  int hour() const { return hourData; }
 private:
  uint32_t sampledAtMs = 0, nextInMs = 60000;
  time_t epochData = 0;
  int dateKeyData = 0;
  int hourData = -1;
  bool sampled = false;
};
class TrackerSavePolicy {
 public:
  void start(uint32_t nowMs) { lastMs = nowMs; started = true; dirty = false; }
  void markDirty() { dirty = true; }
  bool due(uint32_t nowMs, uint32_t intervalMs) const {
    return dirty && (!started || uint32_t(nowMs - lastMs) >= intervalMs);
  }
  void markSaved(uint32_t nowMs) { lastMs = nowMs; started = true; dirty = false; }
  void markAttempt(uint32_t nowMs) { lastMs = nowMs; started = true; }
 private:
  uint32_t lastMs = 0;
  bool started = false;
  bool dirty = false;
};
// ── E-Paper 仪表盘的数据来源 ─────────────────────────────────
// DNS 引擎对它裁定的每个查询都会调用 trackerRecord()。
// 屏幕渲染的一切都源自这一次调用，因此这里的计数器是
// 「哪些被拦截了」的唯一事实来源。

static const int TOPN_SLOTS   = 5;    // Web 展示的行数
static const int TOPN_KEEP    = 12;   // 固定候选容量（Top N 是其近似前缀）
static const int HIST_SLOTS   = 24;   // 当天每小时一个桶

void trackerInit();
void trackerServiceClock(uint32_t nowMs);
void trackerRecord(const char* domain, bool blocked);
void trackerGetTop(TopEntry* out, int n);

// 供柱状条使用的当前小时 / 每小时直方图。
uint32_t trackerHourBlocked(int hour);

// 按天统计的合计（日历日切换时清零）。
uint32_t trackerTodayBlocked();
uint32_t trackerTodayAllowed();
uint32_t trackerAllTimeBlocked();
uint32_t trackerAllTimeAllowed();

// 累计总量跨重启保留（持久化到 LittleFS）。
void trackerLoad();
bool trackerSave(bool force = false);

// 由时钟服务在发现日期变化时调用。
void trackerRollDay();

// 今日单个小时的最高拦截数——用于给柱状条定标。
uint32_t trackerPeakHour();

#endif // ADBLOCK_TRACKER_H
