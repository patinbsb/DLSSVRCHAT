// Package defaults (weekend run, 2026-11-13): Build.ps1 -Defaults "key=value,key=value" (CMake DLSSFLOW3_DEFAULTS, the
// bridge's D2_BUILD_DEFAULTS) changes the fallback of control.ini keys for one package, so the experimental package can
// ship a switch on without a source edit. A key in control.ini still wins (d2_gpu_entry.h setting). Keys match without
// case and only whole: "sameTick" does not match "sameTickPredict=0". Tested by tests/build_defaults_test.cpp.
#pragma once
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <cstring>
namespace d2defaults {
inline int lookup(const char* list,const wchar_t* key,int fallback){
 const char* s=list?list:"";const size_t keyLength=wcslen(key);
 while(*s){
  const char* end=s;while(*end&&*end!=',')end++;
  const char* eq=s;while(eq<end&&*eq!='=')eq++;
  if(eq<end&&size_t(eq-s)==keyLength){
   bool same=true;for(size_t n=0;n<keyLength;n++)if(towlower(wchar_t((unsigned char)s[n]))!=towlower(key[n])){same=false;break;}
   if(same)return int(strtol(eq+1,nullptr,10));
  }
  s=*end?end+1:end;
 }
 return fallback;
}
}
