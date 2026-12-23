#include "mp4.h"
namespace {
const uint32_t VTS = 90000, ATS = 48000;
struct Box {
    std::vector<uint8_t> b; std::vector<size_t> st;
    void u8(uint32_t v) { b.push_back((uint8_t)v); }
    void u16(uint32_t v) { u8(v >> 8); u8(v); }
    void u32(uint32_t v) { u16(v >> 16); u16(v); }
    void u64(uint64_t v) { u32((uint32_t)(v >> 32)); u32((uint32_t)v); }
    void z(int n) { while (n--) u8(0); }
    void s(const char* t) { while (*t) u8(*t++); }
    void raw(const std::vector<uint8_t>& v) { b.insert(b.end(), v.begin(), v.end()); }
    void beg(const char* t) { st.push_back(b.size()); u32(0); s(t); }
    void full(const char* t, int ver, uint32_t fl) { beg(t); u8(ver); u8(fl >> 16); u16(fl); }
    void patch(size_t p, uint32_t v) { b[p] = v >> 24; b[p + 1] = v >> 16; b[p + 2] = v >> 8; b[p + 3] = v; }
    void end() { size_t p = st.back(); st.pop_back(); patch(p, (uint32_t)(b.size() - p)); }
    void matrix() { u32(0x10000); z(12); u32(0x10000); z(12); u32(0x40000000); }
};
int64_t toV(int64_t t) { return (t * 9 + 500) / 1000; }   // 100 ns -> 1/90000 s
}

bool Mp4Writer::open(const std::wstring& path, int w, int h, int fps, const std::vector<uint8_t>& sps,
                     const std::vector<uint8_t>& pps, bool fragmented) {
    for (DWORD fl : {FILE_FLAG_NO_BUFFERING, FILE_FLAG_SEQUENTIAL_SCAN})   // pasta de rede pode recusar o modo direto
        if ((f_ = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | fl, nullptr)) != INVALID_HANDLE_VALUE) break;
    if (f_ == INVALID_HANDLE_VALUE) return false;
    lowIo(f_); b_ = ioPages(); if (!b_) { CloseHandle(f_); f_ = INVALID_HANDLE_VALUE; return false; }
    w_ = w; h_ = h; fps_ = fps; sps_ = sps; pps_ = pps; frag_ = fragmented;
    Box b; b.beg("ftyp"); b.s("isom"); b.u32(0x200); b.s("isomiso2iso6avc1mp41"); b.end();
    write(b.b.data(), b.b.size());
    holder_ = pos_;
    Box e; e.beg("free"); e.end(); e.beg("free"); e.end();   // 16 bytes: viram o cabecalho do mdat no fim
    write(e.b.data(), 16);
    if (frag_) { auto m = moov(true); write(m.data(), m.size()); }
    return !err_;
}

void Mp4Writer::write(const void* p, size_t n) {
    for (auto* d = (const uint8_t*)p; n;) {
        uint32_t at = pos_ % BLK, k = (uint32_t)std::min<size_t>(n, BLK - at); memcpy(b_ + at, d, k); pos_ += k; d += k; n -= k;
        if (at + k == BLK) { if (pos_ == BLK) memcpy(top_, b_, SECTOR); if (!ioAt(f_, true, b_ + done_, BLK - done_, pos_ - BLK + done_)) err_ = true; done_ = 0; }
    }
}
void Mp4Writer::sync() {                                     // manda ao disco o que ja' ha' no bloco, completando o ultimo setor com zeros
    uint32_t at = pos_ % BLK, up = (at + SECTOR - 1) / SECTOR * SECTOR; if (up == done_) return;
    memset(b_ + at, 0, up - at); if (pos_ < BLK) memcpy(top_, b_, SECTOR);
    if (!ioAt(f_, true, b_ + done_, up - done_, pos_ - at + done_)) err_ = true; done_ = at / SECTOR * SECTOR;
}

void Mp4Writer::video(const uint8_t* d, size_t n, int64_t pts, bool key) {
    if (!pv_.empty() && (vbuf_.size() + n > BLK / 2 || pts - pv_[0].pts >= 10000000)) flush(pts);   // pedacos curtos: pouca RAM
    pv_.push_back({(uint32_t)n, pts, key});
    vbuf_.insert(vbuf_.end(), d, d + n);
}
void Mp4Writer::audio(const uint8_t* d, size_t n) {
    pa_.push_back((uint32_t)n);
    abuf_.insert(abuf_.end(), d, d + n);
}

