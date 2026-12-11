#pragma once
#include <algorithm>
#include <functional>
#include <cmath>

inline constexpr float pi = 3.1415927f;
static constexpr float DEG_RAD2 = pi / 360.0f;
static constexpr float DEG_RAD = 180.0f / pi;
static constexpr float RAD_DEG = pi / 180.f;

template<typename T>
struct Vec2 {
    union {
        struct {
            T x, y;
        };
        T arr[2];
    };

    constexpr Vec2(T x = 0, T y = 0) : x{x}, y{y} {}

    Vec2<T> add(const Vec2<T>& o) const {
        return Vec2<T>(x + o.x, y + o.y);
    }

    Vec2<T> sub(const Vec2<T>& o) const {
        return Vec2<T>(x - o.x, y - o.y);
    }

    Vec2<T> mul(const Vec2<T>& o) const {
        return Vec2<T>(x * o.x, y * o.y);
    }

    Vec2<T> div(const Vec2<T>& o) const {
        return Vec2<T>(x / o.x, y / o.y);
    }

    template<typename Y>
    Vec2<Y> CastTo() const {
        return Vec2<Y>((Y)x, (Y)y);
    }
};

template<typename T>
struct Vec3 {
    union {
        struct {
            T x, y, z;
        };
        T arr[3];
    };

    constexpr Vec3(T x = 0, T y = 0, T z = 0) : x{x}, y{y}, z{z} {}

    bool operator==(const Vec3<T>& other) const {
        return (x == other.x && y == other.y && z == other.z);
    }
    Vec3<T> operator-(const Vec3<T> other) const {
        return Vec3<T>(x - other.x, y - other.y, z - other.z);
    }
    Vec3<T> add(const Vec3<T>& o) const {
        return Vec3<T>(x + o.x, y + o.y, z + o.z);
    }

    Vec3<T> operator*(T scalar) const {
        return Vec3<T>(x * scalar, y * scalar, z * scalar);
    }
    Vec3<T> operator/(T scalar) const {
        return Vec3<T>(x / scalar, y / scalar, z / scalar);
    }
    friend Vec3<T> operator*(T scalar, const Vec3<T>& v) {
        return Vec3<T>(v.x * scalar, v.y * scalar, v.z * scalar);
    }

    Vec3<T> add(const T o) const {
        return Vec3<T>(x + o, y + o, z + o);
    }

    Vec3<T> add(const T _x, const T _y, const T _z) const {
        return Vec3<T>(x + _x, y + _y, z + _z);
    }

    Vec3<T> sub(const Vec3<T>& o) const {
        return Vec3<T>(x - o.x, y - o.y, z - o.z);
    }

    Vec3<T> sub(const T o) const {
        return Vec3<T>(x - o, y - o, z - o);
    }

    Vec3<T> sub(const T _x, const T _y, const T _z) const {
        return Vec3<T>(x - _x, y - _y, z - _z);
    }

    Vec3<T> mul(const Vec3<T>& o) const {
        return Vec3<T>(x * o.x, y * o.y, z * o.z);
    }

    Vec3<T> div(const Vec3<T>& o) const {
        return Vec3<T>(x / o.x, y / o.y, z / o.z);
    }

    Vec3<T> floor() const {
        return Vec3<T>(floorf(x), floorf(y), floorf(z));
    };

    float squaredlen() const {
        return (float)(x * x + y * y + z * z);
    }

    float squaredxzlen() const {
        return (float)(x * x + z * z);
    }

    float squared_y() const {
        return (float)(y * y);
    }

    float magnitude() const {
        return std::sqrt(squaredlen());
    }

    float dist(const Vec3<T>& v3) const {
        return this->sub(v3).magnitude();
    }

    Vec3<T> normalize() const {
        const float& mag = this->magnitude();
        return Vec3<T>(this->x / mag, this->y / mag, this->z / mag);
    }
    Vec3<T> lerp(const Vec3<T>& other, float tx, float ty, float tz) const {
        Vec3<T> result;
        result.x = x + tx * (other.x - x);
        result.y = y + ty * (other.y - y);
        result.z = z + tz * (other.z - z);
        return result;
    }

    Vec3<T> lerp(const Vec3<T>& other, float t) const {
        return this->lerp(other, t, t, t);
    }

    Vec2<float> CalcAngle(const Vec3<float>& dst) {
        Vec3<float> diff = dst.sub(*this);

        diff.y = diff.y / diff.magnitude();
        Vec2<float> angles;
        angles.x = asinf(diff.y) * -DEG_RAD;
        angles.y = (float)-atan2f(diff.x, diff.z) * DEG_RAD;

        return angles;
    }

    template<typename Y>
    Vec3<Y> CastTo() const {
        return Vec3<Y>((Y)x, (Y)y, (Y)z);
    }
};

namespace std {
    template <>
    struct hash<Vec3<int>> {
        size_t operator()(const Vec3<int>& key) const {
            return std::hash<int>()(key.x) ^ std::hash<int>()(key.y) ^ std::hash<int>()(key.z);
        }
    };
}

template<typename T>
struct vec4 {
    union {
        struct {
            T x, y, z, w;
        };
        T arr[4];
    };

    vec4(T x = 0, T y = 0, T z = 0, T w = 0) {
        this->x = x;
        this->y = y;
        this->z = z;
        this->w = w;
    }

    inline bool contains(const Vec2<float>& point) const {
        if (point.x < x || point.y < y)
            return false;

        if (point.x > z || point.y > w)
            return false;
        return true;
    }
};

struct AABB {
    Vec3<float> lower;
    Vec3<float> upper;

    bool operator==(const AABB& other) const {
        return (lower == other.lower && upper == other.upper);
    }

    Vec3<float> get_center() const {
        return (lower.add(upper)).div(Vec3<float>(2.f, 2.f, 2.f));
    }

    bool intersects(const AABB& aabb) const {
        return aabb.upper.x > lower.x && upper.x > aabb.lower.x &&
            aabb.upper.y > lower.y && upper.y > aabb.lower.y &&
            aabb.upper.z > lower.z && upper.z > aabb.lower.z;
    }

    bool intersects_y(const AABB& aabb) const {
        return aabb.upper.y > lower.y && upper.y > aabb.lower.y;
    }

    bool intersects_xz(const AABB& aabb) const {
        return aabb.upper.x > lower.x && upper.x > aabb.lower.x &&
            aabb.upper.z > lower.z && upper.z > aabb.lower.z;
    }
};

typedef Vec3<int> BlockPos;

namespace math {
    inline float lerp(float start, float end, float t) {
        return start + ((end - start) * t);
    }

    inline float wrap(float value, float min, float max) {
        return fmod(fmod(value - min, max - min) + (max - min), max - min) + min;
    }

    inline float normalize_angle(float angle) {
        while (angle > 180.f) angle -= 360.f;
        while (angle <= -180.f) angle += 360.f;
        return angle;
    }

    inline Vec2<float> norm_angles(const Vec2<float>& v) {
        return Vec2<float>(normalize_angle(v.x), normalize_angle(v.y));
    }
}
