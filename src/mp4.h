#pragma once
#include "common.h"
#include <algorithm>
// ---------- disco ----------
// Escritas em blocos de 1 MB direto no SSD, em prioridade baixa: nada disso ocupa o cache de arquivos do Windows,
// que e' RAM que o jogo usa, nem passa na frente das leituras dele.
const uint32_t BLK = 1u << 20, SECTOR = 4096;
inline uint8_t* ioPages() { return (uint8_t*)VirtualAlloc(nullptr, BLK, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); }
inline void lowIo(HANDLE h) { FILE_IO_PRIORITY_HINT_INFO p; p.PriorityHint = IoPriorityHintLow; SetFileInformationByHandle(h, FileIoPriorityHintInfo, &p, sizeof p); }
inline bool ioAt(HANDLE h, bool write, void* d, uint32_t n, uint64_t at) { OVERLAPPED o{}; o.Offset = (DWORD)at; o.OffsetHigh = (DWORD)(at >> 32); DWORD k = 0; return (write ? WriteFile(h, d, n, &k, &o) : ReadFile(h, d, n, &k, &o)) && k == n; }

// MP4 (H.264 + AAC) sem dependencias. No modo gravacao escreve fragmentos, entao o arquivo
// continua legivel se o PC desligar; ao fechar vira um MP4 comum.
class Mp4Writer {
public:
    ~Mp4Writer() { if (f_ != INVALID_HANDLE_VALUE) CloseHandle(f_); if (b_) VirtualFree(b_, 0, MEM_RELEASE); }
    bool open(const std::wstring& path, int w, int h, int fps, const std::vector<uint8_t>& sps,
              const std::vector<uint8_t>& pps, bool fragmented);
    void video(const uint8_t* d, size_t n, int64_t pts100, bool key);   // pts relativo ao inicio
    void audio(const uint8_t* d, size_t n);                             // 1024 amostras a 48 kHz
    bool close(int64_t end);                                            // o ultimo quadro dura ate' end; false = erro de escrita
private:
    struct Track { std::vector<uint32_t> size, dur; std::vector<uint32_t> keys;
                   struct Chunk { uint64_t off; uint32_t n; }; std::vector<Chunk> chunks; uint64_t total = 0; };
    struct Pend { uint32_t size; int64_t pts; bool key; };
    void write(const void* d, size_t n);
    void sync();
    void flush(int64_t nextPts);
    std::vector<uint8_t> moov(bool init);
    HANDLE f_ = INVALID_HANDLE_VALUE; uint8_t* b_ = nullptr; uint32_t done_ = 0; uint8_t top_[SECTOR];   // bloco em montagem, quanto dele ja' esta' no disco e o comeco do arquivo
    bool err_ = false, frag_ = false;
    uint64_t pos_ = 0, holder_ = 0; uint32_t seq_ = 0;
    int w_ = 0, h_ = 0, fps_ = 60;
    std::vector<uint8_t> sps_, pps_, vbuf_, abuf_;
    std::vector<Pend> pv_; std::vector<uint32_t> pa_;
    Track v_, a_;
};
