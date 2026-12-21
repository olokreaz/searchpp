#include "common.hpp"
#include <array>
#include <cstddef>
namespace demo {
void fooAPtr(unsigned a, A *obj) {
  obj->a = transform(a);
}
void fooIgnore(int a, A &obj) {
  obj.a = ignoreValue(a);
}
} // namespace demo
int main() {
  demo::A value;
  demo::fooA(23, value);
  demo::fooAPtr(17, &value);
  demo::fooIgnore(11, value);
  demo::Derived d;
  demo::Box<int> box;
  box.value = 2;
  demo::Box<double> specialized;
  std::array<int, 2> values{1, 2};
  std::size_t index = 0;
  auto ptr = static_cast<int (*)(int)>(&demo::overloaded);
  demo::total = ptr(42);
  return demo::invoke(d, 7) + demo::overloaded(2) + box.value + int(specialized.value) +
         d.compute(5) + demo::localHelper(1) + demo::literal("hello", 1.5) + values[index] +
         value.GetA() + value.GetTransformed();
}