void Mp4Writer::flush(int64_t nextPts) {
    std::vector<uint32_t> dur;
    for (size_t i = 0; i < pv_.size(); i++) {
        int64_t nx = i + 1 < pv_.size() ? pv_[i + 1].pts : nextPts;
        dur.push_back((uint32_t)std::max<int64_t>(1, toV(nx) - toV(pv_[i].pts)));
    }
    if (frag_) {
        Box b; size_t pos[2] = {0, 0};
        b.beg("moof");
        b.full("mfhd", 0, 0); b.u32(++seq_); b.end();
        for (int t = 0; t < 2; t++) {
            size_t n = t ? pa_.size() : pv_.size();
            if (!n) continue;
            b.beg("traf");
            b.full("tfhd", 0, 0x020000); b.u32(t + 1); b.end();
            b.full("tfdt", 1, 0); b.u64(t ? a_.total : v_.total); b.end();
            b.full("trun", 0, 0x000001 | 0x100 | 0x200 | 0x400); b.u32((uint32_t)n); pos[t] = b.b.size(); b.u32(0);
            for (size_t i = 0; i < n; i++) {
                b.u32(t ? 1024 : dur[i]); b.u32(t ? pa_[i] : pv_[i].size);
                b.u32(t || pv_[i].key ? 0x02000000 : 0x01010000);
            }
            b.end(); b.end();
        }
        b.end();
        uint32_t base = (uint32_t)b.b.size() + 8;
        if (pos[0]) b.patch(pos[0], base);
        if (pos[1]) b.patch(pos[1], base + (uint32_t)vbuf_.size());
        b.u32((uint32_t)(8 + vbuf_.size() + abuf_.size())); b.s("mdat");
        write(b.b.data(), b.b.size());
    }
    if (!pv_.empty()) {
        v_.chunks.push_back({pos_, (uint32_t)pv_.size()});
        write(vbuf_.data(), vbuf_.size());
        for (size_t i = 0; i < pv_.size(); i++) {
            v_.size.push_back(pv_[i].size); v_.dur.push_back(dur[i]); v_.total += dur[i];
            if (pv_[i].key) v_.keys.push_back((uint32_t)v_.size.size());
        }
    }
    if (!pa_.empty()) {
        a_.chunks.push_back({pos_, (uint32_t)pa_.size()});
        write(abuf_.data(), abuf_.size());
        for (uint32_t s : pa_) { a_.size.push_back(s); a_.total += 1024; }
    }
    pv_.clear(); pa_.clear(); vbuf_.clear(); abuf_.clear();
    if (frag_) sync();
}

