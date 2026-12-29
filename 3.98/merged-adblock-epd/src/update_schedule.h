#pragma once
#include <stdint.h>

// 正常间隔上限 720 小时，仍在 32 位毫秒差值范围内。
// 到期优先等 DNS 空闲 3 秒。忙碌最多推迟 5 分钟，启动失败则 1 分钟后重试。
class UpdateSchedule {
  uint32_t since=0;
  bool retry=false;
public:
  void reset(uint32_t now) { since=now; retry=false; }
  bool due(uint32_t now,uint32_t hours,uint32_t lastDns) const {
    if(!hours) return false;
    uint32_t elapsed=now-since;
    if(retry) return elapsed>=60000;
    uint32_t period=hours*3600000UL;
    return elapsed>=period && (now-lastDns>=3000 || elapsed-period>=300000);
  }
  void attempted(uint32_t now,bool started) { since=now; retry=!started; }
};
