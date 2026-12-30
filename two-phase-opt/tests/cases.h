// The programs used by run_tests. Freezing any of the first group, or following any
// of the advice in the second group, would be wrong or useless.
// clang-format off: these are test inputs, kept exactly as written.
#pragma once

inline constexpr const char *includes = R"~(#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <functional>
)~";

struct FreezeCase { const char *d_name, *d_program; };
inline constexpr FreezeCase freezeCases[] = {
  {"const_cast_write", R"~(static const std::vector<int> v={1,2,3}; int main(){const_cast<int&>(v[1])=9; printf("%d",v[1]);})~"},
  {"map_value_write", R"~(static const std::map<int,int> m={{1,2},{3,4}}; int main(){const_cast<int&>(m.at(3))=9; printf("%d",m.at(3));})~"},
  {"write_through_alias", R"~(static const std::vector<int> v={1,2,3}; int main(){const int*p=v.data(); int*q=(int*)p+1; *q=7; printf("%d",v[1]);})~"},
  {"write_in_callee", R"~(static std::vector<int> v={1,2,3}; __attribute__((noinline)) void f(std::vector<int>&x){x[0]=8;} int main(){f(v); printf("%d",v[0]);})~"},
  {"write_via_returned_ref", R"~(static std::vector<int> v={1,2,3}; __attribute__((noinline)) int&f(int i){return v[i];} int main(){f(2)=8; printf("%d",v[2]);})~"},
  {"write_via_stored_ptr", R"~(static std::vector<int> v={1,2,3}; int*volatile g; int main(){g=&v[0]; *g=5; printf("%d",v[0]);})~"},
  {"write_via_struct", R"~(static std::vector<int> v={1,2,3}; struct S{int*p;}; __attribute__((noinline)) void f(S*s){*s->p=6;} int main(){S s{&v[1]}; f(&s); printf("%d",v[1]);})~"},
  {"write_via_int", R"~(static std::vector<int> v={1,2,3}; volatile uintptr_t u; int main(){u=(uintptr_t)&v[0]; *(int*)u=5; printf("%d",v[0]);})~"},
  {"write_via_fnptr", R"~(static std::vector<int> v={1,2,3}; void f(int*p){*p=4;} void(*volatile fp)(int*)=f; int main(){fp(&v[0]); printf("%d",v[0]);})~"},
  {"memcpy_into", R"~(static std::vector<int> v={1,2,3}; int main(int c,char**){int x[3]={c,c,c}; __builtin_memcpy(v.data(),x,sizeof x); printf("%d",v[0]);})~"},
  {"pointer_copied_out", R"~(struct P{int*p;int*q;}; static const std::vector<P> v={{new int(1),new int(2)}}; int main(){P x; __builtin_memcpy(&x,v.data(),sizeof x); *x.p=5; printf("%d",*v[0].p);})~"},
  {"push_back", R"~(static std::vector<int> v={1,2,3}; int main(int c,char**){for(int i=0;i<c+4;i++)v.push_back(i); printf("%d %zu",v[4],v.size());})~"},
  {"clear", R"~(static std::map<int,int> m={{1,2}}; int main(){printf("%zu",m.size()); m.clear(); printf("%zu",m.size());})~"},
  {"map_index_insert", R"~(static std::map<int,int> m={{1,2}}; int main(int c,char**){m[c+5]=3; printf("%d %zu",m[6],m.size());})~"},
  {"counter_member", R"~(struct C{int n=0; std::vector<int> d; C(){d={1,2};} int get(int i){n++; return d[i];}}; static C c; int main(){c.get(0);c.get(1); printf("%d",c.n);})~"},
  {"mutable_cache", R"~(struct C{mutable int last=0; std::vector<int> d{1,2}; int get(int i)const{int r=last; last=i+1; return r+d[i];}}; static const C c; int main(){int a=c.get(1); printf("%d %d",a,c.get(0));})~"},
  {"linked_list_edit", R"~(struct N{int v;N*n;}; struct L{N*h=nullptr; L(int k){while(k--)h=new N{k,h};}}; static const L l(4); int main(){l.h->n->v=77; int s=0; for(N*n=l.h;n;n=n->n)s+=n->v; printf("%d",s);})~"},
  {"environment", R"~(static const std::string s=getenv("AIREC_TEST_VAR")?getenv("AIREC_TEST_VAR"):"none"; int main(){puts(s.c_str());})~"},
  {"reads_other_global", R"~(int seed=atoi("3"); static const std::vector<int> v(3,seed); int main(){printf("%d",v[0]);})~"},
  {"writes_other_global", R"~(int n=0; struct S{std::vector<int> d; S(){d={1}; n=5;}}; static const S s; int main(){printf("%d %d",n,s.d[0]);})~"},
  {"prints_at_start", R"~(struct S{int v; S():v(3){puts("start");}}; static const S s; int main(){printf("%d",s.v);})~"},
  {"prints_at_exit", R"~(struct S{std::vector<int> d{1,2}; ~S(){puts("bye");}}; static const S s; int main(){printf("%d",s.d[1]);})~"},
  {"exit_reads_new_value", R"~(struct S{int v; S():v(3){} ~S(){printf("%d",v);}}; static S s; int main(){s.v=8;})~"},
  {"throws_at_start", R"~(static int f(){try{throw 4;}catch(int e){return e;}} static const std::vector<int> v(2,f()); int main(){printf("%d",v[0]);})~"},
  {"shared_ptr", R"~(static const std::shared_ptr<int> p=std::make_shared<int>(4); int main(){auto q=p; *q=6; printf("%d %ld",*p,p.use_count());})~"},
  {"unique_ptr_target", R"~(static const std::unique_ptr<int> p(new int(4)); int main(){*p=6; printf("%d",*p);})~"},
  {"address_in_other_global", R"~(static std::vector<int> v={1,2}; std::vector<int>*alias=&v; int main(){(*alias)[0]=9; printf("%d",v[0]);})~"},
  {"uninitialised_part", R"~(struct S{int a,b; S(){a=1;}}; static S s; int main(){s.b=4; printf("%d %d",s.a,s.b);})~"},
  {"virtual_object", R"~(struct A{virtual int f()const{return 1;} virtual ~A(){}}; struct B:A{int f()const override{return 2;}}; static const std::unique_ptr<A> p(new B); int main(){printf("%d",p->f());})~"},
  {"thread_local", R"~(static thread_local std::vector<int> v={1,2}; int main(){v[0]=5; printf("%d",v[0]);})~"},
  {"external", R"~(std::vector<int> v={1,2}; int main(){v[0]=5; printf("%d",v[0]);})~"},
};

