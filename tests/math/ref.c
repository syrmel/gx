/* tests/math/msun.sh builds this against FreeBSD msun, functions prefixed bsd_;
 * its output is what tests/math/gen.gx must print (tests/math/golden holds the
 * checksums). Same inputs as gen.gx. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
double bsd_sinh(double),bsd_cosh(double),bsd_tanh(double),bsd_asinh(double),bsd_acosh(double),bsd_atanh(double);
double bsd_sin(double),bsd_cos(double),bsd_tan(double),bsd_asin(double),bsd_acos(double),bsd_atan(double),bsd_atan2(double,double);
double bsd_exp(double),bsd_expm1(double),bsd_log(double),bsd_log2(double),bsd_log10(double),bsd_log1p(double),bsd_cbrt(double),bsd_hypot(double,double),bsd_pow(double,double);
static uint64_t B(double x){uint64_t u;memcpy(&u,&x,8);return u;}
static double F(uint64_t u){double x;memcpy(&x,&u,8);return x;}
static uint64_t gen(uint64_t s,int mode){
 if(mode==0)return s;
 if(mode==1)return (s&0x800fffffffffffffULL)|((((s>>52)&0x7ff)%96+0x3c0)<<52);
 if(mode==2)return B((double)(s>>11)/9007199254740992.0*1500.0-750.0);
 if(mode==3)return B((double)(s>>11)/9007199254740992.0*3.0-1.5);
 double k=(double)((s>>40)%1000000+1);
 if(s&1)k*=1000000000.0;
 double x=k*1.5707963267948966+(double)((int)((s>>8)&0xff)-128)*2.220446049250313e-16*k;
 if((s>>7)&1)x=-x;
 return B(x);}
int main(void){uint64_t s=88172645463325252ULL;
for(int i=0;i<100000;i++){s=s*6364136223846793005ULL+1442695040888963407ULL;uint64_t a=gen(s,i%5);
s=s*6364136223846793005ULL+1442695040888963407ULL;uint64_t b=gen(s,(i/5)%5);double x=F(a),y=F(b);
#define U(v) (unsigned long long)B(v)
printf("%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",(unsigned long long)a,(unsigned long long)b,U(bsd_exp(x)),U(bsd_expm1(x)),U(bsd_log(x)),U(bsd_log2(x)),U(bsd_log10(x)),U(bsd_log1p(x)),U(bsd_cbrt(x)),U(bsd_hypot(x,y)),U(bsd_pow(x,y)),U(bsd_sin(x)),U(bsd_cos(x)),U(bsd_tan(x)),U(bsd_asin(x)),U(bsd_acos(x)),U(bsd_atan(x)),U(bsd_atan2(x,y)),U(bsd_sin(x)),U(bsd_cos(x)),U(bsd_sinh(x)),U(bsd_cosh(x)),U(bsd_tanh(x)),U(bsd_asinh(x)),U(bsd_acosh(x)),U(bsd_atanh(x)));}}
