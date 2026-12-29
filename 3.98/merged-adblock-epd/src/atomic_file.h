#pragma once
#include <LittleFS.h>

// 写满、短写或关闭时落盘失败都不能覆盖原文件。空列表也允许提交。
template<class Write>
bool replaceFile(const char* path,const char* staged,size_t expected,Write write) {
  File f=LittleFS.open(staged,"w");
  if(!f)return false;
  bool ok=write(f);
  f.close();
  if(ok) {
    File check=LittleFS.open(staged,"r");
    ok=check && check.size()==expected;
    if(check)check.close();
  }
  if(ok && LittleFS.rename(staged,path))return true;
  LittleFS.remove(staged);
  return false;
}

// 保持配置原有的逐行格式。逐段核对写入长度，不必拼出第二份完整列表。
template<class Text>
bool writeLine(File& f,const Text& text) {
  const uint8_t lf='\n';
  size_t n=text.length();
  return (!n || f.write(reinterpret_cast<const uint8_t*>(text.c_str()),n)==n) && f.write(&lf,1)==1;
}

template<class Text>
bool replaceLines(const char* path,const char* staged,const Text* items,int count,int skip=-1) {
  size_t bytes=0;
  for(int i=0;i<count;++i) if(i!=skip) bytes+=items[i].length()+1;
  return replaceFile(path,staged,bytes,[&](File& f){
    for(int i=0;i<count;++i) if(i!=skip && !writeLine(f,items[i])) return false;
    return true;
  });
}
