// test_geometry.cpp — hermetic math checks for the Geometry module.
//   g++ -std=c++17 test_geometry.cpp ../yeet_foundation_geometry.cpp -I.. -o test_geometry

#include "yeet_foundation_geometry.h"
#include <cstdio>
#include <cmath>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Geometry;

static int g_fail = 0;
static const double EPS = 1e-9;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
static bool ax(double a, double b) { return std::fabs(a - b) < EPS; }
static bool av(const Vec3& v, double x, double y, double z) { return ax(v.x,x)&&ax(v.y,y)&&ax(v.z,z); }

int main() {
    const double PI = 3.14159265358979323846;

    // ── Vec3 ──
    CHECK(av(Vec3(1,0,0).cross(Vec3(0,1,0)), 0,0,1));
    CHECK(av(Vec3(0,1,0).cross(Vec3(0,0,1)), 1,0,0));
    CHECK(ax(Vec3(3,4,0).length(), 5.0));
    CHECK(av(Vec3(3,4,0).normalized(), 0.6, 0.8, 0.0));
    CHECK(ax(Vec3(1,2,3).dot(Vec3(4,5,6)), 32.0));
    CHECK(av(Vec3(1,2,3).add(Vec3(10,20,30)), 11,22,33));
    CHECK(av(Vec3(1,2,3).scale(2.0), 2,4,6));
    CHECK(av(Vec3(0,0,0).normalized(), 0,0,0));   // degenerate guard

    // ── Mat4 identity / translate / scale ──
    Mat4 I = Mat4::identity();
    CHECK(ax(I.at(0),1) && ax(I.at(5),1) && ax(I.at(10),1) && ax(I.at(15),1));
    CHECK(ax(I.at(1),0) && ax(I.at(4),0));
    CHECK(av(I.transformPoint(Vec3(7,8,9)), 7,8,9));

    Mat4 T = Mat4::translation(Vec3(1,2,3));
    CHECK(ax(T.at(12),1) && ax(T.at(13),2) && ax(T.at(14),3));   // col-major: col 3
    CHECK(av(T.transformPoint(Vec3(0,0,0)), 1,2,3));
    CHECK(av(T.transformVector(Vec3(0,0,0)), 0,0,0));            // w=0 ignores translation

    CHECK(av(Mat4::scaling(Vec3(2,3,4)).transformPoint(Vec3(1,1,1)), 2,3,4));

    // ── rotation ──
    CHECK(av(Mat4::rotationZ(PI/2).transformVector(Vec3(1,0,0)), 0,1,0));
    CHECK(av(Mat4::rotationX(PI/2).transformVector(Vec3(0,1,0)), 0,0,1));
    CHECK(av(Mat4::rotationY(PI/2).transformVector(Vec3(0,0,1)), 1,0,0));

    // ── multiply: identity and composition of translations ──
    Mat4 IM = I.multiply(T);
    for (int i = 0; i < 16; ++i) CHECK(ax(IM.at(i), T.at(i)));
    Mat4 comp = Mat4::translation(Vec3(1,0,0)).multiply(Mat4::translation(Vec3(0,1,0)));
    CHECK(av(comp.transformPoint(Vec3(0,0,0)), 1,1,0));

    // ── perspective entries (fovy=90, aspect=1, near=1, far=11) ──
    Mat4 P = Mat4::perspective(PI/2, 1.0, 1.0, 11.0);
    CHECK(ax(P.at(0), 1.0));      // f/aspect
    CHECK(ax(P.at(5), 1.0));      // f
    CHECK(ax(P.at(10), -1.2));    // (f+n)/(n-f)
    CHECK(ax(P.at(11), -1.0));    // m(3,2)
    CHECK(ax(P.at(14), -2.2));    // m(2,3)

    // ── lookAt: eye maps to view-space origin; check a translation entry ──
    Mat4 V = Mat4::lookAt(Vec3(0,0,5), Vec3(0,0,0), Vec3(0,1,0));
    CHECK(av(V.transformPoint(Vec3(0,0,5)), 0,0,0));
    CHECK(ax(V.at(14), -5.0));

    // ── Quat ──
    CHECK(av(Quat::identity().rotateVector(Vec3(1,2,3)), 1,2,3));
    Quat qz = Quat::axisAngle(Vec3(0,0,1), PI/2);
    CHECK(av(qz.rotateVector(Vec3(1,0,0)), 0,1,0));
    // quaternion-from-Z matches rotationZ
    Mat4 qm = qz.toMatrix();
    Mat4 rz = Mat4::rotationZ(PI/2);
    for (int i = 0; i < 16; ++i) CHECK(ax(qm.at(i), rz.at(i)));
    // q * identity == q
    Quat qi = qz.multiply(Quat::identity());
    CHECK(ax(qi.x,qz.x) && ax(qi.y,qz.y) && ax(qi.z,qz.z) && ax(qi.w,qz.w));

    if (g_fail == 0) { printf("ALL GEOMETRY TESTS PASSED\n"); return 0; }
    printf("%d FAILURE(S)\n", g_fail);
    return 1;
}
