#pragma once
#include "PadMesh.h"
#include "imgui.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

namespace preview {
using Microsoft::WRL::ComPtr;

// Render into an offscreen texture at twice the display resolution. The ImGui
// backend samples it linearly, so even subpixel seams have smooth edges.
class Renderer {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> vertices,indices,camera;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11ShaderResourceView> image;
    ComPtr<ID3D11DepthStencilView> depth;
    std::vector<V> bounds;
    unsigned count=0;
    bool attempted=false;
    static constexpr int W=560,H=400;
    struct Camera { float x[4],y[4],z[4]; };
    static constexpr char shader[]=R"(
cbuffer Camera : register(b0) { float4 rightDir,upDir,eyeDir; }
struct Input { float3 p:POSITION; float3 n:NORMAL; float finish:TEXCOORD0; };
struct Pixel { float4 p:SV_POSITION; float3 n:NORMAL; float3 local:TEXCOORD0; nointerpolation uint finish:TEXCOORD1; };
float3 view(float3 v) { return float3(dot(v,rightDir.xyz),dot(v,upDir.xyz),dot(v,eyeDir.xyz)); }
Pixel vertexMain(Input v) {
    Pixel o;
    float3 pos=view(v.p);
    o.p=float4(pos.x*rightDir.w,pos.y*upDir.w,.5-pos.z*.35,1);
    o.n=view(v.n);
    o.local=v.p;
    o.finish=(uint)v.finish;
    return o;
}
float stroke(float2 p,float2 a,float2 b) {
    float2 v=b-a;
    return length(p-a-v*saturate(dot(p-a,v)/dot(v,v)));
}
// Simple recessed legends. Distances are in the face plane so even an
// oblique view leaves them attached to their corresponding key caps.
float legend(float2 p) {
    float2 a=abs(p);
    if(a.x>a.y) {
        bool right=p.x>0;
        p.x-=sign(p.x)*.161;
        p.x=abs(p.x);
        if (right)
            return min(stroke(p,float2(0,-.033),float2(.026,.032)),
                       stroke(p,float2(0,.01),float2(.017,.01)));
        return min(stroke(p,float2(.025,-.032),float2(0,0)),
                   stroke(p,float2(0,0),float2(0,.032)));
    }
    if (p.y<0) return stroke(abs(p+float2(0,.14)),float2(0,0),float2(.024,.031));
    p.y=abs(p.y-.14);
    float d=stroke(p,float2(-.018,0),float2(-.018,.032));
    d=min(d,stroke(p,float2(-.018,0),float2(.005,0)));
    d=min(d,stroke(p,float2(-.018,.032),float2(.005,.032)));
    if (p.x>=.005) d=min(d,abs(length(p-float2(.005,.016))-.016));
    return d;
}
float4 pixelMain(Pixel i):SV_TARGET {
    float3 n=normalize(i.n);
    if(n.z<0) n=-n;
    float3 p=i.local;
    float3 base=float3(.245,.253,.277);
    float gloss=.115;
    float occlusion=1;
    if(i.finish==0) {
        float2 a=float2(abs(p.x),p.z);
        float grip=smoothstep(.57,.77,a.x+.5*a.y);
        base=lerp(base,float3(.145,.152,.167),grip);
        gloss=lerp(gloss,.06,grip);
        if (p.y>0) {
            // Inset perimeter of the faceplate and dark sockets around the sticks.
            float2 q=abs(float2(p.x,p.z+.204))-float2(.551,.169);
            float seam=length(max(q,0))+min(max(q.x,q.y),0)-.268;
            occlusion*=1-.42*(1-smoothstep(.002,.011,abs(seam)));
            float socket=min(length(p.xz-float2(-.54,-.266)),length(p.xz-float2(.247,.004)));
            occlusion*=.52+.48*smoothstep(.15,.202,socket);
            float2 b=abs(p.xz-float2(.518,-.267));
            float keyDist=min(length(b-float2(.161,0)),length(b-float2(0,.14)));
            occlusion*=.55+.45*smoothstep(.08,.112,keyDist);
        } else {
            // GL/GR are flush with the sloping back, following its curvature.
            base=lerp(float3(.177,.183,.194),float3(.142,.147,.162),grip);
            float2 uv=a-float2(.568,.076);
            uv.y+=.71*uv.x;
            uv.x-=.21*uv.y;
            float2 q=abs(uv)-float2(.056,.076);
            float d=length(max(q,0))+min(max(q.x,q.y),0)-.048;
            float gap=1-smoothstep(.002,.010,abs(d));
            base+=.022*(1-smoothstep(-.012,0,d));
            occlusion*=1-.74*gap;
            occlusion*=.82+.18*smoothstep(0,.14,abs(a.x-.39-.19*a.y));
        }
    } else if (i.finish==1) { base=float3(.125,.14,.17); gloss=.045; }
    else if (i.finish==2) {
        base=float3(.17,.18,.205); gloss=.17;
        if (p.x>.26 && p.y>.194 && p.z<-.03) {
            float d=legend(p.xz-float2(.518,-.267));
            base+=.61*(1-smoothstep(.002,.009,d));
        }
    }
    else if (i.finish==3) { base=float3(.75,.755,.765); gloss=.11; }
    else if (i.finish==4) { base=float3(.515,.52,.535); gloss=.17; }
    else if (i.finish==5) { base=float3(.048,.055,.073); gloss=.02; }
    else if (i.finish==6) { base=float3(.205,.214,.23); gloss=.11; }
    else if (i.finish==8) { base=float3(.67,.68,.70); gloss=.075; }
    else if (i.finish==9) {
        float2 offset=abs(p.xz-float2(-.286,.012));
        float u=max(offset.x,offset.y), v=min(offset.x,offset.y);
        float arrow=1-smoothstep(-.003,.003,max(.087-u,u+1.6*v-.116));
        base=lerp(float3(.17,.18,.20),float3(.68,.69,.70),arrow);
        gloss=.085;
    }
    else if (i.finish==10) {
        float d=min(length(p.xz-float2(-.54,-.266)),length(p.xz-float2(.247,.004)));
        base=float3(.18,.186,.20)+.045*smoothstep(.06,.099,d);
        base+=.085*(1-smoothstep(.002,.006,abs(d-.09)));
        gloss=.045;
    }
    else { base=float3(.76,.79,.84); }
    // Fine moulded plastic grain in model space, fixed to the shell as it turns.
    float3 cell=frac(floor(p*135)*float3(.1031,.103,.0973));
    cell+=dot(cell,cell.yxz+33.33);
    float grain=frac((cell.x+cell.y)*cell.z)-.5;
    base+=grain*((i.finish==0 || i.finish==10) ? .022 : .009);
    float3 key=normalize(float3(-.54,.79,.57));
    float3 fill=normalize(float3(.67,.42,-.22));
    float diffuse=.57+.51*saturate(dot(n,key))+.24*saturate(dot(n,fill));
    float spec=pow(saturate(dot(n,normalize(key+float3(0,0,1)))),28);
    float fresnel=pow(1-saturate(n.z),2.6);
    float3 color=base*diffuse+gloss*(spec+.6*pow(saturate(dot(n,fill)),10));
    color+=float3(.35,.47,.65)*fresnel*(.32+.25*n.y);
    return float4(color*occlusion,1);
}
)";

