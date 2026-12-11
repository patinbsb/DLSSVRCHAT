// The launcher's reading of the bridge's status.json (src/main.cpp), kept apart so tests/lever_picture_test.cpp can run it.
#pragma once
#include <cstdlib>
#include <cwchar>
#include <string>
#include <vector>
inline std::wstring field(const std::wstring& json,const wchar_t* name){std::wstring key=L"\""+std::wstring(name)+L"\"";auto p=json.find(key);if(p==std::wstring::npos)return L"";p=json.find(L':',p);if(p==std::wstring::npos)return L"";p=json.find_first_not_of(L" \r\n\t",p+1);if(p==std::wstring::npos)return L"";if(json[p]!=L'"'){auto end=json.find_first_of(L",}\r\n",p);return json.substr(p,end-p);}std::wstring out;for(p++;p<json.size();p++){if(json[p]==L'"')break;if(json[p]==L'\\'&&p+1<json.size()){out+=json[++p];}else out+=json[p];}return out;}
// Every stream object of the bridge's status (brace-matched: a stream can hold a nested object such as
// "alphaPicture":{"carrierFrac":..}, and a flat search for the first '}' would cut the stream there).
inline std::vector<std::wstring> streamObjects(const std::wstring& state){
 std::vector<std::wstring> out;auto start=state.find(L"\"streams\"");if(start==std::wstring::npos)return out;
 auto open=state.find(L'[',start);if(open==std::wstring::npos)return out;
 int depth=0;bool quoted=false;size_t from=0;
 for(size_t p=open+1;p<state.size();p++){wchar_t c=state[p];
  if(quoted){if(c==L'\\')p++;else if(c==L'"')quoted=false;continue;}
  if(c==L'"')quoted=true;
  else if(c==L'{'){if(depth++==0)from=p;}
  else if(c==L'}'){if(depth>0&&--depth==0)out.push_back(state.substr(from,p-from+1));}
  else if(c==L']'&&depth==0)break;}
 return out;
}
// The streams of the bridge's status that are still being drawn. The list keeps every stream of the compositor
// session, and a dead one keeps its last values for ever (headset session 1: the lever was fed the last stream in
// the list, and the native-eye line a dead stream's cumulative count). statusAgeMs is the time since the stream's
// last draw; a bridge without the field counts as live.
inline std::vector<std::wstring> liveStreams(const std::wstring& state){
 std::vector<std::wstring> out;for(auto& one:streamObjects(state)){auto age=field(one,L"statusAgeMs");if(age.empty()||_wtoi(age.c_str())<1500)out.push_back(one);}
 return out;
}
// A number field, or `missing` when the field is absent, null or not a number.
inline double numberField(const std::wstring& json,const wchar_t* name,double missing=-1){auto v=field(json,name);if(v.empty()||!(v[0]==L'-'||(v[0]>=L'0'&&v[0]<=L'9')))return missing;return _wtof(v.c_str());}
// (goal 2026-11-23, Block 5 item 5) The live contact counts for the launcher, from the live eye streams only: the first
// "streams" entries of status.json (eye -1) are placeholders with zeros, which a headset session read as live. Empty when no
// eye stream has carrier version 2 or later. setChanges/frames near 1 means every frame, near 0.75 at 80 fps a 60 Hz cap.
inline std::wstring contactsText(const std::wstring& state){
 for(auto& s:liveStreams(state)){auto eye=field(s,L"eye");if(eye!=L"0"&&eye!=L"1")continue;if(numberField(s,L"carrierWireVersion",0)<2)continue;
  const double frames=numberField(s,L"contactFrames",0),changes=numberField(s,L"contactSetChanges",0);wchar_t t[200];
  swprintf(t,200,L"Contacts (eye %ls): own %d, other players' heads %d, torsos %d; set changes per frame %.2f",eye.c_str(),int(numberField(s,L"contactSelf",0)),int(numberField(s,L"contactHeads",0)),int(numberField(s,L"contactTorsos",0)),frames>0?changes/frames:0.);
  // (v4, goal 2026-11-24 Block 8: other players' hands and feet as well)
  if(numberField(s,L"carrierWireVersion",0)>=4)swprintf(t,200,L"Contacts (eye %ls): own %d, other players' heads %d, torsos %d, hands %d, feet %d; set changes per frame %.2f",eye.c_str(),int(numberField(s,L"contactSelf",0)),int(numberField(s,L"contactHeads",0)),int(numberField(s,L"contactTorsos",0)),int(numberField(s,L"contactHands",0)),int(numberField(s,L"contactFeet",0)),frames>0?changes/frames:0.);
  return t;}
 return L"";
}
// VRChat's picture for the resolution lever: from a live stream, and a verified picture before an unverified one
// (a search candidate or the whole texture). statusAgeMs and carrierFrac (the bridge's per-stream
// "alphaPicture":{"carrierFrac":..}) are -1 when the bridge does not report them; they go to lever-log.txt.
struct LeverEye {int w=0,h=0;bool verified=false;int statusAgeMs=-1;double carrierFrac=-1;};
inline LeverEye leverEye(const std::wstring& state){
 LeverEye e;for(auto& stream:liveStreams(state)){int w=_wtoi(field(stream,L"eyeWidth").c_str()),hh=_wtoi(field(stream,L"eyeHeight").c_str());bool v=field(stream,L"pictureVerified")==L"true";if(w>0&&hh>0&&(v||!e.verified)){e.w=w;e.h=hh;e.verified=v;e.statusAgeMs=int(numberField(stream,L"statusAgeMs",-1));e.carrierFrac=numberField(stream,L"carrierFrac",-1);}}
 return e;
}
