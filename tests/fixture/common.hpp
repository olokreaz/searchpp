#pragma once
#define FACTOR 3
namespace demo {
struct Base {
  virtual int compute(int n) {
    return n;
  }
  virtual ~Base() = default;
};
struct Derived : Base {
  int compute(int n) override;
};
template <class T> T twice(T x) {
  return x + x;
}
template <class T> struct Box {
  T value{};
};
template <> struct Box<double> {
  double value = 1.5;
};
extern int total;
int overloaded(int);
double overloaded(double);
int invoke(Base &, int);
int literal(const char *, double);
static int localHelper(int n) {
  return n + 1;
}
} // namespace demo
