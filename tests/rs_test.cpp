#include "rs.h"
#include <random>
#include <cstdio>
#include <stdexcept>
int main(){try{std::mt19937 random(73);unsigned cases=0;
 for(unsigned e=0;e<=16;e++)for(unsigned errors=0;2*errors+e<=16;errors++)for(unsigned attempt=0;attempt<40;attempt++){
  uint32_t data[239],erased[255]{};for(auto& v:data)v=random()%256;auto original=d2rs::encode(data),damaged=original;
  unsigned positions[255];for(unsigned j=0;j<255;j++)positions[j]=j;std::shuffle(positions,positions+255,random);
  for(unsigned j=0;j<e+errors;j++){auto p=positions[j];damaged[p]^=1+random()%255;if(j<e)erased[p]=1;}
  auto recovered=d2rs::rsDecode(damaged.data(),erased);if(recovered==0xffffffff||damaged!=original)throw std::runtime_error("RS exact recovery failed");cases++;
 }
 uint32_t zero[255]{},unknown[255]{};for(int j=0;j<17;j++)unknown[j]=1;if(d2rs::rsDecode(zero,unknown)!=0xffffffff)throw std::runtime_error("Over-limit erasures accepted despite ambiguous zero fill");
 printf("PASS %u RS random codewords: all combinations 2*errors+erasures<=16, exact recovery\n",cases);return 0;
 }catch(const std::exception& e){printf("FAIL %s\n",e.what());return 1;}}
