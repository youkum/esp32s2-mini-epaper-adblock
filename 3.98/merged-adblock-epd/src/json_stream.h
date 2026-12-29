#pragma once
#include <stdint.h>
#include <stddef.h>

// /stats 可能超过 60 KiB。直接输出分块响应，转义序列也可以跨块。
template<class Server> class JsonStream {
  Server& server;
  char buffer[1024];
  size_t used=0;
  void flush() {
    if(used) server.sendContent(buffer,used);
    used=0;
  }
  void put(char c) {
    buffer[used++]=c;
    if(used==sizeof(buffer)) flush();
  }
public:
  explicit JsonStream(Server& s):server(s) {}
  void raw(const char* s) { while(*s) put(*s++); }
  void quoted(const char* s) {
    static const char hex[]="0123456789abcdef";
    put('"');
    while(s && *s) {
      uint8_t c=uint8_t(*s++);
      if(c<32) { raw("\\u00"); put(hex[c>>4]); put(hex[c&15]); }
      else { if(c=='"' || c=='\\') put('\\'); put(char(c)); }
    }
    put('"');
  }
  void value(uint32_t v) {
    char digits[10]; size_t n=0;
    do { digits[n++]=char('0'+v%10); v/=10; } while(v);
    while(n) put(digits[--n]);
  }
  // 下列字段都跟在对象首项之后。
  void key(const char* k) { raw(",\""); raw(k); raw("\":"); }
  void number(const char* k,uint32_t v) { key(k); value(v); }
  void flag(const char* k,bool v) { key(k); raw(v?"true":"false"); }
  void text(const char* k,const char* v) { key(k); quoted(v); }
  void finish() { flush(); server.sendContent("",0); }
};
