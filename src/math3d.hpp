#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pp {

static constexpr float kPi = 3.14159265358979323846f;
static constexpr float kTwoPi = 6.28318530717958647692f;
static constexpr float kDeg2Rad = kPi / 180.0f;

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
};

struct Vec4 {
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
};

inline float dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline float length(const Vec3& v) {
    return std::sqrt(dot(v, v));
}

inline Vec3 normalize(const Vec3& v) {
    const float l = length(v);
    if (l < 1e-7f) return {0.0f, 1.0f, 0.0f};
    return v * (1.0f / l);
}

inline float clampf(float v, float lo, float hi) {
    return std::max(lo, std::min(hi, v));
}

inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

inline Vec3 lerp3(const Vec3& a, const Vec3& b, float t) {
    return {lerpf(a.x, b.x, t), lerpf(a.y, b.y, t), lerpf(a.z, b.z, t)};
}

inline float smoothstep(float edge0, float edge1, float x) {
    const float t = clampf((x - edge0) / std::max(1e-6f, edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Row-major 4x4 matrix (HLSL mul(float4(v, 1), M) with DirectX left-handed clip space z in [0, 1])
struct Mat4 {
    float m[16]{};

    static Mat4 identity() {
        Mat4 r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
        return r;
    }

    static Mat4 translation(const Vec3& t) {
        Mat4 r = identity();
        r.m[12] = t.x;
        r.m[13] = t.y;
        r.m[14] = t.z;
        return r;
    }

    static Mat4 scaling(float sx, float sy, float sz) {
        Mat4 r{};
        r.m[0] = sx;
        r.m[5] = sy;
        r.m[10] = sz;
        r.m[15] = 1.0f;
        return r;
    }

    static Mat4 rotation_y(float rad) {
        Mat4 r = identity();
        const float c = std::cos(rad), s = std::sin(rad);
        r.m[0] = c;  r.m[2] = -s;
        r.m[8] = s;  r.m[10] = c;
        return r;
    }

    static Mat4 rotation_x(float rad) {
        Mat4 r = identity();
        const float c = std::cos(rad), s = std::sin(rad);
        r.m[5] = c;  r.m[6] = s;
        r.m[9] = -s; r.m[10] = c;
        return r;
    }

    static Mat4 rotation_z(float rad) {
        Mat4 r = identity();
        const float c = std::cos(rad), s = std::sin(rad);
        r.m[0] = c;  r.m[1] = s;
        r.m[4] = -s; r.m[5] = c;
        return r;
    }

    static Mat4 look_at_lh(const Vec3& eye, const Vec3& target, const Vec3& up) {
        const Vec3 zaxis = normalize(target - eye);
        const Vec3 xaxis = normalize(cross(up, zaxis));
        const Vec3 yaxis = cross(zaxis, xaxis);

        Mat4 r = identity();
        r.m[0] = xaxis.x; r.m[1] = yaxis.x; r.m[2]  = zaxis.x; r.m[3]  = 0.0f;
        r.m[4] = xaxis.y; r.m[5] = yaxis.y; r.m[6]  = zaxis.y; r.m[7]  = 0.0f;
        r.m[8] = xaxis.z; r.m[9] = yaxis.z; r.m[10] = zaxis.z; r.m[11] = 0.0f;
        r.m[12] = -dot(xaxis, eye);
        r.m[13] = -dot(yaxis, eye);
        r.m[14] = -dot(zaxis, eye);
        r.m[15] = 1.0f;
        return r;
    }

    static Mat4 perspective_fov_lh(float fov_y_rad, float aspect, float znear, float zfar) {
        const float ys = 1.0f / std::tan(fov_y_rad * 0.5f);
        const float xs = ys / std::max(0.01f, aspect);
        const float q = zfar / (zfar - znear);
        Mat4 r{};
        r.m[0]  = xs;
        r.m[5]  = ys;
        r.m[10] = q;
        r.m[11] = 1.0f;
        r.m[14] = -znear * q;
        return r;
    }

    static Mat4 transpose(const Mat4& a) {
        Mat4 r{};
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                r.m[row * 4 + col] = a.m[col * 4 + row];
            }
        }
        return r;
    }
};

inline Mat4 operator*(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a.m[row * 4 + k] * b.m[k * 4 + col];
            }
            r.m[row * 4 + col] = sum;
        }
    }
    return r;
}