    bool init(ID3D11Device* d) {
        ComPtr<ID3DBlob> v,p;
        auto compile=[&](const char* entry,const char* profile,ID3DBlob** out) {
            ComPtr<ID3DBlob> errors;
            auto hr=D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,entry,profile,
                               D3DCOMPILE_OPTIMIZATION_LEVEL3,0,out,&errors);
            if (FAILED(hr) && errors) OutputDebugStringA((const char*)errors->GetBufferPointer());
            return SUCCEEDED(hr);
        };
        if (!compile("vertexMain","vs_4_0",&v) || !compile("pixelMain","ps_4_0",&p)) return false;
        if (FAILED(d->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vs)) ||
            FAILED(d->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&ps))) return false;
        const D3D11_INPUT_ELEMENT_DESC format[]={
            {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
            {"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,12,D3D11_INPUT_PER_VERTEX_DATA,0},
            {"TEXCOORD",0,DXGI_FORMAT_R32_FLOAT,0,24,D3D11_INPUT_PER_VERTEX_DATA,0}};
        if (FAILED(d->CreateInputLayout(format,3,v->GetBufferPointer(),v->GetBufferSize(),&layout))) return false;
        Mesh mesh;
        count=UINT(mesh.indices.size());
        for (size_t i=0;i<mesh.vertices.size();i+=13) bounds.push_back(mesh.vertices[i].p);
        auto buffer=[&](UINT type,UINT size,const void* ptr,ID3D11Buffer** out) {
            D3D11_BUFFER_DESC b{}; b.BindFlags=type; b.ByteWidth=size;
            b.Usage=ptr ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
            D3D11_SUBRESOURCE_DATA data{ptr,0,0};
            return SUCCEEDED(d->CreateBuffer(&b,ptr ? &data : nullptr,out));
        };
        if (!buffer(D3D11_BIND_VERTEX_BUFFER,UINT(mesh.vertices.size()*sizeof(Vertex)),mesh.vertices.data(),&vertices) ||
            !buffer(D3D11_BIND_INDEX_BUFFER,count*sizeof(unsigned),mesh.indices.data(),&indices) ||
            !buffer(D3D11_BIND_CONSTANT_BUFFER,sizeof(Camera),nullptr,&camera)) return false;
        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode=D3D11_FILL_SOLID; rs.CullMode=D3D11_CULL_NONE; rs.DepthClipEnable=TRUE;
        if (FAILED(d->CreateRasterizerState(&rs,&raster))) return false;
        D3D11_TEXTURE2D_DESC t{};
        t.Width=W; t.Height=H; t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
        t.Format=DXGI_FORMAT_D24_UNORM_S8_UINT;
        t.BindFlags=D3D11_BIND_DEPTH_STENCIL;
        ComPtr<ID3D11Texture2D> z,color;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&z)) ||
            FAILED(d->CreateDepthStencilView(z.Get(),nullptr,&depth))) return false;
        t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        t.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        return SUCCEEDED(d->CreateTexture2D(&t,nullptr,&color)) &&
               SUCCEEDED(d->CreateRenderTargetView(color.Get(),nullptr,&target)) &&
               SUCCEEDED(d->CreateShaderResourceView(color.Get(),nullptr,&image));
    }
