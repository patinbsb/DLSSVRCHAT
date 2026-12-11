extern thread_local bool g_d2StateSaved;

class SavedState {
    static constexpr UINT kCsSrv = 16;
    static constexpr UINT kCsUav = 8;
    static constexpr UINT kCsCb  = 4;
    static constexpr UINT kCsSmp = 2;
    ID3D11DeviceContext1* c;
    bool active = false, prevSaved = false;
    ComPtr<ID3D11ComputeShader> cs;
    ID3D11ShaderResourceView* srv[kCsSrv]{};
    ID3D11UnorderedAccessView* uav[kCsUav]{};
    ID3D11Buffer* cb[kCsCb]{};
    UINT cbFirst[kCsCb]{}, cbNum[kCsCb]{};
    ID3D11SamplerState* smp[kCsSmp]{};
    ID3D11ShaderResourceView* ps[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
    template <class T, size_t N> static void drop(T* (&a)[N]) { for (auto*& p : a) if (p) { p->Release(); p = nullptr; } }
public:
    SavedState(const SavedState&) = delete;
    SavedState& operator=(const SavedState&) = delete;
    explicit SavedState(ID3D11DeviceContext1* ctx) : c(ctx) {
        if (g_d2StateSaved) return;
        prevSaved = g_d2StateSaved;
        g_d2StateSaved = true;
        active = true;
        c->CSGetShader(&cs, nullptr, nullptr);
        c->CSGetShaderResources(0, kCsSrv, srv);
        c->CSGetUnorderedAccessViews(0, kCsUav, uav);
        c->CSGetConstantBuffers1(0, kCsCb, cb, cbFirst, cbNum);
        c->CSGetSamplers(0, kCsSmp, smp);
        c->PSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, ps);
    }
    ~SavedState() {
        if (!active) return;
        ID3D11UnorderedAccessView* none[kCsUav]{};
        c->CSSetUnorderedAccessViews(0, kCsUav, none, nullptr);   // ours off first: no conflicts
        c->CSSetShader(cs.Get(), nullptr, 0);
        c->CSSetShaderResources(0, kCsSrv, srv);
        UINT keep[kCsUav];
        for (auto& k : keep) k = UINT(-1);
        c->CSSetUnorderedAccessViews(0, kCsUav, uav, keep);
        c->CSSetConstantBuffers1(0, kCsCb, cb, cbFirst, cbNum);
        c->CSSetSamplers(0, kCsSmp, smp);
        c->PSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, ps);
        drop(srv); drop(uav); drop(cb); drop(smp); drop(ps);
        g_d2StateSaved = prevSaved;
    }
};


