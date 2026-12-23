#pragma once
#include "common.h"
#include <d3d11.h>
// Captura da tela pelo Windows.Graphics.Capture, no ritmo pedido (Windows 11 24H2 em diante).
// Com a duplicacao da tela aberta, o Windows remonta cada quadro de um jogo em tela cheia, e o jogo perde FPS. Com esta, ele continua indo direto para o monitor.
class ScreenGrab {
public:
    ~ScreenGrab() { free(); }
    int open(ID3D11Device* dev, HMONITOR mon, int fps);       // 1 = capturando, 0 = agora nao deu, -1 = este Windows nao tem. Tudo na mesma thread
    void wait(int64_t t, HANDLE quit);                        // dorme ate' chegar imagem, passar t (100 ns) ou quit
    int next(Com<ID3D11Texture2D>& tex, int64_t& when, int& skipped);   // 1 = a imagem mais nova e a hora dela (now100), 0 = nada, -1 = captura perdida
    void done();                                              // devolve a imagem de next
    void close();                                             // para de capturar, mas guarda o que serve para reabrir
    void free();
    explicit operator bool() const { return on; }
private:
    struct Impl; Impl* p = nullptr; bool on = false;
};
