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
struct A {
  int a{};
  int GetA() const;
  int GetTransformed() const;
};
int transform(unsigned long long value);
int ignoreValue(int value);
void fooA(unsigned long long a, A &obj);
void fooAPtr(unsigned a, A *obj);
void fooIgnore(int a, A &obj);
static int localHelper(int n) {
  return n + 1;
}
} // namespace demo
