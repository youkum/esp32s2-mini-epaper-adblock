#include "blocklist_lookup.h"
#include "dns_io.h"
#include "json_stream.h"
#include "update_schedule.h"
#include "top_counter.h"
#include "dns_cache.h"
#include "http_reader.h"
#include "epd_driver.h"
#include "tracker.h"
#include "dashboard.h"
#include "display.h"
#include <sys/time.h>
#include "config.h"
#include <cassert>
#include <vector>
#include <string>
#include <cstdio>
#include <cstring>
#include <random>
static unsigned long fakeNow=0;
static int pins[50]={};
uint8_t* colorBuf=nullptr;
const char* deviceIpStr(){return "192.0.2.1";}
uint32_t deviceUptimeSec(){return fakeNow/1000;}
// 以 UTC 代替板上时区，起点为 2026 年最后一天的 23:59:30.500。
static int sampleTime(timeval* tv,void*){
  tv->tv_sec=1798761570+(fakeNow+500)/1000;
  tv->tv_usec=((fakeNow+500)%1000)*1000;return 0;
}
static tm* sampleLocal(const time_t* now,tm* value){*value=*gmtime(now);return value;}
#define gettimeofday sampleTime
#define localtime_r sampleLocal
#include "tracker.cpp"
#undef gettimeofday
#undef localtime_r
static int byteBits=0,byteValue=0;
struct Byte { uint8_t value; bool data; };
static std::vector<Byte> trace;
FakeSerial Serial;
unsigned long millis(){return fakeNow;}
void pinMode(int,int){}
void delay(unsigned long){assert(false && "状态机不得 delay");}
void digitalWrite(int pin,int value){
  pins[pin]=value;
  if(pin==PIN_EPD_SCK && value==HIGH && pins[PIN_EPD_CS]==LOW){
    byteValue=(byteValue<<1)|pins[PIN_EPD_MOSI];
    if(++byteBits==8){trace.push_back({uint8_t(byteValue),pins[PIN_EPD_DC]==HIGH});byteBits=byteValue=0;}
  }
}
int digitalRead(int pin){return pins[pin];}
static int bands=0;
static void paint(int base,int rows,uint8_t* buf){
  assert(base>=0 && rows>0 && rows<=64 && base+rows<=H);
  ++bands; memset(buf,0x1b,size_t(rows)*W/4);
}
static std::vector<uint8_t> query(const char* domain="example.com",uint16_t type=1){
  std::vector<uint8_t> p={0x12,0x34,1,0,0,1,0,0,0,0,0,0};
  const char* at=domain;
  while(*at){const char* end=strchr(at,'.');size_t n=end?size_t(end-at):strlen(at);p.push_back(n);p.insert(p.end(),at,at+n);if(!end)break;at=end+1;}
  p.insert(p.end(),{0,uint8_t(type>>8),uint8_t(type),0,1}); return p;
}
static std::vector<uint8_t> response(const std::vector<uint8_t>& q,uint32_t ttl=60){
  auto r=q;r[2]=0x81;r[3]=0x80;r[7]=1;
  uint8_t ans[]={0xc0,0x0c,0,1,0,1,0,0,0,0,0,4,1,2,3,4};dnsPut32(ans+6,ttl);
  r.insert(r.end(),ans,ans+16);return r;
}
struct MemoryIO {
  std::string input,output;size_t at=0,limit=10000;uint32_t expected=0;
  int read(uint8_t* p,size_t n){n=std::min(n,input.size()-at);if(!n)return 0; memcpy(p,input.data()+at,n);at+=n;return int(n);}
  bool write(const uint8_t* p,size_t n){if(output.size()+n>limit)return false;output.append((const char*)p,n);return true;}
  void total(uint32_t n){expected=n;}
};
static int checks=0;
#define test(condition) do { assert(condition); ++checks; } while(0)
struct MemoryTable {
  uint64_t key=0;
  bool error=false;
  int reads=0;
  bool seek(uint32_t offset){return offset==20;}
  size_t read(uint8_t* p,size_t n){
    ++reads;
    if(error)return 0;
    for(size_t i=0;i<n;++i)p[i]=uint8_t(key>>(8*i));
    return n;
  }
};
struct Datagram {
  int size=0;bool partial=false;
  int parsePacket(){return size;}
  void flush(){size=0;}
  int read(uint8_t*,size_t n){int got=int(n)-int(partial);size-=got;return got;}
};
static void testLookup(){
  BlocklistIndex index; MemoryTable file;
  index.numHashes=1;index.hashTableOffset=20;
  const char* name="ads.example.com";
  file.key=fnv40(name,strlen(name));
  auto blocked=[&](){return index.isBlocked(file,name,strlen(name),nullptr,0);};
  for(int i=0;i<100;++i)test(blocked());
  test(file.reads==1 && index.cache.hits==99);
  index.cache.clear();file.key=1;
  test(!blocked());int count=file.reads;test(!blocked() && file.reads==count);
  index.cache.clear();file.key=fnv40(name,strlen(name));file.error=true;
  test(!blocked());file.error=false;test(blocked());
  uint8_t bits=0;index.bloomFilter=&bits;index.bloomBits=8;index.bloomK=1;
  test(!blocked());
  uint64_t custom=fnv40("example.com",11);
  test(index.isBlocked(file,name,strlen(name),&custom,1));
  bits=255;test(blocked());
  Datagram udp;uint8_t bytes[16];udp.size=17;
  test(readDnsDatagram(udp,bytes,16)==-1 && !udp.size);
  udp.size=16;test(readDnsDatagram(udp,bytes,16)==16 && !udp.size);
  udp.partial=true;udp.size=12;test(readDnsDatagram(udp,bytes,16)==-1 && !udp.size);
  test(readDnsDatagram(udp,bytes,16)==0);
}
struct MockSocket {
  bool fail=false,ready=false;
  bool begin(int=0){ready=!fail;return ready;}
  operator bool()const{return ready;}
  void stop(){ready=false;}
  void end(){stop();}
  void setNoDelay(bool){}
};
static void testDevice(){
  for(int i=0;i<4;++i){
    MockSocket s[4];s[i].fail=true;
    test(!startDnsSockets(s[0],s[1],s[2],s[3],53));
    test(!s[0] && !s[1] && !s[2] && !s[3]);
    s[i].fail=false;test(startDnsSockets(s[0],s[1],s[2],s[3],53));
  }
  fakeNow=0;trackerInit();
  auto& stored=LittleFS.files["/totals.cfg"];
  stored="4294967296\n12\n";trackerLoad();test(trackerAllTimeAllowed()==0);
  stored="100\r\n300\r\n";trackerLoad();test(trackerAllTimeAllowed()==300);
  trackerServiceClock(0);trackerRecord("before.example",true);test(trackerHourBlocked(23)==1);
  fakeNow=29499;trackerServiceClock(fakeNow);test(trackerTodayBlocked()==1);
  fakeNow=29500;trackerServiceClock(fakeNow);trackerRecord("after.example",true);
  test(trackerHourBlocked(23)==0 && trackerHourBlocked(0)==1);
  test(trackerTodayBlocked()==1 && trackerAllTimeBlocked()==102);
  for(int mode=0;mode<3;++mode){
    LittleFS.limit=mode==0?1:SIZE_MAX;LittleFS.truncate=mode==1;LittleFS.failRename=mode==2;
    test(!trackerSave(true));test(stored=="100\r\n300\r\n");
    test(!LittleFS.files.count("/totals.tmp"));
  }
  LittleFS.failRename=false;test(trackerSave(true));test(stored=="102\r\n300\r\n");
  trackerInit();trackerLoad();test(trackerAllTimeBlocked()==102 && trackerTodayBlocked()==0);
  // 将分带填充结果与逐像素参考实现比较，覆盖跨分带和两端裁剪。
  uint8_t actual[BAND_BUF_LEN],ref[BAND_BUF_LEN];std::mt19937 gen(45);
  for(int base=0;base<H;base+=EPD_CHUNK_ROWS){
    int rows=std::min(EPD_CHUNK_ROWS,H-base);
    canvasBindBand(actual,base,rows);memset(ref,0x55,sizeof(ref));
    for(int i=0;i<100;++i){
      int x=int(gen()%(W+100))-50,y=int(gen()%(H+100))-50,w=gen()%400,h=gen()%150,c=gen()%4;
      fillRectColor(x,y,w,h,c);
      for(int dy=std::max(y,H-base-rows);dy<std::min(y+h,H-base);++dy)
        for(int dx=std::max(x,0);dx<std::min(x+w,W);++dx){
          int at=(H-1-dy-base)*BAND_ROW_BYTES+(W-1-dx)/4,shift=2*(dx%4);
          ref[at]=uint8_t((ref[at]&~(3<<shift))|(c<<shift));
        }
      test(!memcmp(actual,ref,rows*BAND_ROW_BYTES));
    }
  }
  fakeNow=0;pins[PIN_EPD_BUSY]=LOW;test(dashboardDraw(true));
  while(epdRefreshActive() && fakeNow<180000){epdServiceRefresh();fakeNow+=100;}
  test(epdRefreshFailed());fakeNow=180000;test(dashboardDraw(false));
  while(epdRefreshActive() && fakeNow<250000){
    pins[PIN_EPD_BUSY]=std::string(epdStatus())=="面板刷新" && pins[PIN_EPD_BUSY]==HIGH?LOW:HIGH;
    epdServiceRefresh();fakeNow+=10;
  }
  test(!epdRefreshActive() && !epdRefreshFailed());test(!dashboardDraw(false));
}
struct JsonSink {
  std::string body;
  int ends=0;
  void sendContent(const char* data,size_t n) {
    assert(n<=1024 && !ends);
    body.append(data,n);
    if(!n) ++ends;
  }
};
static void testStorageAndStats(){
  const char* file="/custom.txt";
  const char* temp="/custom.txt.tmp";
  auto& stored=LittleFS.files[file];
  stored="old.example\n";
  std::string rows[200],expected;
  for(auto& row:rows) { row=std::string(253,'x');expected+=row+"\n"; }
  LittleFS.limit=100;
  test(!replaceLines(file,temp,rows,200));
  test(stored=="old.example\n" && !LittleFS.files.count(temp));
  LittleFS.limit=SIZE_MAX;
  test(replaceLines(file,temp,rows,200) && stored==expected);
  rows[0]="first.example";rows[1]="last.example";
  test(replaceLines(file,temp,rows,2,0) && stored=="last.example\n");
  test(replaceLines(file,temp,rows,1,0) && stored.empty());
  JsonSink sink;
  JsonStream<JsonSink> json(sink);
  json.raw("{\"a\":");json.quoted("中\"\\\n\t");json.number("n",UINT32_MAX);
  json.flag("on",true);json.raw(",\"custom\":[");
  expected="{\"a\":\"中\\\"\\\\\\u000a\\u0009\",\"n\":4294967295,\"on\":true,\"custom\":[";
  for(int i=0;i<200;++i){
    if(i){json.raw(",");expected+=",";}
    json.quoted(rows[i].c_str());expected+="\""+rows[i]+"\"";
  }
  json.raw("]}");json.finish();
  test(sink.body==expected+"]}" && sink.ends==1);
  JsonSink exact;JsonStream<JsonSink> full(exact);
  full.raw(std::string(1024,'x').c_str());full.finish();
  test(exact.body.size()==1024 && exact.ends==1);
}
static void testUpdateSchedule(){
  UpdateSchedule schedule;
  uint32_t start=UINT32_MAX-3700000;
  schedule.reset(start);
  uint32_t now=start+3600000;
  test(!schedule.due(now,0,0));
  test(!schedule.due(now-1,1,start));
  test(schedule.due(now,1,now-3000));
  test(!schedule.due(now,1,now-2999));
  for(int i=0;i<300;i++,now+=1000) test(!schedule.due(now,1,now));
  test(schedule.due(now,1,now));
  schedule.attempted(now,false);
  test(!schedule.due(now+59999,1,now));
  test(schedule.due(now+60000,1,now+60000));
  schedule.attempted(now,true);
  test(!schedule.due(now+60000,1,now));
  test(schedule.due(now+2592000000U,720,now));
  schedule.attempted(UINT32_MAX-100,false);
  test(!schedule.due(59898,1,0) && schedule.due(59899,1,0));
}
struct ListFile {
  std::vector<uint8_t> bytes;
  size_t at=0,reads=0;
  explicit operator bool() const {return !bytes.empty();}
  size_t size() const {return bytes.size();}
  bool seek(size_t pos){at=pos;return at<=size();}
  size_t read(uint8_t* out,size_t n){
    if(at>size() || n>size()-at)return 0;
    ++reads;memcpy(out,bytes.data()+at,n);at+=n;return n;
  }
};
// 直接使用仓库二进制表和固件读取器，统计主表读取调用，不计入头部和 Bloom 装载。
static void testRealList(){
  ListFile f;
  FILE* in=fopen("data/blocklist.bin","rb");test(in);
  test(!fseek(in,0,SEEK_END));long size=ftell(in);test(size>20);
  rewind(in);f.bytes.resize(size_t(size));
  test(fread(f.bytes.data(),1,f.size(),in)==f.size());fclose(in);
  BlocklistIndex idx;
  auto header=[&](){ f.seek(0);return readBlocklistHeader(f,idx.numHashes,idx.bloomBits,idx.bloomK); };
  test(header());f.bytes.push_back(0);test(!header());f.bytes.pop_back();
  f.bytes[0]^=1;test(!header());f.bytes[0]^=1;test(header());
  idx.hashTableOffset=BL_HEADER_SIZE+(idx.bloomBits+7)/8;
  idx.bloomFilter=f.bytes.data()+BL_HEADER_SIZE;
  std::vector<uint64_t> keys;
  for(size_t at=idx.hashTableOffset;at<f.size();at+=HASH_BYTES){
    uint64_t key=readLe32(&f.bytes[at])|(uint64_t(f.bytes[at+4])<<32);
    assert(keys.empty() || keys.back()<key);keys.push_back(key);
  }
  test(keys.size()==idx.numHashes);
  for(auto name:{"doubleclick.net","googleadservices.com","scorecardresearch.com","example.com","github.com","cloudflare.com"}){
    const uint64_t key=fnv40(name,strlen(name));
    const bool match=std::binary_search(keys.begin(),keys.end(),key);
    auto queryList=[&](){return idx.isBlocked(f,name,strlen(name),nullptr,0);};
    idx.cache.clear();f.reads=0;
    for(int i=0;i<100;++i){idx.cache.clear();test(queryList()==match);}
    size_t cold=f.reads;
    idx.cache.clear();f.reads=0;
    for(int i=0;i<100;++i)test(queryList()==match);
    test(cold==100*f.reads);
    printf("%s 100 次查表，逐次清缓存 %zu 次读取，复用缓存 %zu 次读取\n",name,cold,f.reads);
    idx.cache.clear();idx.bloomFilter=nullptr;
    test(queryList()==match);
    idx.bloomFilter=f.bytes.data()+BL_HEADER_SIZE;
  }
}
int main(){
  testRealList();
  testStorageAndStats();
  testUpdateSchedule();
  testLookup();
  ClockCache clock;
  test(clock.due(1000));
  clock.set(1000,1700000001,2026120,13);
  test(clock.synced() && clock.epoch()==1700000001 && clock.dateKey()==2026120 && clock.hour()==13);
  test(!clock.due(60999));
  test(clock.due(61000));

  clock.set(0xfffffff0u,1700000001,2026120,23,30);
  test(!clock.due(13));test(clock.due(14));
  HashLookupCache hashes;
  test(hashes.get(42)==HashLookupCache::Unknown);
  hashes.put(42,true);
  test(hashes.get(42)==HashLookupCache::Hit);
  hashes.put(42,false);
  test(hashes.get(42)==HashLookupCache::Miss);
  hashes.put(1,true);hashes.put(257,false);
  test(hashes.get(1)==HashLookupCache::Unknown);
  hashes.clear();test(hashes.get(257)==HashLookupCache::Unknown);

  DashboardRefreshPolicy refresh;
  test(refresh.due(false,1000,1800000,123));
  refresh.mark(1000,123);
  test(!refresh.due(false,180999,1800000,123));
  test(refresh.due(false,181000,1800000,124));
  test(refresh.due(true,181000,1800000,123));
  refresh.mark(1000,123);
  test(!refresh.due(false,1800999,1800000,123));
  test(refresh.due(false,1801000,1800000,123));

  TrackerSavePolicy save;
  save.start(1000);
  test(!save.due(600999,600000));
  save.markDirty();
  test(!save.due(600999,600000));
  test(save.due(601000,600000));
  save.markSaved(601000);
  test(!save.due(1210999,600000));
  save.markDirty();
  test(save.due(1211000,600000));
  save.markAttempt(1211000);
  test(!save.due(1810999,600000));
  test(save.due(1811000,600000));

  TopCounter<12> top;TopEntry out[12];
  top.record("a.example");top.record("b.example");top.record("b.example");top.get(out,12);
  test(std::string(out[0].domain)=="b.example" && out[0].count==2 && out[0].error==0);
  for(int i=0;i<30;++i){auto d=std::to_string(i)+".example";top.record(d.c_str());}
  for(int i=0;i<80;++i) { top.record("new-hot.example"); }
  top.get(out,12);
  test(std::string(out[0].domain)=="new-hot.example" && out[0].count-out[0].error==80);
  for(int i=1;i<12;++i)test(out[i-1].count>=out[i].count);
  std::string longName(62,'a');longName+="."+std::string(62,'b')+".example";top.record(longName.c_str());top.record(longName.c_str());
  top.get(out,12);bool found=false;for(auto& t:out)if(t.domain==longName){found=true;test(t.count-t.error==2);}test(found);
  top.clear();top.get(out,12);test(!out[0].domain[0]);
  std::mt19937_64 rng(42);
  for(int i=0;i<1000;++i){uint64_t h=rng();uint32_t bits=uint32_t(rng()%16777216+1);uint32_t step=uint32_t(h>>32);if(!step)step=UINT32_MAX;for(uint8_t k=0;k<32;++k)test(bloomPosition(h,bits,k)==(uint64_t(uint32_t(h))+uint64_t(k)*step)%bits);}
  for(unsigned power=0;power<=24;++power)for(uint8_t i=0;i<32;++i){
    uint64_t h=rng();uint32_t step=uint32_t(h>>32);if(!step)step=UINT32_MAX;
    test(bloomPosition(h,1u<<power,i)==(uint64_t(uint32_t(h))+uint64_t(i)*step)%(1u<<power));
  }
  test(bloomPosition(0,1000000,31)==(uint64_t(31)*UINT32_MAX)%1000000);
  auto q=query(),r=response(q);uint8_t buf[512];size_t len=0;DnsCache cache;
  test(cache.put(q.data(),q.size(),r.data(),r.size(),100));
  q[0]=0xab;q[1]=0xcd;
  test(cache.get(q.data(),q.size(),5100,buf,len) && buf[0]==0xab && buf[1]==0xcd && dns32(buf+len-10)==55);
  test(!cache.get(q.data(),q.size(),60100,buf,len));
  q=query();r=response(q,0);test(!cache.put(q.data(),q.size(),r.data(),r.size(),0));
  r=response(q);r[3]=0x83;test(!cache.put(q.data(),q.size(),r.data(),r.size(),0));
  r=response(q);r[2]|=2;test(!cache.put(q.data(),q.size(),r.data(),r.size(),0));
  r=response(q);r.pop_back();test(!cache.put(q.data(),q.size(),r.data(),r.size(),0));
  r=response(q);r[q.size()+1]=0xff;test(!cache.put(q.data(),q.size(),r.data(),r.size(),0));
  r=response(q);test(cache.put(q.data(),q.size(),r.data(),r.size(),0xfffff000));test(cache.get(q.data(),q.size(),0x1000,buf,len));
  q[3]=0x10;test(!cache.get(q.data(),q.size(),0x1000,buf,len));
  q=query();q[11]=1;q.insert(q.end(),{0,0,41,0,0,0,0,0,0,0,0});test(!cache.put(q.data(),q.size(),r.data(),r.size(),0));
  q=query();q[4]=1;test(!dnsQuestionEnd(q.data(),q.size()));
  q=query();q[12]=64;test(!dnsQuestionEnd(q.data(),q.size()));
  q=query();q[13]=0;test(!dnsQuestionEnd(q.data(),q.size()));
  q=query();r=response(q);r[0]++;test(!dnsReplyMatches(q.data(),q.size(),r.data(),r.size()));
  q=query();r=response(q);r[13]='x';test(!dnsReplyMatches(q.data(),q.size(),r.data(),r.size()));
  cache.clear();q=query();test(!cache.get(q.data(),q.size(),0x1000,buf,len));
  for(int i=0;i<17;++i){auto name=std::to_string(i)+".example";auto a=query(name.c_str()),b=response(a);test(cache.put(a.data(),a.size(),b.data(),b.size(),0));}
  q=query("0.example");test(!cache.get(q.data(),q.size(),1,buf,len));
  std::vector<std::pair<std::string,bool>> http={
    {"HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabc",true},
    {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1\r\na\r\n2;x=y\r\nbc\r\n0\r\n\r\n",true},
    {"HTTP/1.0 200 OK\r\n\r\nabc",true},
    {"HTTP/1.1 302 Found\r\n\r\nabc",false},
    {"HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nabc",false},
    {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc",false},
    {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 3\r\n\r\nabc",false},
    {"HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\n\r\nabc",false},
    {"HTTP/1.1 200 OK\r\nContent-Length: -1\r\n\r\nabc",false},
    {"HTTP/1.1 200 OK\r\nContent-Length: 4294967296\r\n\r\nabc",false},
    {"HTTP/1.1 200 OK\r\nContent-Length: 3\r\nContent-Length: 3\r\n\r\nabc",false},
    {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nXYZ\r\nabc",false},
    {"HTTP/1.1 200 OK\r\n"+std::string(1100,'a')+"\r\n\r\nabc",false}
  };
  for(auto& c:http){MemoryIO io;io.input=c.first;HttpReader<MemoryIO> reader(io);test(reader.run()==c.second);if(c.second)test(io.output=="abc");}
  MemoryIO limited;limited.input=http[0].first;limited.limit=2;HttpReader<MemoryIO> limitReader(limited);test(!limitReader.run());
  // 使用真正的 epd_driver.cpp，解码 GPIO 字节轨迹检查每行窗口与像素顺序。
  gpioInit();pins[PIN_EPD_BUSY]=HIGH;test(epdSendFrame(paint));test(!epdSendFrame(paint));
  bool refreshing=false;unsigned long refreshStart=0;
  while(epdRefreshActive() && fakeNow<100000){
    if(std::string(epdStatus())=="面板刷新"){
      if(!refreshing){refreshing=true;refreshStart=fakeNow;}
      pins[PIN_EPD_BUSY]=fakeNow-refreshStart<15000?LOW:HIGH;
    }else pins[PIN_EPD_BUSY]=HIGH;
    epdServiceRefresh();fakeNow+=10;
  }
  test(std::string(epdStatus())=="空闲" && epdFaults()==0 && bands==9);
  int row=0;
  for(size_t i=0;i<trace.size();++i){
    if(!trace[i].data && trace[i].value==0x83 && i+10<trace.size() && !trace[i+10].data && trace[i+10].value==0x10){
      int actual=trace[i+5].value*256+trace[i+6].value;
      test(actual==(row<H/2?2*row+1:2*(H-1-row)));
      test(trace[i+11].value==0xe4);++row;
    }
  }
  test(row==H && byteBits==0);
  test(epdSendFrame(paint));pins[PIN_EPD_BUSY]=LOW;unsigned long start=fakeNow;
  while(epdRefreshActive() && fakeNow-start<200000){epdServiceRefresh();fakeNow+=100;}
  test(!epdRefreshActive() && epdFaults()==3 && std::string(epdStatus())=="故障，等待下次请求");
  test(epdSendFrame(paint));pins[PIN_EPD_BUSY]=HIGH;start=fakeNow;
  while(epdRefreshActive() && fakeNow-start<100000){epdServiceRefresh();fakeNow+=10;}
  test(!epdRefreshActive() && epdFaults()==6);
  // 刷新 BUSY 常低、断电 BUSY 常低、慢服务触发整帧总超时。
  for(int mode=0;mode<3;++mode) {
    uint32_t previous=epdFaults();test(epdSendFrame(paint));start=fakeNow;
    bool seenRefresh=false;unsigned long began=0;
    while(epdRefreshActive() && fakeNow-start<500000) {
      std::string phase=epdStatus();
      if(phase=="面板刷新") {
        if(!seenRefresh){seenRefresh=true;began=fakeNow;}
        pins[PIN_EPD_BUSY]=(mode==0 || fakeNow-began<100)?LOW:HIGH;
      } else {seenRefresh=false;pins[PIN_EPD_BUSY]=(mode==1 && phase=="等待断电")?LOW:HIGH;}
      epdServiceRefresh();fakeNow+=mode==2?500:100;
    }
    test(!epdRefreshActive() && epdFaults()==previous+3);
  }
  // 相同问题不同事务 ID 的并发应答只能占一槽，即使前面有空槽。
  cache.clear();
  for(int i=0;i<15;i++) {
    auto name=std::to_string(i)+".example";auto old=query(name.c_str());auto answer=response(old);
    test(cache.put(old.data(),old.size(),answer.data(),answer.size(),0));
  }
  for(int i=0;i<16;i++) {
    auto dup=query();dup[1]=uint8_t(i);auto answer=response(dup,60+i);
    test(cache.put(dup.data(),dup.size(),answer.data(),answer.size(),100+i));
  }
  q=query("0.example");test(cache.get(q.data(),q.size(),200,buf,len));
  q=query();test(cache.get(q.data(),q.size(),200,buf,len) && dns32(buf+len-10)==75);
  cache.clear();
  q=query();r=response(q,600);test(cache.put(q.data(),q.size(),r.data(),r.size(),0));
  test(cache.get(q.data(),q.size(),1000,buf,len) && dns32(buf+len-10)==599);
  cache.expire(300000);test(!cache.get(q.data(),q.size(),300000,buf,len));
  // UDP 原地读取时，响应覆盖请求后仍保留新事务 ID。未命中不改请求。
  cache.clear();q=query();r=response(q,60);
  test(cache.put(q.data(),q.size(),r.data(),r.size(),0));
  q[0]=0xab;q[1]=0xcd;memcpy(buf,q.data(),q.size());
  test(cache.get(buf,q.size(),1000,buf,len));
  test(len==r.size() && dns16(buf)==0xabcd && dns32(buf+len-10)==59);
  q=query("another.example");memcpy(buf,q.data(),q.size());
  test(!cache.get(buf,q.size(),1500,buf,len) && !memcmp(buf,q.data(),q.size()));
  q=query();
  // CNAME 链各资源记录独立递减，以最短 TTL 限制驻留。
  r=q;r[2]=0x81;r[3]=0x80;r[7]=2;
  uint8_t cn[]={0xc0,0x0c,0,5,0,1,0,0,0,20,0,2,0xc0,0x0c};
  r.insert(r.end(),cn,cn+14);auto a=response(q,60);r.insert(r.end(),a.end()-16,a.end());
  test(cache.put(q.data(),q.size(),r.data(),r.size(),0));
  test(cache.get(q.data(),q.size(),5000,buf,len) && dns32(buf+q.size()+6)==15 && dns32(buf+len-10)==55);
  test(!cache.get(q.data(),q.size(),20000,buf,len));
  r=response(q);r[q.size()+12]=1;r[q.size()+13]=2;r[q.size()+14]=3;r[q.size()+15]=4;
  r[q.size()+3]=5;r[q.size()+11]=4;r[q.size()+12]=0xc0;r[q.size()+13]=0;
  test(!cache.put(q.data(),q.size(),r.data(),r.size(),0));
  testDevice();
  printf("C++ 核心断言通过：%d 项\n",checks);
}
