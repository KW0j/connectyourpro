#pragma once
#include "MotionView.h"
#include <vector>
#include <array>

// Model space: X across the grips, Y out of the face, Z towards the player.
// The grip tips are about two units apart. Geometry is generated once on the CPU.
namespace preview {
using V = PadVec;
inline V operator+(V a,V b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
inline V operator-(V a,V b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
inline V operator*(V a,float k) { return {a.x*k,a.y*k,a.z*k}; }
inline V cross(V a,V b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
inline V unit(V a) { return a*(1.f/(std::max)(1e-8f,std::hypot(a.x,a.y,a.z))); }
inline float curve(float t) { t=std::clamp(t,0.f,1.f); return t*t*(3-2*t); }
inline float rounded(float v,float power) { return std::copysign(std::pow(std::abs(v),power),v); }
constexpr float tau=2*std::numbers::pi_v<float>;

enum Finish { Shell, Rubber, Key, Silver, Rim, Recess, Graphite, Inlay, Bridge, DPad, Thumb };
struct Vertex { V p,n; float finish; };
struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<unsigned> indices;

    // Sample a swept surface with one closed and one open parameter. Tangents
    // are evaluated across the seam so reflections remain continuous.
    template<class Surface>
    void sweep(int rows,int segments,Finish finish,Surface pos) {
        const auto first=unsigned(vertices.size());
        for (int i=0;i<=rows;++i) {
            float t=float(i)/rows;
            for (int j=0;j<segments;++j) {
                float a=tau*(j+.5f)/segments;
                auto along=pos((std::min)(1.f,t+.001f),a)-pos((std::max)(0.f,t-.001f),a);
                auto around=pos(t,a+.001f)-pos(t,a-.001f);
                vertices.push_back({pos(t,a),unit(cross(around,along)),float(finish)});
                if (i==rows) continue;
                unsigned p=first+i*segments+j,q=first+i*segments+(j+1)%segments;
                indices.insert(indices.end(),{p,q,p+segments,q,q+segments,p+segments});
            }
        }
    }

    // X, leading edge, grip edge, face height, rear depth.
    static V shell(float t,float a) {
        struct Section { float x,front,end,top,bottom; };
        static constexpr Section stations[] = {
            {0,-.655f,.29f,.160f,-.155f},
            {.22f,-.652f,.29f,.160f,-.157f},
            {.395f,-.645f,.291f,.160f,-.177f},
            {.454f,-.641f,.316f,.160f,-.206f},
            {.515f,-.635f,.438f,.160f,-.251f},
            {.598f,-.626f,.612f,.159f,-.294f},
            {.687f,-.594f,.708f,.158f,-.315f},
            {.766f,-.538f,.727f,.152f,-.315f},
            {.82f,-.46f,.71f,.137f,-.293f},
            {.861f,-.346f,.656f,.098f,-.243f},
            {.893f,-.173f,.547f,.027f,-.18f},
            {.913f,.064f,.448f,-.057f,-.145f},
            {.92f,.275f,.28f,-.11f,-.111f}
        };
        constexpr int last=int(std::size(stations))-1;
        float s=std::abs(2*t-1)*last;
        int i=(std::min)(int(s),last-1);
        auto cubic=[&](float Section::* field) {
            float p=stations[i].*field,q=stations[i+1].*field;
            float m=i ? (q-stations[i-1].*field)*.5f : (field==&Section::x ? q-p : 0.f);
            float n=i+1<last ? (stations[i+2].*field-p)*.5f : q-p;
            float f=s-i;
            return p+f*(m+f*(3*(q-p)-2*m-n+f*(2*(p-q)+m+n)));
        };
        float x=cubic(&Section::x), front=cubic(&Section::front), end=cubic(&Section::end);
        float top=cubic(&Section::top), bottom=cubic(&Section::bottom);
        float grip=curve((x-.41f)/.49f);
        float z=std::lerp(front,end,.5f+.5f*rounded(std::sin(a),.58f+.23f*grip));
        float y=std::lerp(bottom,top,.5f+.5f*rounded(std::cos(a),.59f+.18f*grip));
        y-=grip*.172f*curve((z-.05f)/.63f);
        x+=grip*.12f*(z+.37f);
        return {t<.5f ? -x : x,y,z};
    }

    // Rounded rectangular and circular caps with bevels on both edges.
    void cap(V center,V half,Finish finish,float exponent=1,float yaw=0,float roll=0,float pitch=0) {
        sweep(14,32,finish,[=](float t,float a) {
            float b=(t-.5f)*tau*.5f;
            float r=rounded((std::max)(0.f,std::cos(b)),.38f);
            float x=half.x*r*rounded(std::cos(a),exponent);
            float z=half.z*r*rounded(std::sin(a),exponent);
            float y=half.y*rounded(std::sin(b),.38f);
            float u=x*std::cos(yaw)-z*std::sin(yaw);
            float v=x*std::sin(yaw)+z*std::cos(yaw);
            float h=y*std::cos(roll)+u*std::sin(roll);
            return center+V{u*std::cos(roll)-y*std::sin(roll),
                            h*std::cos(pitch)-v*std::sin(pitch),
                            h*std::sin(pitch)+v*std::cos(pitch)};
        });
    }
    void stick(float x,float z) {
        cap({x,.136f,z},{.182f,.045f,.182f},Graphite);
        cap({x,.152f,z},{.152f,.032f,.152f},Recess);
        cap({x,.162f,z},{.127f,.049f,.127f},Silver);
        cap({x,.207f,z},{.052f,.05f,.052f},Silver);
        cap({x,.243f,z},{.122f,.026f,.122f},Rubber);
        cap({x,.252f,z},{.117f,.023f,.117f},Thumb);
    }

    // The white pieces sit on the port edge, not on the face. The two
    // switch banks taper in opposite directions and wrap around each corner.
    static float edge(float x) {
        return -.666f+.052f*x*x+.123f*std::pow(std::abs(x)/.8f,6.f);
    }
    void shoulder(float side,bool trigger) {
        sweep(28,96,Silver,[=](float t,float a) {
            float b=(t-.5f)*tau*.5f;
            // Equal angular samples on a rounded rectangle keep the broad
            // contact surface smooth even at the curved trigger tip.
            float c=std::cos(a),s=std::sin(a);
            float r=rounded((std::max)(0.f,std::cos(b)),.31f)
                    /std::pow(c*c*c*c*c*c+s*s*s*s*s*s,1.f/6);
            float u=.5f+.5f*r*c;
            float v=.5f+.5f*r*s;
            float depth=.5f+.5f*rounded(std::sin(b),.55f);
            float inner=trigger ? .473f-.095f*v : .341f-.068f*v;
            float outer=trigger ? .714f+.057f*v : .778f-.047f*v;
            float x=std::lerp(inner,outer,u);
            float corner=curve((x-.51f)/.27f);
            float hi=trigger ? -.097f+.039f*corner : .093f-.078f*corner;
            float lo=trigger ? -.284f+.048f*u*u*u : -.047f+.03f*corner;
            float y=std::lerp(lo,hi,v);
            // Finger ledge rolls back into the grip. The bearing end is
            // thicker, with a shallower concave bed near the middle.
            float ledge=curve(1-v);
            float crown=curve(u/.28f)*(1-curve((u-.28f)/.72f));
            float lift=trigger ? .016f+ledge*(.024f+.012f*crown) : .018f+.018f*crown;
            float z=edge(x)-lift+(1-depth)*(trigger ? .112f : .094f);
            if (trigger) y+=.072f*curve((.57f-depth)/.57f)*(1-v);
            return V{side*x,y,z};
        });
    }
    void portPanel() {
        // The narrow separator continues between L/R and ZL/ZR. Only the
        // central insert reaches the underside, leaving the ledges exposed.
        sweep(24,128,Bridge,[](float t,float a) {
            float b=(t-.5f)*tau*.5f;
            float r=rounded((std::max)(0.f,std::cos(b)),.3f);
            float u=r*rounded(std::cos(a),.32f);
            float v=r*rounded(std::sin(a),.32f);
            float x=u*(.399f-.096f*v);
            float y=-.073f+.165f*v-.016f*x*x;
            float z=edge(x)+.062f-.07f*rounded(std::sin(b),.28f)+.009f*v*v;
            if (v<0) y+=.08f*curve(-v)*curve((.5f-t)*2);
            return V{x,y,z};
        });
        sweep(16,96,Bridge,[](float t,float a) {
            float b=(t-.5f)*tau*.5f;
            float r=rounded((std::max)(0.f,std::cos(b)),.36f);
            float x=.771f*r*rounded(std::cos(a),.52f);
            float y=-.071f+.036f*curve((std::abs(x)-.51f)/.27f)+.036f*r*rounded(std::sin(a),.42f);
            float z=edge(x)+.026f-.028f*rounded(std::sin(b),.35f);
            return V{x,y,z};
        });
        cap({0,-.083f,-.666f},{.062f,.025f,.012f},Graphite,.47f);
        cap({0,-.083f,-.678f},{.053f,.017f,.004f},Recess,.53f);
        cap({0,-.083f,-.682f},{.037f,.004f,.003f},Rim,.4f);
        cap({-.145f,-.083f,-.669f},{.029f,.029f,.008f},Recess);
        cap({-.145f,-.083f,-.676f},{.024f,.024f,.009f},Silver);
        cap({.15f,-.083f,-.671f},{.009f,.009f,.004f},Recess);
        for (int i=0;i<4;i++)
            cap({(i-1.5f)*.052f,.019f,-.671f},{.010f,.010f,.005f},Graphite,.27f);
    }
    Mesh() {
        sweep(144,80,Shell,shell);
        portPanel();
        stick(-.54f,-.266f);
        stick(.247f,.004f);
        for (int i=0;i<4;i++) {
            float a=i*tau/4;
            float x=.518f+.161f*std::cos(a),z=-.267f+.14f*std::sin(a);
            cap({x,.145f,z},{.092f,.023f,.092f},Recess);
            cap({x,.169f,z},{.078f,.034f,.078f},Key);
        }
        for (int i=0;i<2;++i) {
            V size=i ? V{.053f,.032f,.15f} : V{.15f,.032f,.053f};
            cap({-.286f,.144f,.012f},size*1.1f,Recess,.24f);
            cap({-.286f,.17f,.012f},size,DPad,.23f);
        }
        for (float side:{-1.f,1.f}) {
            float x=.24f*side;
            cap({x,.16f,-.421f},{.052f,.03f,.052f},Key);
            cap({x,.191f,-.421f},{.023f,.003f,.005f},Inlay,.22f);
            if (side>0) cap({x,.191f,-.421f},{.005f,.003f,.023f},Inlay,.22f);
            cap({side*.12f,.164f,-.267f},{.046f,.02f,.046f},Key,side>0 ? 1.f : .32f);
            shoulder(side,false);
            shoulder(side,true);
        }
        cap({0,.156f,.163f},{.044f,.017f,.044f},Key,.35f);
        cap({0,-.003f,-.654f},{.086f,.034f,.009f},Rim,.52f);
        cap({0,-.003f,-.66f},{.073f,.024f,.008f},Recess,.52f);
        cap({.19f,.002f,-.647f},{.035f,.034f,.014f},Key);
        cap({0,0,.29f},{.044f,.043f,.009f},Recess);
    }
};
} // namespace preview
