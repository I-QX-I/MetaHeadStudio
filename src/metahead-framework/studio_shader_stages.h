#pragma once
#include <d3d11.h>

// ImGui clears HS, DS and CS during its draw and leaves those three stages unbound.
template<class Shader>
class SavedStudioShaderStage {
    using Get = void (STDMETHODCALLTYPE ID3D11DeviceContext::*)(Shader**,ID3D11ClassInstance**,UINT*);
    using Set = void (STDMETHODCALLTYPE ID3D11DeviceContext::*)(Shader*,ID3D11ClassInstance* const*,UINT);
    ID3D11DeviceContext* context;
    Set restore;
    Shader* shader = nullptr;
    ID3D11ClassInstance* classes[D3D11_SHADER_MAX_INTERFACES]{};
    UINT count = D3D11_SHADER_MAX_INTERFACES;
public:
    SavedStudioShaderStage(ID3D11DeviceContext* ctx, Get get, Set set) : context(ctx), restore(set) {
        (context->*get)(&shader, classes, &count);
    }
    ~SavedStudioShaderStage() {
        if (shader) {
            (context->*restore)(shader, classes, count);
            shader->Release();
        }
        for (UINT i=0; i<count; ++i) if (classes[i]) classes[i]->Release();
    }
    SavedStudioShaderStage(const SavedStudioShaderStage&) = delete;
};
