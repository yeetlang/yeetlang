// Review of Yeet.Foundation.Geometry (E-1). Failed before its fix.
// See the  adversarial review, "Stream, Timer, Logging, Reflect, Geometry".
//
//   E-1  length / normalized overflowed (or underflowed) in the squares
#include <catch2/catch_all.hpp>
#include "yeet_foundation_geometry.h"
#include <cmath>
#include <limits>
TEST_CASE("E-1: Vec3 length does not overflow or underflow in the squares", "[geometry][review-20261206]") {
    using ::Yeet::Foundation::Geometry::Vec3;
    CHECK(Vec3(3e200, 4e200, 0).length() == Catch::Approx(5e200).epsilon(1e-12));       // was inf
    CHECK(Vec3(3e-200, 4e-200, 0).length() == Catch::Approx(5e-200).epsilon(1e-12));    // was 0
    CHECK(Vec3(3, 4, 0).length() == 5.0);
    CHECK(Vec3(1, 2, 2).length() == 3.0);
    CHECK(Vec3(0, 0, 0).length() == 0.0);
    CHECK(std::isinf(Vec3(std::numeric_limits<double>::infinity(), 0, 0).length()));
}

TEST_CASE("E-1: Vec3 normalized keeps the direction of a very long vector", "[geometry][review-20261206]") {
    using ::Yeet::Foundation::Geometry::Vec3;
    const Vec3 n = Vec3(3e200, 4e200, 0).normalized();                                   // was (0, 0, 0)
    CHECK(n.x == Catch::Approx(0.6).epsilon(1e-12));
    CHECK(n.y == Catch::Approx(0.8).epsilon(1e-12));
    CHECK(n.z == 0.0);
    const double mx = std::numeric_limits<double>::max();
    const Vec3 m = Vec3(mx, mx, mx).normalized();                                        // even the length is out of range
    CHECK(m.x == Catch::Approx(1.0 / std::sqrt(3.0)).epsilon(1e-12));
    CHECK(m.length() == Catch::Approx(1.0).epsilon(1e-12));
    // unchanged: a zero-length (or shorter than 1e-12) vector normalizes to zero; ordinary ones to unit length
    const Vec3 z = Vec3(0, 0, 0).normalized();
    CHECK((z.x == 0.0 && z.y == 0.0 && z.z == 0.0));
    const Vec3 tiny = Vec3(1e-13, 0, 0).normalized();
    CHECK(tiny.x == 0.0);
    CHECK(Vec3(0, 3, 4).normalized().length() == Catch::Approx(1.0).epsilon(1e-12));
    const Vec3 inf = Vec3(std::numeric_limits<double>::infinity(), 1, 1).normalized();   // no direction: zero, not NaN
    CHECK((inf.x == 0.0 && inf.y == 0.0 && inf.z == 0.0));
}

TEST_CASE("E-1: Quat normalized over large components", "[geometry][review-20261206]") {
    using ::Yeet::Foundation::Geometry::Quat;
    const Quat q = Quat(0, 0, 3e200, 4e200).normalized();                                // was the identity (n was inf → 1/inf)
    CHECK(q.z == Catch::Approx(0.6).epsilon(1e-12));
    CHECK(q.w == Catch::Approx(0.8).epsilon(1e-12));
    const Quat id = Quat(0, 0, 0, 0).normalized();
    CHECK((id.x == 0.0 && id.w == 1.0));
}
