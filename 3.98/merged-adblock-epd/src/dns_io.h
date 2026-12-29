#pragma once
#include <stdint.h>
#include <stddef.h>

// Arduino-ESP32 2.x 在旧包未读完时不会取下一包。返回 0 表示空，-1 表示已丢弃。
template<class UDP>
int readDnsDatagram(UDP& socket,uint8_t* data,size_t capacity) {
  int size=socket.parsePacket();
  if(size<=0)return 0;
  if(size_t(size)>capacity || socket.read(data,size_t(size))!=size) {
    socket.flush();return -1;
  }
  return size;
}

// 仅在四个套接字全部就绪后开始接收，失败释放本轮已分配的资源。
template<class UDP,class TCP>
bool startDnsSockets(UDP& server,UDP& upstream,UDP& tcpUpstream,TCP& tcp,uint16_t port) {
  if(server.begin(port) && upstream.begin(0) && tcpUpstream.begin(0)) {
    tcp.begin();
    if(tcp) {tcp.setNoDelay(true);return true;}
    tcp.end();
  }
  server.stop();upstream.stop();tcpUpstream.stop();
  return false;
}
