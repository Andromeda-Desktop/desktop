#include <array>
#include <chrono>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>
using Clock=std::chrono::steady_clock;
using U32=std::uint32_t;
using U64=std::uint64_t;
using Owned=std::array<std::string,6>;
struct Span{U32 off,len;};
using Flat=std::array<Span,6>;
static_assert(sizeof(Flat)==48);
constexpr std::array<std::string_view,12> qs={"rhdf","iyu","zpl","mcya","oeac","a","x","hello","!","m","q","bc"};
constexpr char byte(size_t i,size_t f,size_t j){return char('a'+(i*17+f*11+j*13+j*j*3+i/7)%26);}
constexpr size_t len(size_t i,size_t f){return 1+(i*13+f*17)%48;}
constexpr bool contains(std::string_view s,std::string_view q){
 if(q.size()>s.size())return false;
 for(size_t x=0;x<=s.size()-q.size();x++){size_t y=0;while(y<q.size()&&s[x+y]==q[y])++y;if(y==q.size())return true;}return false;
}
struct Result{U64 hits=0,hash=14695981039346656037ULL;};
template<class Field> Result scan(size_t n,size_t rounds,Field field){
 Result r;for(size_t k=0;k<rounds;k++)for(auto q:qs)for(size_t i=0;i<n;i++){unsigned s=0;for(size_t f=0;f<6;f++)if(contains(field(i,f),q))s+=6-f;
 if(s){++r.hits;r.hash=(r.hash*1099511628211ULL)^((i+1)*131+s);}}return r;
}
int main(int argc,char**argv){
 if(argc!=4)return 2;
 std::string_view mode(argv[1]);size_t n=0,rounds=0;
 auto parse=[](std::string_view s,size_t& out){auto r=std::from_chars(s.data(),s.data()+s.size(),out);return r.ec==std::errc{}&&r.ptr==s.data()+s.size();};
 if(!parse(argv[2],n)||!parse(argv[3],rounds)||(mode!="aos"&&mode!="flat")||(n!=100&&n!=1000&&n!=10000)||rounds<1||rounds>64)return 2;
 size_t payload=0;for(size_t i=0;i<n;i++)for(size_t f=0;f<6;f++)payload+=len(i,f);
 auto begin=Clock::now();std::vector<Owned> rows;std::vector<Flat> flat;std::vector<char> pool;
 if(mode=="aos"){rows.resize(n);for(size_t i=0;i<n;i++)for(size_t f=0;f<6;f++){auto& s=rows[i][f];s.resize(len(i,f));for(size_t j=0;j<s.size();j++)s[j]=byte(i,f,j);}}
 else{flat.resize(n);pool.resize(payload);size_t at=0;for(size_t i=0;i<n;i++)for(size_t f=0;f<6;f++){size_t l=len(i,f);flat[i][f]={U32(at),U32(l)};for(size_t j=0;j<l;j++)pool[at++]=byte(i,f,j);}}
 auto built=Clock::now();
 // Dispatch once per run, rather than per field (same kernel specialization).
 auto run=[&](size_t r){if(mode=="aos")return scan(n,r,[&](size_t i,size_t f)->std::string_view{return rows[i][f];});return scan(n,r,[&](size_t i,size_t f)->std::string_view{auto x=flat[i][f];return {pool.data()+x.off,x.len};});};
 auto warm=run(1);auto start=Clock::now();auto res=run(rounds);auto done=Clock::now();
 auto ns=[](auto a,auto b){return std::chrono::duration_cast<std::chrono::nanoseconds>(b-a).count();};
 std::cout<<"cpp,"<<mode<<','<<n<<','<<rounds<<','<<warm.hits<<','<<warm.hash<<','<<res.hits<<','<<res.hash<<','<<ns(begin,built)<<','<<ns(start,done)<<','<<(mode=="aos"?sizeof(Owned):sizeof(Flat))<<','<<payload<<'\n';
}
