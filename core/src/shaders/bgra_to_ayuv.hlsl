// 主机端 GPU 色彩空间转换与可选高质量降采样：BGRA（sRGB full range）-> AYUV（BT.709 limited range，YUV 4:4:4 无色度抽样）。
// 目标纹理（DXGI_FORMAT_AYUV）以 DXGI_FORMAT_R8G8B8A8_UNORM 创建 RTV，内存顺序为 VUYA：
//   .x (byte 0) = V (Cr), .y (byte 1) = U (Cb), .z (byte 2) = Y, .w (byte 3) = A。

cbuffer ConvertParams : register(b0)
{
    uint2 src_size;
    uint2 dst_size;
};

Texture2D<float4> tex_bgra : register(t0);

float4 vs_main(uint vertex_id : SV_VertexID) : SV_Position
{
    float2 corner = float2((vertex_id << 1) & 2, vertex_id & 2);
    return float4(corner * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 ps_main(float4 position : SV_Position) : SV_Target
{
    float3 rgb;
    if (src_size.x == dst_size.x && src_size.y == dst_size.y) {
        int2 px = int2(position.xy);
        rgb = tex_bgra.Load(int3(px, 0)).rgb;
    } else {
        // 精确几何面积积分（Fractional Box Area Filter）：
        // 按每个源像素对目标像素覆盖区域的真实重叠面积加权平均，保证任意缩小比例下 1px 细字与边框均被采样而不丢线。
        float2 out_px = floor(position.xy);
        float2 scale = float2(src_size) / float2(dst_size);
        float2 src0 = out_px * scale;
        float2 src1 = (out_px + 1.0) * scale;

        int x_start = max(int(floor(src0.x)), 0);
        int y_start = max(int(floor(src0.y)), 0);
        int x_end = min(int(ceil(src1.x)) - 1, int(src_size.x) - 1);
        int y_end = min(int(ceil(src1.y)) - 1, int(src_size.y) - 1);
        x_end = min(x_end, x_start + 15);
        y_end = min(y_end, y_start + 15);

        float3 accum = float3(0.0, 0.0, 0.0);
        float weight_sum = 0.0;
        [loop]
        for (int iy = y_start; iy <= y_end; ++iy) {
            float wy = max(min(float(iy + 1), src1.y) - max(float(iy), src0.y), 0.0);
            [loop]
            for (int ix = x_start; ix <= x_end; ++ix) {
                float wx = max(min(float(ix + 1), src1.x) - max(float(ix), src0.x), 0.0);
                float w = wx * wy;
                accum += tex_bgra.Load(int3(ix, iy, 0)).rgb * w;
                weight_sum += w;
            }
        }
        rgb = (weight_sum > 0.0) ? (accum / weight_sum) : tex_bgra.Load(int3(x_start, y_start, 0)).rgb;
    }

    float y_norm = 0.2126 * rgb.r + 0.7152 * rgb.g + 0.0722 * rgb.b;
    float cb = (rgb.b - y_norm) / 1.8556;
    float cr = (rgb.r - y_norm) / 1.5748;

    float y = (16.0 + 219.0 * y_norm) / 255.0;
    float u = (128.0 + 224.0 * cb) / 255.0;
    float v = (128.0 + 224.0 * cr) / 255.0;

    return float4(saturate(v), saturate(u), saturate(y), 1.0);
}
