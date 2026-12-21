#include "common.hpp"
#ifdef SEMGRAPH_FLAG
int conditionalFunction() {
  return 1;
}
#endif
namespace demo {
int total = 0;
int Derived::compute(int n) {
  total += n;
  return twice(localHelper(n)) * FACTOR;
}
int overloaded(int x) {
  return x + 1;
}
double overloaded(double x) {
  return x + 0.5;
}
int invoke(Base &b, int n) {
  return b.compute(n);
}
int literal(const char *label, double n) {
  return label[0] + static_cast<int>(n);
}
int transform(unsigned long long value) {
  return static_cast<int>(value) + 1;
}
int ignoreValue(int value) {
  return 9;
}
void fooA(unsigned long long a, A &obj) {
  obj.a = static_cast<int>(a);
}
int A::GetA() const {
  return this->a;
}
int A::GetTransformed() const {
  return transform(this->a);
}
int lambdaFlow(int value) {
  auto increment = [](int inner) { return inner + 2; };
  return increment(value);
}
} // namespace demo
