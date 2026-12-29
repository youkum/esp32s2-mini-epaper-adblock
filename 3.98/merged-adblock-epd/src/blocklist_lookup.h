#pragma once
#include "bloom_hash.h"
#include <stddef.h>
#include <string.h>

static constexpr int HASH_BYTES=5;
static constexpr uint64_t HASH_MASK=(1ULL<<(HASH_BYTES*8))-1;
inline uint64_t fnv64(const char* s, size_t n) {
  uint64_t h=0xcbf29ce484222325ULL;
  for(size_t i=0;i<n;++i) { h^=uint8_t(s[i]);h*=0x100000001b3ULL; }
  return h;
}
inline uint64_t fnv40(const char* s,size_t n) { return fnv64(s,n)&HASH_MASK; }

static const uint8_t BL_MAGIC[4] = {'C','A','D','B'};
static const uint8_t BL_VERSION = 1;
static const int BL_HEADER_SIZE = 20;

inline uint32_t readLe32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
         (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

template<class Reader>
bool readBlocklistHeader(Reader& f, uint32_t& count, uint32_t& bits, uint8_t& k) {
  uint8_t hdr[BL_HEADER_SIZE];
  if (!f || f.read(hdr, sizeof(hdr)) != sizeof(hdr) ||
      memcmp(hdr, BL_MAGIC, sizeof(BL_MAGIC)) != 0 ||
      hdr[4] != BL_VERSION || hdr[5] != HASH_BYTES) return false;
  count = readLe32(hdr + 6);
  bits = readLe32(hdr + 10);
  k = hdr[14];
  const uint64_t bloomBytes = (uint64_t(bits) + 7) / 8;
  const uint64_t expected = BL_HEADER_SIZE + bloomBytes + uint64_t(count) * HASH_BYTES;
  return count > 0 && (bits == 0 || (k > 0 && k <= 32)) && expected == f.size();
}

// 低 40 位为完整表键，高位放结果。128 槽共用 1 KiB，不缓存读写故障。
class HashLookupCache {
  uint64_t entries[128]={};
  static size_t slot(uint64_t h) { return size_t(h^(h>>32))&127; }
public:
  enum Result : uint8_t { Unknown=0, Miss=1, Hit=2 };
  uint32_t hits=0, searches=0, errors=0;
  Result get(uint64_t h) const {
    uint64_t entry=entries[slot(h)];
    return (entry&HASH_MASK)==h ? Result(entry>>40) : Unknown;
  }
  void put(uint64_t h,bool hit) { entries[slot(h)]=h|(uint64_t(hit?Hit:Miss)<<40); }
  void clear() { memset(entries,0,sizeof(entries)); }
};

struct BlocklistIndex {
  uint32_t numHashes=0, hashTableOffset=0, bloomBits=0;
  uint8_t* bloomFilter=nullptr;
  uint8_t bloomK=0;
  HashLookupCache cache;

  // 每一级后缀先查自定义表。Bloom 使用完整 64 位哈希，先于主表缓存。
  template<class Reader>
  bool isBlocked(Reader& file,const char* p,size_t len,const uint64_t* custom,int count) {
    while(len) {
      uint64_t h=fnv64(p,len), key=h&HASH_MASK;
      int lo=0,hi=count-1;
      while(lo<=hi) {
        int mid=(lo+hi)/2;
        if(custom[mid]==key)return true;
        if(custom[mid]<key)lo=mid+1;else hi=mid-1;
      }
      if(numHashes && bloomMayContain(h) && lookup(file,key))return true;
      const char* dot=static_cast<const char*>(memchr(p,'.',len));
      if(!dot)break;
      len-=size_t(dot-p)+1;p=dot+1;
      if(!memchr(p,'.',len))break;
    }
    return false;
  }
private:
  bool bloomMayContain(uint64_t h) const {
    if(!bloomFilter || !bloomBits)return true;
    for(uint8_t i=0;i<bloomK;++i) {
      uint32_t pos=bloomPosition(h,bloomBits,i);
      if(!(bloomFilter[pos>>3]&(1u<<(pos&7))))return false;
    }
    return true;
  }
  template<class Reader> bool lookup(Reader& file,uint64_t key) {
    auto result=cache.get(key);
    if(result!=HashLookupCache::Unknown) { ++cache.hits;return result==HashLookupCache::Hit; }
    ++cache.searches;
    int32_t lo=0,hi=int32_t(numHashes)-1;
    while(lo<=hi) {
      int32_t mid=(lo+hi)/2;
      uint8_t bytes[HASH_BYTES];
      if(!file.seek(hashTableOffset+uint32_t(mid)*HASH_BYTES) || file.read(bytes,sizeof(bytes))!=sizeof(bytes)) {
        ++cache.errors;return false;
      }
      uint64_t v=0;
      for(int k=0;k<HASH_BYTES;++k)v|=uint64_t(bytes[k])<<(8*k);
      if(v==key) {cache.put(key,true);return true;}
      if(v<key)lo=mid+1;else hi=mid-1;
    }
    cache.put(key,false);return false;
  }
};
