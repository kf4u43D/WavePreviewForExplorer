#include "TestCase.h"
#include <algorithm>
#include <vector>

namespace wpv::test {
static auto& cases() {
  static std::vector<Case> list;
  return list;
}
Case::Case(const char* label, void (*execute)()) : name(label), run(execute) {
  cases().push_back(*this);
}
}

int main(int argc, char** argv) {
  using namespace wpv::test;
  if (argc != 2) {
    std::cerr << "Usage: " << argv[0] << " --list | Suite.Case\n";
    return 2;
  }
  currentCase = argv[1];
  if (currentCase == "--list") {
    for (const auto& test : cases()) std::cout << test.name << '\n';
    return cases().empty() ? 2 : 0;
  }
  const auto test = std::find_if(cases().begin(), cases().end(), [](const Case& c) { return currentCase == c.name; });
  if (test == cases().end()) {
    std::cerr << "Unknown test " << currentCase << '\n';
    return 2;
  }
  try {
    test->run();
  } catch (const Skip&) {
    return failed ? 1 : 77;
  } catch (const Abort&) {
    return 1;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
  return failed ? 1 : 0;
}
