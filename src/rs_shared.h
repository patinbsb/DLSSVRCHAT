// RS(255,239), GF(256)/0x11d, roots alpha^0..alpha^15. Shared CPU/GPU decoder.
// rsMul/rsDiv/rsPow are supplied by the caller; coefficient order is ascending.
#ifndef RS_LOOP
#define RS_LOOP
#endif
#ifndef RS_OUT
#define RS_OUT
#endif
uint rsEvaluate(uint polynomial[17], uint degree, uint x) {
    uint value=polynomial[degree];
    RS_LOOP for(int k=int(degree)-1;k>=0;--k)value=rsMul(value,x)^polynomial[k];
    return value;
}
#ifdef RS_GROUP
uint rsDecode() {
#else
uint rsDecode(RS_OUT uint bytes[255], uint erased[255]) {
    uint syndrome[16], eraseLocator[17], modified[16], locator[17], previous[17];
#endif
    uint erasures=0;
    RS_LOOP for(uint i=0;i<17;i++){eraseLocator[i]=0;locator[i]=0;previous[i]=0;}
    eraseLocator[0]=locator[0]=previous[0]=1;
#ifndef RS_GROUP
    RS_LOOP for(uint k=0;k<16;k++){
        syndrome[k]=0;
        RS_LOOP for(uint j=0;j<255;j++)syndrome[k]=rsMul(syndrome[k],rsPow(k))^bytes[j];
    }
#endif
#ifdef RS_GROUP
    if(erasureTotal>16)return 0xffffffff;
#else
    uint erasureCheck=0;RS_LOOP for(uint j=0;j<255;j++)if(erased[j]!=0)erasureCheck++;
    if(erasureCheck>16)return 0xffffffff;
#endif
    bool clean=true;RS_LOOP for(uint k=0;k<16;k++)clean=clean&&syndrome[k]==0;
    if(clean)return 0;
    RS_LOOP for(uint j=0;j<255;j++)if(erased[j]!=0){
        if(erasures==16)return 0xffffffff;
        uint x=rsPow(254-j);
        RS_LOOP for(int k=int(erasures)+1;k>0;k--)eraseLocator[k]^=rsMul(eraseLocator[k-1],x);
        erasures++;
    }
    RS_LOOP for(uint k=0;k<16;k++){
        modified[k]=0;
        RS_LOOP for(uint j=0;j<=erasures&&j<=k;j++)modified[k]^=rsMul(eraseLocator[j],syndrome[k-j]);
    }
    uint degree=0,shift=1,last=1;
    RS_LOOP for(uint n=0;n<16-erasures;n++){
        uint discrepancy=modified[n+erasures];
        RS_LOOP for(uint j=1;j<=degree;j++)discrepancy^=rsMul(locator[j],modified[n+erasures-j]);
        if(discrepancy==0){shift++;continue;}
#ifndef RS_GROUP
        uint saved[17];
#endif
        RS_LOOP for(uint j=0;j<17;j++)saved[j]=locator[j];
        uint scale=rsDiv(discrepancy,last);
        RS_LOOP for(uint j=shift;j<17;j++)locator[j]^=rsMul(scale,previous[j-shift]);
        if(2*degree<=n){degree=n+1-degree;RS_LOOP for(uint j=0;j<17;j++)previous[j]=saved[j];last=discrepancy;shift=1;}
        else shift++;
    }
    if(2*degree+erasures>16)return 0xffffffff;
#ifndef RS_GROUP
    uint combined[17];
#endif
    RS_LOOP for(uint k=0;k<17;k++){combined[k]=0;RS_LOOP for(uint j=0;j<=k;j++)combined[k]^=rsMul(locator[j],eraseLocator[k-j]);}
    uint total=degree+erasures,found=0;
#ifndef RS_GROUP
    uint positions[16],roots[16];
#endif
    RS_LOOP for(uint j=0;j<255;j++){
        uint at=rsPow((j+1)%255),value=combined[total];RS_LOOP for(int k=int(total)-1;k>=0;k--)value=rsMul(value,at)^combined[k];
        if(value==0){
        if(found>=total||found>=16)return 0xffffffff;
        positions[found]=j;roots[found]=rsPow(254-j);found++;
    }}
    if(found!=total||total==0)return 0xffffffff;
    // Solve the first t syndrome equations for the t error magnitudes.
#ifndef RS_GROUP
    uint systemRows[272];
#endif
   RS_LOOP for(uint j=0;j<272;j++)systemRows[j]=0;
    RS_LOOP for(uint col=0;col<total;col++){uint power=1;RS_LOOP for(uint row=0;row<total;row++){systemRows[row*17+col]=power;power=rsMul(power,roots[col]);}}
    RS_LOOP for(uint row=0;row<total;row++)systemRows[row*17+total]=syndrome[row];
    RS_LOOP for(uint col=0;col<total;col++){
        uint pivot=col;RS_LOOP while(pivot<total&&systemRows[pivot*17+col]==0)pivot++;
        if(pivot==total)return 0xffffffff;
        RS_LOOP for(uint k=col;k<=total;k++){uint temp=systemRows[col*17+k];systemRows[col*17+k]=systemRows[pivot*17+k];systemRows[pivot*17+k]=temp;}
        uint factor=systemRows[col*17+col];RS_LOOP for(uint k=col;k<=total;k++)systemRows[col*17+k]=rsDiv(systemRows[col*17+k],factor);
        RS_LOOP for(uint row=0;row<total;row++)if(row!=col){factor=systemRows[row*17+col];RS_LOOP for(uint k=col;k<=total;k++)systemRows[row*17+k]^=rsMul(factor,systemRows[col*17+k]);}
    }
    RS_LOOP for(uint k=0;k<total;k++)bytes[positions[k]]^=systemRows[k*17+total];
    RS_LOOP for(uint k=0;k<16;k++){uint value=0;RS_LOOP for(uint j=0;j<255;j++)value=rsMul(value,rsPow(k))^bytes[j];if(value!=0)return 0xffffffff;}
    return total;
}
