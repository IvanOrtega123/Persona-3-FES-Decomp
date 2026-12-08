// GS vertex shader. Compiled at build time with fxc (CMakeLists.txt).
struct VsIn { float2 xy : POSITION; float zf : ZF; uint zc : ZC; uint flags : FLAGS; float4 col : COLOR; float3 stq : STQ; float2 uv : UV; };
struct PsIn {
    float4 pos : SV_Position;
    noperspective float zf : ZF;
    nointerpolation uint zc : ZC;
    nointerpolation uint flags : FLAGS;
    noperspective float4 col : COLOR;
    nointerpolation float4 fcol : FCOLOR;
    noperspective float3 stq : STQ;
    noperspective float2 uv : UV;
};
PsIn main(VsIn v)
{
    PsIn o;
    o.pos = float4((v.xy.x + 0.5) / 1024.0 - 1.0, 1.0 - (v.xy.y + 0.5) / 1024.0, 0, 1);
    o.zf = v.zf;
    o.zc = v.zc;
    o.flags = v.flags;
    o.col = v.col;
    o.fcol = v.col;
    o.stq = v.stq;
    o.uv = v.uv;
    return o;
}
