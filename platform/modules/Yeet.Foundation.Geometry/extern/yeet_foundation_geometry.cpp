// yeet_foundation_geometry.cpp — 3D linear algebra (column-major, radians, double).
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#include "yeet_foundation_geometry.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Yeet::Foundation::Geometry {

// column-major index: row r, col c
static inline int IX(int r, int c) { return c * 4 + r; }

// ── Vec3 ─────────────────────────────────────────────────────────────────────
// x*x + y*y + z*z leaves the range of a Float long before the
// length does: for components around 1e160 the squares are infinite, so length answered
// inf and normalized answered the ZERO vector (1/inf) for a perfectly good direction; for
// components around 1e-170 the squares are 0. std::hypot computes the same root without
// the intermediate overflow or underflow, and normalized divides by the largest component
// first when the length itself is out of range.
double Vec3::length() const {
    // An infinite component is an infinite length. (libstdc++'s three-argument hypot scales
    // by the largest component and answers NaN for inf/inf.)
    if (::std::isinf(x) || ::std::isinf(y) || ::std::isinf(z)) return ::std::numeric_limits<double>::infinity();
    return ::std::hypot(x, y, z);
}

Vec3 Vec3::normalized() const {
    double len = length();
    if (!(len > 1e-12)) return Vec3(0, 0, 0);          // zero-length (or NaN) input -> zero vector
    if (::std::isinf(len)) {
        const double big = ::std::max({::std::fabs(x), ::std::fabs(y), ::std::fabs(z)});
        if (::std::isinf(big)) return Vec3(0, 0, 0);    // an infinite component has no direction
        const Vec3 scaled(x / big, y / big, z / big);
        const double l2 = ::std::hypot(scaled.x, scaled.y, scaled.z);
        return Vec3(scaled.x / l2, scaled.y / l2, scaled.z / l2);
    }
    double inv = 1.0 / len;
    return Vec3(x * inv, y * inv, z * inv);
}

// ── Mat4 factories ───────────────────────────────────────────────────────────
Mat4 Mat4::identity() {
    Mat4 r;
    r.m[IX(0,0)] = 1; r.m[IX(1,1)] = 1; r.m[IX(2,2)] = 1; r.m[IX(3,3)] = 1;
    return r;
}

Mat4 Mat4::translation(const Vec3& t) {
    Mat4 r = identity();
    r.m[IX(0,3)] = t.x; r.m[IX(1,3)] = t.y; r.m[IX(2,3)] = t.z;
    return r;
}

Mat4 Mat4::scaling(const Vec3& s) {
    Mat4 r;
    r.m[IX(0,0)] = s.x; r.m[IX(1,1)] = s.y; r.m[IX(2,2)] = s.z; r.m[IX(3,3)] = 1;
    return r;
}

Mat4 Mat4::rotationX(double a) {
    Mat4 r = identity();
    double c = ::std::cos(a), s = ::std::sin(a);
    r.m[IX(1,1)] = c; r.m[IX(1,2)] = -s;
    r.m[IX(2,1)] = s; r.m[IX(2,2)] =  c;
    return r;
}

Mat4 Mat4::rotationY(double a) {
    Mat4 r = identity();
    double c = ::std::cos(a), s = ::std::sin(a);
    r.m[IX(0,0)] =  c; r.m[IX(0,2)] = s;
    r.m[IX(2,0)] = -s; r.m[IX(2,2)] = c;
    return r;
}

Mat4 Mat4::rotationZ(double a) {
    Mat4 r = identity();
    double c = ::std::cos(a), s = ::std::sin(a);
    r.m[IX(0,0)] = c; r.m[IX(0,1)] = -s;
    r.m[IX(1,0)] = s; r.m[IX(1,1)] =  c;
    return r;
}

Mat4 Mat4::perspective(double fovy, double aspect, double near, double far) {
    Mat4 r;  // all zero
    double f = 1.0 / ::std::tan(fovy * 0.5);
    r.m[IX(0,0)] = f / aspect;
    r.m[IX(1,1)] = f;
    r.m[IX(2,2)] = (far + near) / (near - far);
    r.m[IX(2,3)] = (2.0 * far * near) / (near - far);
    r.m[IX(3,2)] = -1.0;
    return r;
}

Mat4 Mat4::ortho(double l, double rt, double b, double t, double n, double f) {
    Mat4 r;
    r.m[IX(0,0)] = 2.0 / (rt - l);
    r.m[IX(1,1)] = 2.0 / (t - b);
    r.m[IX(2,2)] = -2.0 / (f - n);
    r.m[IX(0,3)] = -(rt + l) / (rt - l);
    r.m[IX(1,3)] = -(t + b) / (t - b);
    r.m[IX(2,3)] = -(f + n) / (f - n);
    r.m[IX(3,3)] = 1.0;
    return r;
}