std::vector<uint8_t> Mp4Writer::moov(bool init) {
    Box b;
    bool hasA = init || !a_.size.empty();
    uint64_t vms = v_.total * 1000 / VTS, ams = a_.total * 1000 / ATS, ms = std::max(vms, ams);
    b.beg("moov");
    b.full("mvhd", 1, 0); b.z(16); b.u32(1000); b.u64(ms); b.u32(0x10000); b.u16(0x100); b.z(10); b.matrix(); b.z(24); b.u32(3); b.end();
    for (int t = 0; t < (hasA ? 2 : 1); t++) {
        Track& k = t ? a_ : v_;
        b.beg("trak");
        b.full("tkhd", 1, 3); b.z(16); b.u32(t + 1); b.u32(0); b.u64(t ? ams : vms); b.z(8);
        b.u16(0); b.u16(t ? 1 : 0); b.u16(t ? 0x100 : 0); b.u16(0); b.matrix();
        b.u32(t ? 0 : w_ << 16); b.u32(t ? 0 : h_ << 16); b.end();
        b.beg("mdia");
        b.full("mdhd", 1, 0); b.z(16); b.u32(t ? ATS : VTS); b.u64(k.total); b.u16(0x55C4); b.u16(0); b.end();
        b.full("hdlr", 0, 0); b.u32(0); b.s(t ? "soun" : "vide"); b.z(12); b.s("VictusClip"); b.u8(0); b.end();
        b.beg("minf");
        if (t) { b.full("smhd", 0, 0); b.u32(0); b.end(); } else { b.full("vmhd", 0, 1); b.z(8); b.end(); }
        b.beg("dinf"); b.full("dref", 0, 0); b.u32(1); b.full("url ", 0, 1); b.end(); b.end(); b.end();
        b.beg("stbl");
        b.full("stsd", 0, 0); b.u32(1);
        if (!t) {
            b.beg("avc1"); b.z(6); b.u16(1); b.z(16); b.u16(w_); b.u16(h_); b.u32(0x480000); b.u32(0x480000); b.u32(0); b.u16(1);
            b.z(32); b.u16(24); b.u16(0xFFFF);
            b.beg("avcC"); b.u8(1); b.u8(sps_[1]); b.u8(sps_[2]); b.u8(sps_[3]); b.u8(0xFF); b.u8(0xE1);
            b.u16((uint32_t)sps_.size()); b.raw(sps_); b.u8(1); b.u16((uint32_t)pps_.size()); b.raw(pps_);
            if (sps_[1] >= 100) { b.u8(0xFD); b.u8(0xF8); b.u8(0xF8); b.u8(0); }
            b.end();
            b.beg("colr"); b.s("nclx"); b.u16(1); b.u16(1); b.u16(1); b.u8(0); b.end();
            b.end();
        } else {
            b.beg("mp4a"); b.z(6); b.u16(1); b.z(8); b.u16(2); b.u16(16); b.u32(0); b.u32(ATS << 16);
            b.full("esds", 0, 0);
            b.u8(3); b.u8(25); b.u16(2); b.u8(0);
            b.u8(4); b.u8(17); b.u8(0x40); b.u8(0x15); b.z(3); b.u32(192000); b.u32(192000);
            b.u8(5); b.u8(2); b.u8(0x11); b.u8(0x90);        // AAC-LC, 48 kHz, estereo
            b.u8(6); b.u8(1); b.u8(2);
            b.end(); b.end();
        }
        b.end();
        b.full("stts", 0, 0); size_t at = b.b.size(); b.u32(0); uint32_t runs = 0;
        if (t) { if (!k.size.empty()) { b.u32((uint32_t)k.size.size()); b.u32(1024); runs = 1; } }
        else for (size_t i = 0; i < k.dur.size();) { size_t j = i; while (j < k.dur.size() && k.dur[j] == k.dur[i]) j++; b.u32((uint32_t)(j - i)); b.u32(k.dur[i]); runs++; i = j; }
        b.patch(at, runs); b.end();
        if (!t && !init) { b.full("stss", 0, 0); b.u32((uint32_t)k.keys.size()); for (auto x : k.keys) b.u32(x); b.end(); }
        b.full("stsc", 0, 0); at = b.b.size(); b.u32(0); runs = 0;
        for (size_t i = 0; i < k.chunks.size(); i++) if (!i || k.chunks[i].n != k.chunks[i - 1].n) { b.u32((uint32_t)i + 1); b.u32(k.chunks[i].n); b.u32(1); runs++; }
        b.patch(at, runs); b.end();
        b.full("stsz", 0, 0); b.u32(0); b.u32((uint32_t)k.size.size()); for (auto x : k.size) b.u32(x); b.end();
        b.full("co64", 0, 0); b.u32((uint32_t)k.chunks.size()); for (auto& c : k.chunks) b.u64(c.off); b.end();
        b.end(); b.end(); b.end(); b.end();
    }
    if (init) { b.beg("mvex"); for (int t = 1; t <= 2; t++) { b.full("trex", 0, 0); b.u32(t); b.u32(1); b.z(12); b.end(); } b.end(); }
    b.end();
    return b.b;
}

bool Mp4Writer::close(int64_t end) {
    if (f_ == INVALID_HANDLE_VALUE) return false;
    if (!pv_.empty() || !pa_.empty()) flush(pv_.empty() ? 0 : std::max(end, pv_.back().pts + 10000000 / fps_));
    uint64_t at = pos_; auto m = moov(false); write(m.data(), m.size()); sync();
    if (!err_) {                                             // so agora o arquivo "vira" MP4 comum
        Box h; h.u32(1); h.s("mdat"); h.u64(at - holder_); memcpy(b_, top_, SECTOR); memcpy(b_ + holder_, h.b.data(), 16);
        FILE_END_OF_FILE_INFO e; e.EndOfFile.QuadPart = pos_;   // tira os zeros do ultimo setor
        if (!ioAt(f_, true, b_, SECTOR, 0) || !SetFileInformationByHandle(f_, FileEndOfFileInfo, &e, sizeof e)) err_ = true;
    }
    if (!CloseHandle(f_)) err_ = true;
    f_ = INVALID_HANDLE_VALUE; VirtualFree(b_, 0, MEM_RELEASE); b_ = nullptr; return !err_;
}
