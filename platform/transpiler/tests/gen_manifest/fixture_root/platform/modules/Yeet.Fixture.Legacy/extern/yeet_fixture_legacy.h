// yeet_fixture_legacy.h — null-safety (Option A) fixture: return nullability derived from the C++ type.
// Self-contained, declarations only — exercises the generator, not a build. Yeet.Fixture.Null and
// Yeet.Fixture.Legacy share this header shape; only the stub differs (derive_ptr_nullability set
// vs absent), so the two manifests pin the flag gating side by side.
#pragma once

#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_SELF         [[clang::annotate("yeet:self")]]
  #define YEET_OPTIONAL     [[clang::annotate("yeet:optional")]]
  #define YEET_NULLABLE     [[clang::annotate("yeet:nullable")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_SELF
  #define YEET_OPTIONAL
  #define YEET_NULLABLE
#endif

#include <string>
#include <memory>
#include <optional>
#include <vector>

// Stand-in for Core's NonNull<T> (the fixture root has no yeet_core.h on its include path; the
// generator matches the trailing `NonNull<...>` form of the return type, not the definition).
namespace Yeet::Core { template <class T> class NonNull { ::std::shared_ptr<T> _p; public:
    NonNull(::std::shared_ptr<T> p) : _p(::std::move(p)) {} const ::std::shared_ptr<T>& shared() const { return _p; } }; }

namespace Yeet::Fixture::Legacy {

class Row {
public:
    /// The row's text.
    YEET_API ::std::string text() const { return ""; }
};
using RowPtr = ::std::shared_ptr<Row>;

/// A value struct returned by value (never null in either mode).
struct Pt { double x = 0; };

class Table {
public:
    /// Open a table; throws on failure, so the result is never null.
    YEET_API_AS("open:") static ::Yeet::Core::NonNull<Table> open(const ::std::string& path);

    /// The first row; a table always has one.
    YEET_API ::Yeet::Core::NonNull<Row> first() const;

    /// The row with the given key, or nil when absent (a bare shared_ptr return).
    YEET_API_AS("find:") ::std::shared_ptr<Row> find(const ::std::string& key) const;

    /// The last row, or nil when empty (a TPtr alias of a shared_ptr).
    YEET_API RowPtr last() const;

    /// Every row (a vector<shared_ptr<T>> is an Array, never nil).
    YEET_API ::std::vector<::std::shared_ptr<Row>> all() const;

    /// The row count, or nil when unknown (a value optional).
    YEET_API YEET_OPTIONAL ::std::optional<int64_t> count() const;

    /// The origin point (a value type returned by value).
    YEET_API Pt origin() const;

    /// A legacy-style label on a bare shared_ptr return.
    YEET_API YEET_NULLABLE ::std::shared_ptr<Row> maybe() const;

    /// A contradiction: a non-null wrapper labelled nullable (refused in either mode).
    YEET_API YEET_NULLABLE ::Yeet::Core::NonNull<Row> contradiction() const;

    /// The head row (a query; never null).
    YEET_API ::Yeet::Core::NonNull<Row> get_head() const;

    /// The tail row (a query; nil when empty).
    YEET_API ::std::shared_ptr<Row> get_tail() const;
};

/// The row a number names; never null.
YEET_API_AS("row") YEET_SELF
::Yeet::Core::NonNull<Row> yeet_int_row(int64_t n);

}  // namespace Yeet::Fixture::Legacy

#undef YEET_API
#undef YEET_API_AS
#undef YEET_SELF
#undef YEET_OPTIONAL
#undef YEET_NULLABLE