public:
    ID3D11ShaderResourceView* draw(ID3D11Device* device,ID3D11DeviceContext* ctx,PadRotation pose) {
        if (!attempted) {
            attempted=true;
            if (!init(device)) return nullptr;
        }
        if (!image) return nullptr;
        PadRotation inverse{pose.w,-pose.x,-pose.y,-pose.z};
        V x=inverse.rotate({1,0,0}),y=inverse.rotate({0,.4f,-.9165151f}),z=inverse.rotate({0,.9165151f,.4f});
        float extent=.79f;
        for (V v:bounds) extent=(std::max)(extent,std::abs(v.x*y.x+v.y*y.y+v.z*y.z));
        const float k=.94f/extent;
        Camera c{{x.x,x.y,x.z,k*H/W},{y.x,y.y,y.z,k},{z.x,z.y,z.z,0}};
        ctx->UpdateSubresource(camera.Get(),0,nullptr,&c,0,0);
        D3D11_VIEWPORT viewport{0,0,float(W),float(H),0,1};
        ctx->RSSetViewports(1,&viewport);
        ctx->RSSetState(raster.Get());
        ctx->OMSetRenderTargets(1,target.GetAddressOf(),depth.Get());
        ctx->OMSetDepthStencilState(nullptr,0);
        ctx->OMSetBlendState(nullptr,nullptr,0xffffffff);
        const float clear[]={.065f,.08f,.106f,0};
        ctx->ClearRenderTargetView(target.Get(),clear);
        ctx->ClearDepthStencilView(depth.Get(),D3D11_CLEAR_DEPTH,1.f,0);
        UINT stride=sizeof(Vertex),offset=0;
        ctx->IASetVertexBuffers(0,1,vertices.GetAddressOf(),&stride,&offset);
        ctx->IASetIndexBuffer(indices.Get(),DXGI_FORMAT_R32_UINT,0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(layout.Get());
        ctx->VSSetShader(vs.Get(),nullptr,0);
        ctx->VSSetConstantBuffers(0,1,camera.GetAddressOf());
        ctx->PSSetShader(ps.Get(),nullptr,0);
        ctx->DrawIndexed(count,0,0);
        ctx->OMSetRenderTargets(0,nullptr,nullptr);
        return image.Get();
    }
};
} // namespace preview

inline void DrawPadPreview(ID3D11Device* device,ID3D11DeviceContext* context,PadRotation rotation,bool fresh) {
    static preview::Renderer renderer;
    const float width=ImGui::GetContentRegionAvail().x,height=200;
    auto origin=ImGui::GetCursorScreenPos();
    ImGui::Dummy({width,height});
    if (!ImGui::IsItemVisible()) return;
    auto* dl=ImGui::GetWindowDrawList();
    const ImVec2 c{origin.x+width*.5f,origin.y+height*.5f};
    dl->AddRectFilled(origin,{origin.x+width,origin.y+height},IM_COL32(17,21,29,255),10);
    dl->PushClipRect(origin,{origin.x+width,origin.y+height},true);
    for (float r:{64.f,98.f,132.f}) {
        for (int i=0;i<96;i++) {
            float a=i*preview::tau/96;
            dl->PathLineTo({c.x+r*std::cos(a),c.y+28+r*.38f*std::sin(a)});
        }
        dl->PathStroke(IM_COL32(61,70,88,98),ImDrawFlags_Closed,1.f);
    }
    auto* texture=renderer.draw(device,context,rotation);
    if (texture) {
        float w=(std::min)(width,280.f)*.5f,h=w/1.4f;
        dl->AddImage(reinterpret_cast<ImTextureID>(texture),{c.x-w,c.y-h},{c.x+w,c.y+h});
    }
    dl->AddCircleFilled({origin.x+11,origin.y+11},3.f, fresh ? IM_COL32(113,225,182,255) : IM_COL32(125,132,147,255));
    if (!texture || !fresh) dl->AddText({origin.x+22,origin.y+4},IM_COL32(191,198,213,255),
                                          texture ? "Waiting for motion..." : "3D preview unavailable");
    dl->PopClipRect();
}
