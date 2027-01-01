// yeet_foundation_geometry.h — Yeet Standard Library: Yeet.Foundation.Geometry
// Yeet usage: import Yeet.Foundation.Geometry: <names>;
//
// GFX-2, tier 1: the 3D linear-algebra foundation the renderer is built on — pure,
// zero-dependency, and fully testable without a GPU or display. Vectors, a 4x4
// matrix, and a quaternion, all value types. Matrices are COLUMN-MAJOR so a Mat4
// can be handed to OpenGL (glUniformMatrix4fv with transpose=GL_FALSE) as-is.
// Angles are radians. Scalars are double (Yeet Float).
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

// Yeet API breadcrumb macros — inline so the header is self-contained; no-ops in a
// normal build, [[clang::annotate]] under -DYEET_GENERATING. The /// above a marked
// member is harvested as its documentation (behaviour only). YEET_PROP surfaces a
// public value-struct field as a dot-access property.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP         [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

#include "yeet_core.h"   // Exception (header-only)

#include <cstdint>

namespace Yeet::Foundation::Geometry {

struct Vec3 {
    /// The x component.
    YEET_PROP double x = 0.0;
    /// The y component.
    YEET_PROP double y = 0.0;
    /// The z component.
    YEET_PROP double z = 0.0;

    Vec3() = default;
    /// A vector with the given components.
    YEET_API_AS("x:y:z:") Vec3(double x_, double y_, double z_) : x(x_), y(y_), z(z_) {}
    /// The zero vector.
    YEET_API static Vec3 zero() { return Vec3(0, 0, 0); }
    static Vec3 axis(double x_, double y_, double z_) { return Vec3(x_, y_, z_); }

    /// The component-wise sum of this vector and another.
    YEET_API Vec3 add(const Vec3& o) const      { return Vec3(x + o.x, y + o.y, z + o.z); }
    /// The component-wise difference of this vector and another.
    YEET_API Vec3 subtract(const Vec3& o) const { return Vec3(x - o.x, y - o.y, z - o.z); }
    /// This vector scaled by a factor.
    YEET_API Vec3 scale(double s) const         { return Vec3(x * s, y * s, z * s); }
    /// This vector with every component negated.
    YEET_API Vec3 negated() const               { return Vec3(-x, -y, -z); }
    /// The dot product of this vector and another.
    YEET_API double dot(const Vec3& o) const    { return x * o.x + y * o.y + z * o.z; }
    /// The cross product of this vector and another.
    YEET_API Vec3 cross(const Vec3& o) const    { return Vec3(y * o.z - z * o.y,
                                                     z * o.x - x * o.z,
                                                     x * o.y - y * o.x); }
    /// The Euclidean length of this vector.
    YEET_API double length() const;
    /// This vector scaled to unit length; a zero-length vector is returned unchanged.
    YEET_API Vec3   normalized() const;         // zero-length input -> zero vector
};

struct Vec4 {
    /// The x component.
    YEET_PROP double x = 0.0;
    /// The y component.
    YEET_PROP double y = 0.0;
    /// The z component.
    YEET_PROP double z = 0.0;
    /// The w component.
    YEET_PROP double w = 0.0;

    Vec4() = default;
    /// A 4-vector with the given components.
    YEET_API_AS("x:y:z:w:") Vec4(double x_, double y_, double z_, double w_) : x(x_), y(y_), z(z_), w(w_) {}
    /// A 4-vector from a 3-vector and an explicit w component.
    YEET_API static Vec4 fromVec3(const Vec3& v, double w_) { return Vec4(v.x, v.y, v.z, w_); }

