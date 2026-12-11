// Package defaults (src/build_defaults.h): Build.ps1 -Defaults "key=value,key=value". No GPU.
#include "build_defaults.h"
#include <cstdio>
#include <string>
static int g_fail=0;
static void expect(bool ok,const std::string& what){printf("  %s %s\n",ok?"ok  ":"FAIL",what.c_str());if(!ok)g_fail++;}
int main(){
 using d2defaults::lookup;
 expect(lookup("",L"sameTick",0)==0,"empty list: the source default");
 expect(lookup(nullptr,L"sameTick",7)==7,"no list: the source default");
 expect(lookup("sameTick=1",L"sameTick",0)==1,"one key");
 expect(lookup("SAMETICK=1",L"sameTick",0)==1,"keys match without case");
 expect(lookup("sameTickPredict=0",L"sameTick",1)==1,"a longer key is not a match");
 expect(lookup("sameTick=1",L"sameTickPredict",1)==1,"a shorter key is not a match");
 expect(lookup("sameTick=1,firstTickTolerance=30",L"firstTickTolerance",20)==30,"second key of two");
 expect(lookup("a=1,,sameTick=2,",L"sameTick",0)==2,"empty items are skipped");
 expect(lookup("sameTick",L"sameTick",5)==5,"a key without a value is ignored");
 expect(lookup("missingDepthPlane=-1",L"missingDepthPlane",0)==-1,"negative values");
 printf(g_fail?"FAIL build defaults\n":"PASS build defaults\n");return g_fail?1:0;
}
