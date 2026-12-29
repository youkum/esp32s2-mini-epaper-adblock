#pragma once
#include <string>
#include <map>
#include <algorithm>

// 只模拟累计文件用到的操作，可在写、关、替换三个阶段注入失败。
struct File {
  std::string* data=nullptr;
  size_t at=0,limit=SIZE_MAX;
  bool truncate=false;
  operator bool() const {return data!=nullptr;}
  size_t size() const {return data->size();}
  bool available() const {return at<size();}
  int read() {return available()?int((*data)[at++]):-1;}
  size_t write(const uint8_t* p,size_t n){
    size_t done=std::min(limit,n);data->append(reinterpret_cast<const char*>(p),done);return done;
  }
  void close(){if(truncate && !data->empty())data->pop_back();data=nullptr;}
};
struct FakeFS {
  std::map<std::string,std::string> files;
  size_t limit=SIZE_MAX;
  bool truncate=false,failRename=false;
  File open(const char* path,const char* mode){
    if(*mode=='w'){files[path].clear();return {&files[path],0,limit,truncate};}
    return files.count(path)?File{&files[path]}:File{};
  }
  bool rename(const char* from,const char* to){
    if(failRename)return false;
    files[to]=files.at(from);files.erase(from);return true;
  }
  void remove(const char* path){files.erase(path);}
};
inline FakeFS LittleFS;