    /// The component-wise sum of this vector and another.
    YEET_API Vec4 add(const Vec4& o) const      { return Vec4(x + o.x, y + o.y, z + o.z, w + o.w); }
    /// The component-wise difference of this vector and another.
    YEET_API Vec4 subtract(const Vec4& o) const { return Vec4(x - o.x, y - o.y, z - o.z, w - o.w); }
    /// This vector scaled by a factor.
    YEET_API Vec4 scale(double s) const         { return Vec4(x * s, y * s, z * s, w * s); }
    /// The dot product of this vector and another.
    YEET_API double dot(const Vec4& o) const    { return x * o.x + y * o.y + z * o.z + w * o.w; }
    /// The x, y and z components as a 3-vector, dropping w.
    YEET_API Vec3 xyz() const                   { return Vec3(x, y, z); }
};

// Column-major 4x4. Element (row r, col c) lives at m[c*4 + r].
struct Mat4 {
    double m[16] = {0};

    Mat4() = default;
    /// The element at a linear column-major index 0..15; out of range yields zero.
    YEET_API double at(int64_t index) const { return (index >= 0 && index < 16) ? m[index] : 0.0; }   // §9: int64_t, range-checked

    /// The identity matrix.
    YEET_API static Mat4 identity();
    /// A translation matrix for the given offset.
    YEET_API static Mat4 translation(const Vec3& t);
    /// A scaling matrix for the given per-axis factors.
    YEET_API static Mat4 scaling(const Vec3& s);
    /// A rotation matrix about the x axis, angle in radians.
    YEET_API static Mat4 rotationX(double radians);
    /// A rotation matrix about the y axis, angle in radians.
    YEET_API static Mat4 rotationY(double radians);
    /// A rotation matrix about the z axis, angle in radians.
    YEET_API static Mat4 rotationZ(double radians);
    /// A right-handed perspective projection mapping to OpenGL clip space; field of view in radians.
    YEET_API_AS("perspectiveFovy:aspect:near:far:")
    static Mat4 perspective(double fovyRadians, double aspect, double near, double far);
    /// An orthographic projection for the given clip bounds.
    YEET_API_AS("orthoLeft:right:bottom:top:near:far:")
    static Mat4 ortho(double left, double right, double bottom, double top,
                      double near, double far);
    /// A right-handed view matrix looking from an eye toward a centre with an up direction.
    YEET_API_AS("lookAtEye:center:up:")
    static Mat4 lookAt(const Vec3& eye, const Vec3& center, const Vec3& up);

    /// The matrix product of this matrix and another (this * o).
    YEET_API Mat4 multiply(const Mat4& o) const;          // this * o
    /// This matrix applied to a 4-vector (this * v).
    YEET_API Vec4 transformVec4(const Vec4& v) const;     // this * v
    /// This matrix applied to a point, with the perspective divide (w = 1).
    YEET_API Vec3 transformPoint(const Vec3& v) const;    // w=1 then perspective divide
    /// This matrix applied to a direction, ignoring translation and the divide (w = 0).
    YEET_API Vec3 transformVector(const Vec3& v) const;   // w=0, no translation/divide
    /// The transpose of this matrix.
    YEET_API Mat4 transposed() const;
};

struct Quat {
    /// The x component of the vector part.
    YEET_PROP double x = 0.0;
    /// The y component of the vector part.
    YEET_PROP double y = 0.0;
    /// The z component of the vector part.
    YEET_PROP double z = 0.0;
    /// The scalar w component.
    YEET_PROP double w = 1.0;   // identity by default

    Quat() = default;
    Quat(double x_, double y_, double z_, double w_) : x(x_), y(y_), z(z_), w(w_) {}
    /// The identity rotation.
    YEET_API static Quat identity() { return Quat(0, 0, 0, 1); }
    /// A rotation of the given angle in radians about an axis.
    YEET_API_AS("axis:angle:") static Quat axisAngle(const Vec3& axis, double radians);

    /// The composition of this rotation followed by another (Hamilton product).
    YEET_API Quat multiply(const Quat& o) const;          // Hamilton product (this then o)
    /// This quaternion scaled to unit length.
    YEET_API Quat normalized() const;
    /// This rotation as a column-major rotation matrix.
    YEET_API Mat4 toMatrix() const;                        // rotation as a column-major Mat4
    /// A 3-vector rotated by this quaternion.
    YEET_API Vec3 rotateVector(const Vec3& v) const;
};

}  // namespace Yeet::Foundation::Geometry

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
