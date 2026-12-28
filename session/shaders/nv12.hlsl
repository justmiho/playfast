// 硬解显存纹理（BT.709，limited range）-> RGB，画一个铺满视口的三角形：
//   - ps_main   : PF_FRAME_FORMAT_D3D11_NV12   (4:2:0，t0 = R8 Y 平面，t1 = R8G8 UV 半分辨率色度左对齐平面)
//   - ps_yuv444 : PF_FRAME_FORMAT_D3D11_YUV444 (4:4:4，t0 = R8 3 切片纹理数组：slice 0 = Y, 1 = U, 2 = V)
//   - ps_ayuv   : PF_FRAME_FORMAT_D3D11_AYUV   (4:4:4，t0 = R8G8B8A8 视图下的 AYUV 纹理：.x = V, .y = U, .z = Y)

cbuffer Params : register(b0)
{
    float2 uv_scale;      // 画面有效区域占整张纹理的比例（纹理按对齐填充，可能比画面大）
    float2 luma_max;      // 全分辨率平面采样坐标上限，防止缩放时把有效区域外面的填充像素混进来
    float2 chroma_max;    // 4:2:0 半分辨率色度平面采样坐标上限
    float2 chroma_offset; // 4:2:0 色度左对齐修正
};

Texture2DArray<float4> tex_plane0 : register(t0);
Texture2DArray<float2> tex_chroma : register(t1);
SamplerState linear_clamp : register(s0);

struct VsOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VsOutput vs_main(uint vertex_id : SV_VertexID)
{
    // 三个顶点 (0,0) (2,0) (0,2)，一个大三角形盖住整个视口。
    float2 corner = float2((vertex_id << 1) & 2, vertex_id & 2);
    VsOutput output;
    output.position = float4(corner * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.uv = corner * uv_scale;
    return output;
}

float4 yuv709_limited_to_rgb(float luma, float2 cbcr)
{
    float y = (luma - 16.0 / 255.0) * (255.0 / 219.0);
    float2 c = (cbcr - 128.0 / 255.0) * (255.0 / 224.0);

    float3 rgb;
    rgb.r = y + 1.5748 * c.y;
    rgb.g = y - 0.1873 * c.x - 0.4681 * c.y;
    rgb.b = y + 1.8556 * c.x;
    return float4(saturate(rgb), 1.0);
}

float4 ps_main(VsOutput input) : SV_Target
{
    float luma = tex_plane0.Sample(linear_clamp, float3(min(input.uv, luma_max), 0.0)).x;
    float2 chroma = tex_chroma.Sample(linear_clamp, float3(min(input.uv + chroma_offset, chroma_max), 0.0));
    return yuv709_limited_to_rgb(luma, chroma);
}

float4 ps_yuv444(VsOutput input) : SV_Target
{
    float2 uv = min(input.uv, luma_max);
    float y = tex_plane0.Sample(linear_clamp, float3(uv, 0.0)).x;
    float u = tex_plane0.Sample(linear_clamp, float3(uv, 1.0)).x;
    float v = tex_plane0.Sample(linear_clamp, float3(uv, 2.0)).x;
    return yuv709_limited_to_rgb(y, float2(u, v));
}

float4 ps_ayuv(VsOutput input) : SV_Target
{
    float2 uv = min(input.uv, luma_max);
    float4 vuya = tex_plane0.Sample(linear_clamp, float3(uv, 0.0));
    return yuv709_limited_to_rgb(vuya.z, vuya.yx);
}
