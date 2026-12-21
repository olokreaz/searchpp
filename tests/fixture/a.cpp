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
} // namespace demo