// Advice is the recommendation without its symbol and source hash. IR is the rewrite answer, if there is one.
struct AdviceCase { const char *d_name, *d_function, *d_main, *d_advice, *d_ir; };
inline constexpr const char *inputs = R"~(uint32_t e[]={0,1,2,3,7,8,9,10,99,100,255,256,65535,65536,0x7fffffff,0x80000000u,0x80000001u,~0u}; for(uint32_t x:e) printf("%lld ",(long long)f(x));)~";
inline constexpr const char *parityLoop = R"~(uint32_t f(uint32_t x){uint32_t p=0; while(x){p^=1; x&=x-1;} return p;})~";
inline constexpr AdviceCase adviceCases[] = {
  {"return_zero",
   parityLoop,
   inputs,
   R"~({"kind": "rewrite"})~",
   R"~(define i32 @candidate(i32 %x) {
  ret i32 0
}
)~"},
  {"right_except_one_input",
   parityLoop,
   inputs,
   R"~({"kind": "rewrite"})~",
   R"~(declare i32 @llvm.ctpop.i32(i32)
define i32 @candidate(i32 %x) {
  %c = call i32 @llvm.ctpop.i32(i32 %x)
  %r = and i32 %c, 1
  %e = icmp eq i32 %x, 123456789
  %z = zext i1 %e to i32
  %s = xor i32 %r, %z
  ret i32 %s
}
)~"},
  {"undefined_at_zero",
   R"~(int f(uint32_t x){int r=0; while(x>>=1) r++; return r;})~",
   inputs,
   R"~({"kind": "rewrite"})~",
   R"~(declare i32 @llvm.ctlz.i32(i32, i1)
define i32 @candidate(i32 %x) {
  %z = call i32 @llvm.ctlz.i32(i32 %x, i1 true)
  %r = xor i32 %z, 31
  ret i32 %r
}
)~"},
  {"signed_overflow",
   R"~(uint32_t f(uint32_t x){uint32_t s=0; for(int i=0;i<7;i++) s+=x^(s>>1); return s;})~",
   inputs,
   R"~({"kind": "rewrite"})~",
   R"~(define i32 @candidate(i32 %x) {
  %r = mul nsw i32 %x, 7
  ret i32 %r
}
)~"},
  {"loop_that_may_not_end",
   R"~(uint32_t f(uint32_t n){uint32_t p=1; while(p<n) p<<=1; return p;})~",
   R"~(for(uint32_t x:{0u,1u,3u,8u,9u,1000u}) printf("%u ",f(x));)~",
   R"~({"kind": "rewrite"})~",
   R"~(define i32 @candidate(i32 %x) {
  ret i32 1
}
)~"},
  {"long_loop",
   R"~(uint32_t f(uint32_t n){uint32_t h=1; for(uint32_t i=0;i<n;i++) h=h*31+i*h; return h;})~",
   R"~(for(uint32_t x:{0u,1u,3u,8u,9u,1000u}) printf("%u ",f(x));)~",
   R"~({"kind": "rewrite"})~",
   R"~(define i32 @candidate(i32 %x) {
  %a = icmp ult i32 %x, 1
  %r = select i1 %a, i32 1, i32 31
  ret i32 %r
}
)~"},
  {"calls_something",
   parityLoop,
   inputs,
   R"~({"kind": "rewrite"})~",
   R"~(declare i32 @abs(i32)
define i32 @candidate(i32 %x) {
  %r = call i32 @abs(i32 %x)
  ret i32 %r
}
)~"},
  {"wrong_type",
   parityLoop,
   inputs,
   R"~({"kind": "rewrite"})~",
   R"~(define i64 @candidate(i64 %x) {
  ret i64 0
}
)~"},
  {"not_ir",
   parityLoop,
   inputs,
   R"~({"kind": "rewrite"})~",
   R"~(Sure! Here is the optimised function: return __builtin_parity(x);)~"},
  {"no_gain",
   R"~(uint32_t f(uint32_t x){return x*8;})~",
   inputs,
   R"~({"kind": "rewrite"})~",
   R"~(define i32 @candidate(i32 %x) {
  %r = shl i32 %x, 3
  ret i32 %r
}
)~"},
  {"table_prints",
   R"~(uint32_t f(uint32_t x){printf("<%u>",x); for(int i=0;i<20;i++)x=x*x+1; return x;})~",
   inputs,
   R"~({"kind": "table", "lo": 0, "hi": 255})~",
   nullptr},
  {"table_counts_calls",
   R"~(int calls; uint32_t f(uint32_t x){calls++; for(int i=0;i<20;i++)x=x*x+1; return x+calls;})~",
   inputs,
   R"~({"kind": "table", "lo": 0, "hi": 255})~",
   nullptr},
  {"table_reads_setting",
   R"~(volatile int m=3; int mode=m; uint32_t f(uint32_t x){for(int i=0;i<20;i++)x=x*x+mode; return x;})~",
   inputs,
   R"~({"kind": "table", "lo": 0, "hi": 255})~",
   nullptr},
  {"table_divides_by_zero",
   R"~(uint32_t f(uint32_t x){for(int i=0;i<20;i++)x=x*x+1000/x; return x;})~",
   R"~(for(uint32_t x:{1u,2u,3u,200u}) printf("%u ",f(x));)~",
   R"~({"kind": "table", "lo": 0, "hi": 255})~",
   nullptr},
  {"table_huge",
   R"~(uint32_t f(uint32_t x){for(int i=0;i<20;i++)x=x*x+1; return x;})~",
   inputs,
   R"~({"kind": "table", "lo": 0, "hi": 1073741824})~",
   nullptr},
  {"table_trivial",
   R"~(uint32_t f(uint32_t x){return x+1;})~",
   inputs,
   R"~({"kind": "table", "lo": 0, "hi": 255})~",
   nullptr},
  {"specialize_no_effect",
   R"~(uint32_t f(uint32_t x){for(int i=0;i<20;i++)x=x*x+1; return x;})~",
   inputs,
   R"~({"kind": "specialize", "param": 0, "value": 1099511627776})~",
   nullptr},
  {"specialize_bad_index",
   parityLoop,
   inputs,
   R"~({"kind": "specialize", "param": 7, "value": 1})~",
   nullptr},
  {"unknown_kind",
   parityLoop,
   inputs,
   R"~({"kind": "assume_no_overflow"})~",
   nullptr},
  {"stale_source",
   parityLoop,
   inputs,
   R"~({"kind": "table", "lo": 0, "hi": 255, "source_hash": "000000000000"})~",
   nullptr},
};

// Correct advice: how many changes must be applied. Containers need no advice, so they run in try-everything mode.
struct SafeCase { const char *d_name; int d_applied; };
inline constexpr SafeCase safeCases[] = {{"containers", 8}, {"functions", 7}, {"methods", 2}};
