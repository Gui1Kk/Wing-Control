#include "wing/common.hpp"
#include <iostream>
int run_profile_tests();
int main(){CoInitializeEx(nullptr,COINIT_MULTITHREADED);int result=run_profile_tests();CoUninitialize();std::cout<<"PROFILE FAILURES="<<result<<'\n';return result?1:0;}