Mat4 Mat4::lookAt(const Vec3& eye, const Vec3& center, const Vec3& up) {
    Vec3 f = center.subtract(eye).normalized();
    Vec3 s = f.cross(up).normalized();
    Vec3 u = s.cross(f);
    Mat4 r = identity();
    r.m[IX(0,0)] = s.x; r.m[IX(0,1)] = s.y; r.m[IX(0,2)] = s.z;
    r.m[IX(1,0)] = u.x; r.m[IX(1,1)] = u.y; r.m[IX(1,2)] = u.z;
    r.m[IX(2,0)] = -f.x; r.m[IX(2,1)] = -f.y; r.m[IX(2,2)] = -f.z;
    r.m[IX(0,3)] = -s.dot(eye);
    r.m[IX(1,3)] = -u.dot(eye);
    r.m[IX(2,3)] =  f.dot(eye);
    return r;
}

// ── Mat4 operations ──────────────────────────────────────────────────────────
Mat4 Mat4::multiply(const Mat4& o) const {
    Mat4 r;  // zero
    for (int c = 0; c < 4; ++c)
        for (int rr = 0; rr < 4; ++rr) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) sum += m[IX(rr,k)] * o.m[IX(k,c)];
            r.m[IX(rr,c)] = sum;
        }
    return r;
}

Vec4 Mat4::transformVec4(const Vec4& v) const {
    return Vec4(
        m[IX(0,0)]*v.x + m[IX(0,1)]*v.y + m[IX(0,2)]*v.z + m[IX(0,3)]*v.w,
        m[IX(1,0)]*v.x + m[IX(1,1)]*v.y + m[IX(1,2)]*v.z + m[IX(1,3)]*v.w,
        m[IX(2,0)]*v.x + m[IX(2,1)]*v.y + m[IX(2,2)]*v.z + m[IX(2,3)]*v.w,
        m[IX(3,0)]*v.x + m[IX(3,1)]*v.y + m[IX(3,2)]*v.z + m[IX(3,3)]*v.w);
}

Vec3 Mat4::transformPoint(const Vec3& v) const {
    Vec4 r = transformVec4(Vec4(v.x, v.y, v.z, 1.0));
    if (r.w != 0.0 && r.w != 1.0) {
        double inv = 1.0 / r.w;
        return Vec3(r.x * inv, r.y * inv, r.z * inv);
    }
    return Vec3(r.x, r.y, r.z);
}

Vec3 Mat4::transformVector(const Vec3& v) const {
    Vec4 r = transformVec4(Vec4(v.x, v.y, v.z, 0.0));
    return Vec3(r.x, r.y, r.z);
}

Mat4 Mat4::transposed() const {
    Mat4 r;
    for (int c = 0; c < 4; ++c)
        for (int rr = 0; rr < 4; ++rr)
            r.m[IX(rr,c)] = m[IX(c,rr)];
    return r;
}

// ── Quat ─────────────────────────────────────────────────────────────────────
Quat Quat::axisAngle(const Vec3& axis, double radians) {
    Vec3 a = axis.normalized();
    double half = radians * 0.5;
    double s = ::std::sin(half);
    return Quat(a.x * s, a.y * s, a.z * s, ::std::cos(half));
}

Quat Quat::multiply(const Quat& o) const {
    return Quat(
        w*o.x + x*o.w + y*o.z - z*o.y,
        w*o.y - x*o.z + y*o.w + z*o.x,
        w*o.z + x*o.y - y*o.x + z*o.w,
        w*o.w - x*o.x - y*o.y - z*o.z);
}

Quat Quat::normalized() const {
    double n = ::std::hypot(::std::hypot(::std::hypot(x, y), z), w);   // E-1: no overflow or underflow in the squares (two-argument hypot: exact on inf)
    if (!(n > 1e-12) || ::std::isinf(n)) return Quat(0, 0, 0, 1);
    double inv = 1.0 / n;
    return Quat(x*inv, y*inv, z*inv, w*inv);
}

Mat4 Quat::toMatrix() const {
    Quat q = normalized();
    double xx = q.x*q.x, yy = q.y*q.y, zz = q.z*q.z;
    double xy = q.x*q.y, xz = q.x*q.z, yz = q.y*q.z;
    double wx = q.w*q.x, wy = q.w*q.y, wz = q.w*q.z;
    Mat4 r = Mat4::identity();
    r.m[IX(0,0)] = 1 - 2*(yy + zz); r.m[IX(0,1)] = 2*(xy - wz);     r.m[IX(0,2)] = 2*(xz + wy);
    r.m[IX(1,0)] = 2*(xy + wz);     r.m[IX(1,1)] = 1 - 2*(xx + zz); r.m[IX(1,2)] = 2*(yz - wx);
    r.m[IX(2,0)] = 2*(xz - wy);     r.m[IX(2,1)] = 2*(yz + wx);     r.m[IX(2,2)] = 1 - 2*(xx + yy);
    return r;
}

Vec3 Quat::rotateVector(const Vec3& v) const {
    Vec3 q(x, y, z);
    Vec3 t = q.cross(v).scale(2.0);
    return v.add(t.scale(w)).add(q.cross(t));
}

}  // namespace Yeet::Foundation::Geometry
