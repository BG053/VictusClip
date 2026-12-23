// Saturacao no hardware de video: Intel (IGCL, matriz de cor) e NVIDIA (Digital Vibrance via NVAPI).
#include "common.h"
#include "../third_party/igcl_api.h"

static bool intelSaturation(int pc) {
    HMODULE h = LoadLibraryExW(L"ControlLib.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!h) return false;
#define F(n) auto n##_ = (decltype(&n))GetProcAddress(h, #n)
    F(ctlInit); F(ctlClose); F(ctlEnumerateDevices); F(ctlEnumerateDisplayOutputs); F(ctlGetDisplayProperties); F(ctlPixelTransformationGetConfig); F(ctlPixelTransformationSetConfig);
#undef F
    bool ok = false; ctl_api_handle_t api = nullptr; ctl_init_args_t a{}; a.Size = sizeof a; a.AppVersion = CTL_IMPL_VERSION;
    if (ctlInit_ && ctlClose_ && ctlEnumerateDevices_ && ctlEnumerateDisplayOutputs_ && ctlGetDisplayProperties_ && ctlPixelTransformationGetConfig_ && ctlPixelTransformationSetConfig_ && !ctlInit_(&a, &api)) {
        uint32_t n = 0; ctlEnumerateDevices_(api, &n, nullptr); std::vector<ctl_device_adapter_handle_t> dv(n); if (n) ctlEnumerateDevices_(api, &n, dv.data());
        for (auto d : dv) {
            uint32_t m = 0; ctlEnumerateDisplayOutputs_(d, &m, nullptr); std::vector<ctl_display_output_handle_t> outs(m); if (m) ctlEnumerateDisplayOutputs_(d, &m, outs.data());
            for (auto o : outs) {
                ctl_display_properties_t p{}; p.Size = sizeof p;
                if (ctlGetDisplayProperties_(o, &p) || !(p.DisplayConfigFlags & CTL_DISPLAY_CONFIG_FLAG_DISPLAY_ACTIVE)) continue;
                ctl_pixtx_pipe_get_config_t g{}; g.Size = sizeof g; g.QueryType = CTL_PIXTX_CONFIG_QUERY_TYPE_CAPABILITY;
                if (ctlPixelTransformationGetConfig_(o, &g) || !g.NumBlocks) continue;
                std::vector<ctl_pixtx_block_config_t> b(g.NumBlocks); for (auto& x : b) x.Size = sizeof x; g.pBlockConfigs = b.data();
                if (ctlPixelTransformationGetConfig_(o, &g)) continue;
                ctl_pixtx_block_config_t* mb = nullptr;      // ultima matriz 3x3 do caminho (depois da gama)
                for (auto& x : b) if (x.BlockType == CTL_PIXTX_BLOCK_TYPE_3X3_MATRIX) mb = &x;
                if (!mb) continue;
                ctl_pixtx_pipe_set_config_t s{}; s.Size = sizeof s; s.NumBlocks = 1; s.pBlockConfigs = mb;
                if (pc == 100) s.OpertaionType = CTL_PIXTX_CONFIG_OPERTAION_TYPE_RESTORE_DEFAULT;
                else {
                    s.OpertaionType = CTL_PIXTX_CONFIG_OPERTAION_TYPE_SET_CUSTOM; s.Flags = CTL_PIXTX_PIPE_SET_CONFIG_FLAG_PERSIST_ACROSS_POWER_EVENTS;
                    auto& c = mb->Config.MatrixConfig; c = {}; c.Size = sizeof c; const double l[3] = {.2126, .7152, .0722}; double k = pc / 100.0;
                    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) c.Matrix[i][j] = (1 - k) * l[j] + (i == j ? k : 0);
                }
                auto r = ctlPixelTransformationSetConfig_(o, &s);
                if (!r) ok = true; else logf("saturacao Intel: %x", r);
            }
        }
        ctlClose_(api);
    }
    FreeLibrary(h); return ok;
}

static bool nvidiaSaturation(int pc) {                       // so' vale para telas ligadas direto na RTX
    HMODULE h = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto q = h ? (void* (*)(uint32_t))GetProcAddress(h, "nvapi_QueryInterface") : nullptr;
    if (!q) return false;
    struct Dvc { uint32_t version; int cur, min, max; };
    auto init = (int (*)())q(0x0150E828); auto uninit = (int (*)())q(0xD22BDD7E); auto en = (int (*)(int, void**))q(0x9ABDD40D);
    auto get = (int (*)(void*, uint32_t, Dvc*))q(0x4085DE45); auto set = (int (*)(void*, uint32_t, int))q(0x172409B4);
    bool ok = false;
    if (init && en && get && set && !init()) {
        void* d; for (int i = 0; i < 8 && !en(i, &d); i++) {
            Dvc v{sizeof(Dvc) | 1 << 16, 0, 0, 0}; if (get(d, 0, &v)) continue;
            int lv = pc >= 100 ? (pc - 100) * v.max / 100 : (100 - pc) * v.min / 100;
            if (!set(d, 0, lv)) ok = true;
        }
        if (uninit) uninit();
    }
    FreeLibrary(h); return ok;
}
bool applySaturation(int pc) {
    pc = pc < 0 ? 0 : pc > 200 ? 200 : pc;
    bool a = intelSaturation(pc), b = nvidiaSaturation(pc); return a || b;
}
