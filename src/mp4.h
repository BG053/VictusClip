#pragma once
#include "common.h"
#include <algorithm>
// MP4 (H.264 + AAC) sem dependencias. No modo gravacao escreve fragmentos, entao o arquivo
// continua legivel se o PC desligar; ao fechar vira um MP4 comum.
class Mp4Writer {
public:
    bool open(const std::wstring& path, int w, int h, int fps, const std::vector<uint8_t>& sps,
              const std::vector<uint8_t>& pps, bool fragmented);
    void video(const uint8_t* d, size_t n, int64_t pts100, bool key);   // pts relativo ao inicio
    void audio(const uint8_t* d, size_t n);                             // 1024 amostras a 48 kHz
    bool close();                                                       // false = erro de escrita
    uint64_t bytes() const { return pos_; }
    int64_t audioCount() const { return (int64_t)a_.size.size() + (int64_t)pa_.size(); }
private:
    struct Track { std::vector<uint32_t> size, dur; std::vector<uint32_t> keys;
                   struct Chunk { uint64_t off; uint32_t n; }; std::vector<Chunk> chunks; uint64_t total = 0; };
    struct Pend { uint32_t size; int64_t pts; bool key; };
    void write(const void* d, size_t n);
    void flush(int64_t nextPts);
    std::vector<uint8_t> moov(bool init);
    FILE* f_ = nullptr; bool err_ = false, frag_ = false;
    uint64_t pos_ = 0, holder_ = 0; uint32_t seq_ = 0;
    int w_ = 0, h_ = 0, fps_ = 60;
    std::vector<uint8_t> sps_, pps_, vbuf_, abuf_;
    std::vector<Pend> pv_; std::vector<uint32_t> pa_;
    Track v_, a_;
};
