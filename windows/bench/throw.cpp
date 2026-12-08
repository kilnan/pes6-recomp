#include <initializer_list>
#include <chrono>
#include <cstdio>
struct T {};
__attribute__((noinline)) void lvl(int d){ if(!d) throw T{}; volatile int x=d; lvl(d-1); (void)x; }
int main(){ for(int depth: {2,10,30}){ const int N=20000; auto t0=std::chrono::steady_clock::now();
 for(int i=0;i<N;++i){ try{ lvl(depth);}catch(const T&){} }
 auto us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count()/N;
 std::printf("depth %d: %.2f us per throw\n",depth,us);} }
