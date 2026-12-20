#pragma once
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

// The tests are native C++ executables. CTest invokes each case in a fresh
// process, including fixtures that replace the installer registry roots.
namespace wpv::test {
struct Fixture {
  virtual void SetUp() {}
  virtual void TearDown() {}
  virtual ~Fixture() = default;
};

struct Case {
  const char* name;
  void (*run)();
  Case(const char* name, void (*run)());
};

inline std::string_view currentCase;
inline std::atomic<bool> failed{false};

struct Trace {
  inline static thread_local Trace* active = nullptr;
  Trace* previous = active;
  std::ostringstream text;
  Trace() { active = this; }
  ~Trace() { active = previous; }
};

inline std::ostream& report(const char* file, int line, const char* check) {
  failed = true;
  std::cerr << file << '(' << line << ") failed: " << check;
  for (auto* trace = Trace::active; trace; trace = trace->previous) std::cerr << " [" << trace->text.str() << ']';
  return std::cerr << '\n';
}

struct Abort {
  Abort(const char* file, int line, const char* check) { report(file, line, check); }
  template<class T> Abort& operator<<(const T& detail) {
    std::cerr << detail << '\n';
    return *this;
  }
};
struct Skip {};

// Preserve the four-ULP tolerance of the original floating-point checks.
inline bool equalFloat(float a, float b) {
  if (a == b) return true;
  if (!std::isfinite(a) || !std::isfinite(b)) return false;
  const auto ordered = [](float x) -> std::int64_t {
    const auto magnitude = std::bit_cast<std::uint32_t>(std::abs(x));
    return std::signbit(x) ? -std::int64_t(magnitude) : std::int64_t(magnitude);
  };
  return std::abs(ordered(a) - ordered(b)) <= 4;
}
} // namespace wpv::test

#define WPV_CASE(Base, Suite, Name)                                           \
  struct Suite##_##Name final : Base {                                         \
    void body();                                                              \
    static void run() {                                                       \
      Suite##_##Name fixture;                                                 \
      try { fixture.SetUp(); fixture.body(); }                                \
      catch (...) { fixture.TearDown(); throw; }                              \
      fixture.TearDown();                                                     \
    }                                                                         \
  };                                                                          \
  static const ::wpv::test::Case reg_##Suite##_##Name{#Suite "." #Name, &Suite##_##Name::run}; \
  void Suite##_##Name::body()
#define TEST(Suite, Name) WPV_CASE(::wpv::test::Fixture, Suite, Name)
#define TEST_F(Suite, Name) WPV_CASE(Suite, Suite, Name)

#define SCOPED_TRACE(expr) ::wpv::test::Trace caseTrace; caseTrace.text << expr
#define EXPECT_TRUE(expr) if (static_cast<bool>(expr)) {} else ::wpv::test::report(__FILE__, __LINE__, #expr)
#define ASSERT_TRUE(expr) if (static_cast<bool>(expr)) {} else throw ::wpv::test::Abort(__FILE__, __LINE__, #expr)
#define EXPECT_FALSE(expr) EXPECT_TRUE(!(expr))
#define ASSERT_EQ(a,b) ASSERT_TRUE((a) == (b))
#define ASSERT_NE(a,b) ASSERT_TRUE((a) != (b))
#define EXPECT_EQ(a,b) EXPECT_TRUE((a) == (b))
#define EXPECT_NE(a,b) EXPECT_TRUE((a) != (b))
#define EXPECT_LE(a,b) EXPECT_TRUE((a) <= (b))
#define EXPECT_LT(a,b) EXPECT_TRUE((a) < (b))
#define EXPECT_GT(a,b) EXPECT_TRUE((a) > (b))
#define EXPECT_NEAR(a,b,d) EXPECT_TRUE(std::abs((a) - (b)) <= (d))
#define EXPECT_FLOAT_EQ(a,b) EXPECT_TRUE(::wpv::test::equalFloat((a), (b)))
#define EXPECT_STREQ(a,b) EXPECT_TRUE(std::wstring_view(a) == (b))
#define EXPECT_THROW(expr, type) do { bool caught = false; try { (void)(expr); } \
    catch (const type&) { caught = true; } EXPECT_TRUE(caught); } while (false)