inline bool project_point_lh(const Mat4& vp, const Vec3& p, float vp_w, float vp_h, Vec2& out_scr, float& out_depth) {
    const float cx = p.x * vp.m[0] + p.y * vp.m[4] + p.z * vp.m[8]  + vp.m[12];
    const float cy = p.x * vp.m[1] + p.y * vp.m[5] + p.z * vp.m[9]  + vp.m[13];
    const float cz = p.x * vp.m[2] + p.y * vp.m[6] + p.z * vp.m[10] + vp.m[14];
    const float cw = p.x * vp.m[3] + p.y * vp.m[7] + p.z * vp.m[11] + vp.m[15];
    if (cw <= 1e-4f) return false;
    const float inv_w = 1.0f / cw;
    const float nx = cx * inv_w;
    const float ny = cy * inv_w;
    out_depth = cz * inv_w;
    out_scr.x = (nx * 0.5f + 0.5f) * vp_w;
    out_scr.y = (0.5f - ny * 0.5f) * vp_h;
    return out_depth >= 0.0f && out_depth <= 1.0f;
}

inline bool ray_sphere_intersect(const Vec3& orig, const Vec3& dir_unit, const Vec3& center, float radius, float& out_t) {
    const Vec3 oc = orig - center;
    const float b = dot(oc, dir_unit);
    const float c = dot(oc, oc) - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0f) return false;
    const float sd = std::sqrt(disc);
    float t = -b - sd;
    if (t <= 0.0f) {
        t = -b + sd;
        if (t <= 0.0f) return false;
    }
    out_t = t;
    return true;
}

inline void build_camera_ray_lh(const Vec3& eye,
                                const Vec3& target,
                                const Vec3& up,
                                float fov_y_rad,
                                float vp_w,
                                float vp_h,
                                float sx,
                                float sy,
                                Vec3& out_orig,
                                Vec3& out_dir) {
    const Vec3 fwd = normalize(target - eye);
    const Vec3 right = normalize(cross(up, fwd));
    const Vec3 cam_up = cross(fwd, right);

    const float aspect = std::max(0.01f, vp_w / std::max(1.0f, vp_h));
    const float tan_half = std::tan(fov_y_rad * 0.5f);
    const float ndc_x = (sx / std::max(1.0f, vp_w)) * 2.0f - 1.0f;
    const float ndc_y = 1.0f - (sy / std::max(1.0f, vp_h)) * 2.0f;

    out_orig = eye;
    out_dir = normalize(fwd + right * (ndc_x * aspect * tan_half) + cam_up * (ndc_y * tan_half));
}

inline uint32_t abgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return (static_cast<uint32_t>(a) << 24) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(g) << 8)  |
           static_cast<uint32_t>(r);
}

// Fast deterministic 3D value noise / fBm for procedural planetary albedos & lunar relief
inline float hash31(float x, float y, float z) {
    float h = std::sin(x * 127.1f + y * 311.7f + z * 74.7f) * 43758.5453123f;
    return h - std::floor(h);
}

inline float noise3(const Vec3& p) {
    const float ix = std::floor(p.x), iy = std::floor(p.y), iz = std::floor(p.z);
    float fx = p.x - ix, fy = p.y - iy, fz = p.z - iz;
    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    fz = fz * fz * (3.0f - 2.0f * fz);

    const float n000 = hash31(ix,     iy,     iz);
    const float n100 = hash31(ix + 1, iy,     iz);
    const float n010 = hash31(ix,     iy + 1, iz);
    const float n110 = hash31(ix + 1, iy + 1, iz);
    const float n001 = hash31(ix,     iy,     iz + 1);
    const float n101 = hash31(ix + 1, iy,     iz + 1);
    const float n011 = hash31(ix,     iy + 1, iz + 1);
    const float n111 = hash31(ix + 1, iy + 1, iz + 1);

    const float nx00 = lerpf(n000, n100, fx);
    const float nx10 = lerpf(n010, n110, fx);
    const float nx01 = lerpf(n001, n101, fx);
    const float nx11 = lerpf(n011, n111, fx);
    const float nxy0 = lerpf(nx00, nx10, fy);
    const float nxy1 = lerpf(nx01, nx11, fy);
    return lerpf(nxy0, nxy1, fz);
}

inline float fbm3(Vec3 p, int octaves = 5) {
    float sum = 0.0f;
    float amp = 0.5f;
    float norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * noise3(p);
        norm += amp;
        p = {p.x * 2.03f + 13.7f, p.y * 2.07f + 7.3f, p.z * 2.01f + 29.1f};
        amp *= 0.5f;
    }
    return sum / std::max(1e-5f, norm);
}

} // namespace pp
