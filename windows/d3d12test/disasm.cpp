#include <windows.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <vector>
int main(int c, char **v)
{
    FILE *f = std::fopen(v[1], "rb"); std::vector<char> b(1 << 24); size_t n = std::fread(b.data(), 1, b.size(), f);
    ID3DBlob *o = nullptr;
    if (FAILED(D3DDisassemble(b.data(), n, 0, nullptr, &o))) return 1;
    std::fwrite(o->GetBufferPointer(), 1, o->GetBufferSize() - 1, stdout);
}
